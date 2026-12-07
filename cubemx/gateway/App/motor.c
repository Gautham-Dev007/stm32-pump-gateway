#include "motor.h"

#include <math.h>
#include <string.h>

#include "config.h"

#define HOUR_MS 3600000u
#define MAX_START_LOG 30u        /* motor.max_starts is at most 30 */
#define REBASE_MS 0x40000000u    /* keeps now - t from wrapping */

typedef struct {
    uint8_t active;
    uint32_t since;
} cond_t;

enum { C_OV, C_UV, C_PL, C_IPL, C_VIMB, C_IIMB, C_DRY, C_CONTACTOR, C_COUNT };

typedef struct {
    uint32_t t[MAX_START_LOG];
    uint32_t used;               /* bit per slot */
} tlog_t;

static struct {
    motor_state_t state;
    motor_trip_t cause;
    uint8_t relays;
    uint8_t mode;                /* starter mode latched at start (cfg_starter_t) */
    uint32_t state_ms;           /* when the current state (or star-delta step) began */
    uint8_t sd_step;             /* star-delta: 0 star, 1 dead time, 2 delta */
    float tcu;                   /* thermal capacity used, 1.0 = trip */
    uint32_t thermal_ms;
    uint8_t thermal_init;
    motor_meas_t meas;
    uint8_t have_data;
    uint32_t meas_ms;
    cond_t cond[C_COUNT];
    tlog_t starts, trips;        /* trips: motor-side causes only (lockout counting) */
    uint32_t off_ms;             /* last stop / trip / boot: the restart delay runs from here */
    uint8_t off_valid;
    uint32_t healthy_since;
    uint8_t healthy;
    uint8_t resume;              /* boot: the motor was running before the reset */
    uint8_t auto_block;          /* a stop command cancels a pending automatic restart */
    motor_event_cb_t cb;
} m;

static uint32_t flc_ma(void) { return (uint32_t)g_cfg.overload_a10 * 100u; }

static void emit(motor_ev_type_t type, motor_trip_t cause, uint32_t now)
{
    if (!m.cb) {
        return;
    }
    float pct = m.tcu * 100.0f;
    motor_event_t e = {
        .type = (uint8_t)type, .cause = (uint8_t)cause, .state = (uint8_t)m.state,
        .thermal_pct = (uint8_t)(pct > 255.0f ? 255 : pct < 0.0f ? 0 : (int)(pct + 0.5f)),
        .t_ms = now, .meas = m.meas,
    };
    m.cb(&e);
}

uint8_t motor_safe_relays(uint8_t r)
{
    /* Never star and delta together: that is a phase-to-phase short. Everything off instead. */
    if ((r & MOTOR_RLY_STAR) && (r & MOTOR_RLY_DELTA)) {
        r = 0;
    }
    return (uint8_t)(r & (MOTOR_RLY_MAIN | MOTOR_RLY_STAR | MOTOR_RLY_DELTA));
}

static void set_relays(uint8_t r) { m.relays = motor_safe_relays(r); }

static void enter(motor_state_t s, uint32_t now)
{
    m.state = s;
    m.state_ms = now;
}

static void tlog_purge(tlog_t *l, uint32_t now)
{
    for (unsigned i = 0; i < MAX_START_LOG; i++) {
        if ((l->used >> i) & 1u && now - l->t[i] >= HOUR_MS) {
            l->used &= ~(1u << i);
        }
    }
}

static unsigned tlog_count(tlog_t *l, uint32_t now)
{
    tlog_purge(l, now);
    unsigned c = 0;
    for (unsigned i = 0; i < MAX_START_LOG; i++) c += (l->used >> i) & 1u;
    return c;
}

static void tlog_add(tlog_t *l, uint32_t now)
{
    tlog_purge(l, now);
    unsigned slot = 0, oldest = 0;
    for (unsigned i = 0; i < MAX_START_LOG; i++) {
        if (!((l->used >> i) & 1u)) {
            slot = i;
            goto put;
        }
        if (now - l->t[i] > now - l->t[oldest]) oldest = i;
    }
    slot = oldest;
put:
    l->t[slot] = now;
    l->used |= 1u << slot;
}

static void all_off(uint32_t now)
{
    set_relays(0);
    m.off_ms = now;
    m.off_valid = 1;
}

static int motor_side(motor_trip_t c)
{
    return c == MT_OVERLOAD || c == MT_I_IMBALANCE || c == MT_I_PHASE_LOSS || c == MT_DRY_RUN ||
           c == MT_NO_DATA;
}

static void trip(motor_trip_t cause, uint32_t now)
{
    all_off(now);
    m.cause = cause;
    m.healthy = 0;
    enter(MS_TRIPPED, now);
    emit(EV_TRIP, cause, now);
    if (motor_side(cause)) {
        tlog_add(&m.trips, now);
    }
    if (cause == MT_CONTACTOR || tlog_count(&m.trips, now) >= MOTOR_TRIP_LIMIT) {
        enter(MS_LOCKOUT, now);
        emit(EV_LOCKOUT, cause, now);
    }
}

/* Condition timer: returns 1 once `active` has held for `delay` ms. */
static int held(int idx, int active, uint32_t now, uint32_t delay)
{
    cond_t *c = &m.cond[idx];
    if (!active) {
        c->active = 0;
        return 0;
    }
    if (!c->active) {
        c->active = 1;
        c->since = now;
    }
    return now - c->since >= delay;
}

typedef struct {
    int32_t vmax, vmin, vavg, imax, imin, iavg;
} stats_t;

static void stats(const motor_meas_t *x, stats_t *s)
{
    s->vmax = s->vmin = x->vll_mv[0];
    s->imax = s->imin = x->i_ma[0];
    int64_t vs = 0, is = 0;
    for (int p = 0; p < 3; p++) {
        if (x->vll_mv[p] > s->vmax) s->vmax = x->vll_mv[p];
        if (x->vll_mv[p] < s->vmin) s->vmin = x->vll_mv[p];
        if (x->i_ma[p] > s->imax) s->imax = x->i_ma[p];
        if (x->i_ma[p] < s->imin) s->imin = x->i_ma[p];
        vs += x->vll_mv[p];
        is += x->i_ma[p];
    }
    s->vavg = (int32_t)(vs / 3);
    s->iavg = (int32_t)(is / 3);
}

static int32_t max_dev(const int32_t v[3], int32_t avg)
{
    int32_t d = 0;
    for (int p = 0; p < 3; p++) {
        int32_t e = v[p] > avg ? v[p] - avg : avg - v[p];
        if (e > d) d = e;
    }
    return d;
}

static int phase_loss_v(const stats_t *s) { return (int64_t)s->vmin * 10 < (int64_t)s->vmax * 7; }

static int supply_healthy(const stats_t *s)
{
    return s->vmax <= (int32_t)g_cfg.over_voltage_v * 1000 &&
           s->vmin >= (int32_t)g_cfg.under_voltage_v * 1000 && !phase_loss_v(s) &&
           (int64_t)max_dev(m.meas.vll_mv, s->vavg) * 100 <= (int64_t)g_cfg.imbalance_pct * s->vavg;
}

static void thermal_update(int32_t imax, uint32_t now)
{
    if (!m.thermal_init) {
        m.thermal_init = 1;
        m.thermal_ms = now;
        return;
    }
    uint32_t dtm = now - m.thermal_ms;
    m.thermal_ms = now;
    if (dtm > 2000u) dtm = 2000u;
    float dt = (float)dtm / 1000.0f;
    float flc = flc_ma() ? (float)flc_ma() : 1.0f;
    float r = (imax < 0 ? 0.0f : (float)imax) / flc;
    float x = (r / 1.05f) * (r / 1.05f);
    float tau = (float)(g_cfg.trip_class ? g_cfg.trip_class : 10u) * 40.0f;
    if (x > 1.0f) {
        m.tcu += dt / (tau * logf(x / (x - 1.0f)));
    } else {
        float ss = (1.0f - MOTOR_HOT_COLD_RATIO) * r * r;
        float tc = m.relays ? tau : 4.0f * tau;
        m.tcu += (ss - m.tcu) * dt / tc;
    }
    if (m.tcu < 0.0f) m.tcu = 0.0f;
    if (m.tcu > 10.0f) m.tcu = 10.0f;
}

static void protect(const stats_t *s, uint32_t now)
{
    int on = m.state == MS_STARTING || m.state == MS_RUNNING;
    int32_t flc = (int32_t)flc_ma();
    int pl = phase_loss_v(s);
    int ipl = m.state == MS_RUNNING && !pl && s->imax >= flc / 2 && (int64_t)s->imin * 10 < s->imax;
    int ov = s->vmax > (int32_t)g_cfg.over_voltage_v * 1000;
    int uv = s->vmin < (int32_t)g_cfg.under_voltage_v * 1000;
    int vimb = (int64_t)max_dev(m.meas.vll_mv, s->vavg) * 100 > (int64_t)g_cfg.imbalance_pct * s->vavg;
    int iimb = m.state == MS_RUNNING && !ipl && s->iavg >= flc / 2 &&
               (int64_t)max_dev(m.meas.i_ma, s->iavg) * 100 > (int64_t)g_cfg.i_imbalance_pct * s->iavg;
    int dry = m.state == MS_RUNNING && g_cfg.dry_run_a10 > 0 && s->iavg < (int32_t)g_cfg.dry_run_a10 * 100;
    int contactor = m.relays == 0 && m.state != MS_STOPPING && s->imax > flc / 10;

    int f_pl = held(C_PL, pl, now, MOTOR_PHASE_LOSS_MS);
    int f_ipl = held(C_IPL, ipl, now, MOTOR_PHASE_LOSS_MS);
    int f_ov = held(C_OV, ov, now, MOTOR_OV_DELAY_MS);
    int f_uv = held(C_UV, uv && !pl, now, MOTOR_UV_DELAY_MS);
    int f_vimb = held(C_VIMB, vimb && !pl, now, MOTOR_IMBALANCE_MS);
    int f_iimb = held(C_IIMB, iimb, now, MOTOR_IMBALANCE_MS);
    int f_dry = held(C_DRY, dry, now, (uint32_t)g_cfg.dry_run_delay_s * 1000u);
    int f_ct = held(C_CONTACTOR, contactor, now, MOTOR_CONTACTOR_MS);

    if (f_ct && m.state != MS_LOCKOUT) {
        trip(MT_CONTACTOR, now);
        return;
    }
    if (!on) {
        return;
    }
    if (f_pl) trip(MT_PHASE_LOSS, now);
    else if (f_ipl) trip(MT_I_PHASE_LOSS, now);
    else if (m.tcu >= 1.0f) trip(MT_OVERLOAD, now);
    else if (f_ov) trip(MT_OVER_VOLTAGE, now);
    else if (f_uv) trip(MT_UNDER_VOLTAGE, now);
    else if (f_vimb) trip(MT_V_IMBALANCE, now);
    else if (f_iimb) trip(MT_I_IMBALANCE, now);
    else if (f_dry) trip(MT_DRY_RUN, now);
}

void motor_init(uint32_t now_ms, motor_event_cb_t cb, int was_running)
{
    memset(&m, 0, sizeof m);
    m.cb = cb;
    m.resume = was_running ? 1 : 0;
    m.off_ms = now_ms;      /* restart delay from power-up: the pump may still be turning */
    m.off_valid = 1;
    enter(MS_IDLE, now_ms);
}

static uint32_t restart_wait(uint32_t now)
{
    uint32_t d = (uint32_t)g_cfg.restart_delay_s * 1000u;
    if (!m.off_valid || now - m.off_ms >= d) {
        return 0;
    }
    return d - (now - m.off_ms);
}

static motor_result_t try_start(uint32_t now, motor_ev_type_t ev)
{
    if (m.state == MS_LOCKOUT) return MR_LOCKOUT;
    if (m.state == MS_TRIPPED && ev != EV_AUTO_START) return MR_TRIPPED;
    if (m.state != MS_IDLE && m.state != MS_TRIPPED) return MR_BUSY;
    if (!m.have_data) return MR_NO_DATA;
    stats_t s;
    stats(&m.meas, &s);
    if (!supply_healthy(&s)) return MR_SUPPLY;
    if (restart_wait(now)) return MR_RESTART_DELAY;
    if (tlog_count(&m.starts, now) >= g_cfg.max_starts_per_hour) return MR_MAX_STARTS;
    if (m.tcu >= 0.5f) return MR_THERMAL;

    tlog_add(&m.starts, now);
    m.cause = MT_NONE;
    m.sd_step = 0;
    m.resume = 0;
    m.auto_block = 0;
    m.mode = g_cfg.starter_mode == STARTER_STAR_DELTA ? STARTER_STAR_DELTA : STARTER_DOL;
    m.meas_ms = now;   /* the no-data timer starts now */
    enter(MS_STARTING, now);
    set_relays(m.mode == STARTER_STAR_DELTA ? (MOTOR_RLY_MAIN | MOTOR_RLY_STAR) : MOTOR_RLY_MAIN);
    emit(ev, MT_NONE, now);
    return MR_OK;
}

motor_result_t motor_start(uint32_t now_ms) { return try_start(now_ms, EV_START); }

void motor_stop(uint32_t now_ms)
{
    m.resume = 0;
    m.auto_block = 1;   /* also cancels a pending automatic restart */
    if (m.state == MS_STARTING || m.state == MS_RUNNING) {
        all_off(now_ms);
        enter(MS_STOPPING, now_ms);
        emit(EV_STOP, MT_NONE, now_ms);
    }
}

motor_result_t motor_reset(uint32_t now_ms)
{
    if (m.state != MS_TRIPPED && m.state != MS_LOCKOUT) {
        return MR_BUSY;
    }
    if (m.cause == MT_OVERLOAD && m.tcu >= 0.5f) {
        return MR_THERMAL;
    }
    if (m.state == MS_LOCKOUT) {
        m.trips.used = 0;   /* a deliberate reset clears the trip history */
    }
    enter(MS_IDLE, now_ms);
    emit(EV_RESET, m.cause, now_ms);
    return MR_OK;
}

int motor_auto_restartable(motor_trip_t c)
{
    return c == MT_OVER_VOLTAGE || c == MT_UNDER_VOLTAGE || c == MT_PHASE_LOSS ||
           c == MT_V_IMBALANCE || c == MT_DRY_RUN;
}

static void rebase(uint32_t *t, uint32_t now)
{
    if (now - *t > REBASE_MS) *t = now - REBASE_MS;
}

void motor_tick(uint32_t now, const motor_meas_t *x)
{
    /* Keep long-lived timestamps from wrapping (49.7-day tick). */
    for (int i = 0; i < C_COUNT; i++) rebase(&m.cond[i].since, now);
    rebase(&m.healthy_since, now);
    if (m.off_valid && now - m.off_ms >= (uint32_t)g_cfg.restart_delay_s * 1000u) m.off_valid = 0;
    tlog_purge(&m.starts, now);
    tlog_purge(&m.trips, now);

    if (x) {
        m.meas = *x;
        m.have_data = 1;
        m.meas_ms = now;
        stats_t s;
        stats(x, &s);
        thermal_update(s.imax, now);
        protect(&s, now);
        if (supply_healthy(&s)) {
            if (!m.healthy) {
                m.healthy = 1;
                m.healthy_since = now;
            }
        } else {
            m.healthy = 0;
        }
        /* DOL: running once the inrush has passed. */
        if (m.state == MS_STARTING && m.mode == STARTER_DOL && now - m.state_ms >= 1000u &&
            ((int64_t)s.imax * 10 < (int64_t)flc_ma() * 12 || now - m.state_ms >= MOTOR_DOL_START_MAX_MS)) {
            enter(MS_RUNNING, now);
            emit(EV_RUNNING, MT_NONE, now);
        }
        /* Contactors opened: after 2 s the current must be gone. */
        if (m.state == MS_STOPPING && now - m.state_ms >= MOTOR_STOP_CHECK_MS) {
            if (s.imax > (int32_t)flc_ma() / 10) {
                trip(MT_CONTACTOR, now);
            } else {
                enter(MS_IDLE, now);
            }
        }
    }

    int auto_ok = g_cfg.auto_restart && !m.auto_block && m.healthy &&
                  now - m.healthy_since >= (uint32_t)g_cfg.restart_delay_s * 1000u;
    switch (m.state) {
    case MS_STARTING:
    case MS_RUNNING:
        if (now - m.meas_ms > MOTOR_NO_DATA_MS) {
            trip(MT_NO_DATA, now);
            break;
        }
        if (m.state == MS_STARTING && m.mode == STARTER_STAR_DELTA) {
            uint32_t t = now - m.state_ms;
            if (m.sd_step == 0 && t >= g_cfg.star_delta_ms) {
                set_relays(MOTOR_RLY_MAIN);                    /* star off */
                m.sd_step = 1;
                m.state_ms = now;
            } else if (m.sd_step == 1 && t >= MOTOR_DEAD_TIME_MS) {
                set_relays(MOTOR_RLY_MAIN | MOTOR_RLY_DELTA);  /* delta on */
                m.sd_step = 2;
                enter(MS_RUNNING, now);
                emit(EV_RUNNING, MT_NONE, now);
            }
        }
        break;
    case MS_TRIPPED:
        if (auto_ok && motor_auto_restartable(m.cause)) {
            (void)try_start(now, EV_AUTO_START);
        }
        break;
    case MS_IDLE:
        if (auto_ok && m.resume) {
            (void)try_start(now, EV_AUTO_START);
        }
        break;
    default:
        break;
    }
}

uint8_t motor_relays(void) { return m.relays; }

void motor_status(motor_status_t *out)
{
    uint32_t now = m.meas_ms;   /* status time base: the last measurement */
    out->state = m.state;
    out->cause = m.cause;
    out->relays = m.relays;
    float pm = m.tcu * 1000.0f;
    out->thermal_permille = (uint16_t)(pm > 65535.0f ? 65535 : (int)(pm + 0.5f));
    out->starts_last_hour = (uint8_t)tlog_count(&m.starts, now);
    out->trips_last_hour = (uint8_t)tlog_count(&m.trips, now);
    out->restart_wait_ms = restart_wait(now);
    out->have_data = m.have_data;
    out->meas = m.meas;
}

const char *motor_state_str(motor_state_t s)
{
    static const char *const n[] = { "IDLE", "STARTING", "RUNNING", "STOPPING", "TRIPPED", "LOCKOUT" };
    return (unsigned)s < 6u ? n[s] : "?";
}

const char *motor_trip_str(motor_trip_t t)
{
    static const char *const n[] = { "none", "over-voltage", "under-voltage", "phase loss (supply)",
                                     "voltage imbalance", "current imbalance", "overload",
                                     "dry run", "contactor fault", "no measurements",
                                     "phase loss (current)" };
    return (unsigned)t < MT_COUNT ? n[t] : "?";
}

const char *motor_result_str(motor_result_t r)
{
    static const char *const n[] = { "ok", "not idle", "tripped: reset first", "locked out: reset first",
                                     "no measurements yet", "supply out of limits",
                                     "restart delay running", "too many starts this hour",
                                     "motor still hot" };
    return (unsigned)r < 9u ? n[r] : "?";
}

const char *motor_event_str(motor_ev_type_t e)
{
    static const char *const n[] = { "?", "start", "stop", "trip", "lockout", "reset", "auto start", "running" };
    return (unsigned)e < 8u ? n[e] : "?";
}
