#include <math.h>
#include <string.h>

#include "check.h"
#include "config.h"
#include "motor.h"

static uint32_t now;
static int32_t lv_v[3], lv_i[3];
static int welded, data_on;
static motor_event_t evs[128];
static int nev;
static struct { uint32_t t; uint8_t r; } rl[128];
static int nrl;
static uint8_t last_relays;
static int overlap;

static void cb(const motor_event_t *e)
{
    if (nev < 128) evs[nev++] = *e;
}

static void supply(int32_t v1, int32_t v2, int32_t v3)
{
    lv_v[0] = v1; lv_v[1] = v2; lv_v[2] = v3;
}
static void load(int32_t i1, int32_t i2, int32_t i3)
{
    lv_i[0] = i1; lv_i[1] = i2; lv_i[2] = i3;
}

static void run_ms(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 10) {
        now += 10;
        motor_meas_t x, *px = NULL;
        if (data_on && now % 200u == 0) {
            int on = motor_relays() != 0 || welded;
            for (int p = 0; p < 3; p++) {
                x.vll_mv[p] = lv_v[p];
                x.i_ma[p] = on ? lv_i[p] : 0;
            }
            x.freq_mhz = 50000;
            px = &x;
        }
        motor_tick(now, px);
        uint8_t r = motor_relays();
        if ((r & MOTOR_RLY_STAR) && (r & MOTOR_RLY_DELTA)) overlap = 1;
        if (r != last_relays && nrl < 128) {
            rl[nrl].t = now;
            rl[nrl].r = r;
            nrl++;
            last_relays = r;
        }
    }
}

/* Runs until the state changes to `s` (or the limit); returns the time it took. */
static uint32_t run_until(motor_state_t s, uint32_t limit_ms)
{
    uint32_t t0 = now;
    motor_status_t st;
    for (;;) {
        motor_status(&st);
        if (st.state == s || now - t0 >= limit_ms) return now - t0;
        run_ms(10);
    }
}

static motor_state_t state(void)
{
    motor_status_t st;
    motor_status(&st);
    return st.state;
}
static motor_trip_t cause(void)
{
    motor_status_t st;
    motor_status(&st);
    return st.cause;
}

static void setup(void)
{
    cfg_defaults(&g_cfg);   /* 415 V system: OV 457, UV 353, FLC 10 A, class 10, restart 180 s */
    now = 1000000;
    nev = nrl = 0;
    last_relays = 0;
    welded = 0;
    overlap = 0;
    data_on = 1;
    supply(415000, 415000, 415000);
    load(8000, 8000, 8000);
    motor_init(now, cb, 0);
    /* The restart delay (180 s) runs from power-up; let it pass so scenarios start at once. */
    run_ms(180400);
    nev = nrl = 0;
}

static int has_event(motor_ev_type_t t, motor_trip_t c)
{
    for (int i = 0; i < nev; i++)
        if (evs[i].type == t && (c == MT_NONE || evs[i].cause == c)) return 1;
    return 0;
}

static void test_dol_start_stop(void)
{
    setup();
    load(60000, 60000, 60000);   /* inrush 6 x FLC */
    CHECK(motor_start(now) == MR_OK);
    run_ms(10);
    CHECK(motor_relays() == MOTOR_RLY_MAIN && state() == MS_STARTING);
    run_ms(1500);
    CHECK(state() == MS_STARTING);   /* still above 1.2 x FLC */
    load(8000, 8000, 8000);
    uint32_t t = run_until(MS_RUNNING, 5000);
    CHECK(state() == MS_RUNNING && t <= 400);
    run_ms(60000);
    CHECK(state() == MS_RUNNING);   /* normal load: nothing trips in a minute */
    motor_stop(now);
    CHECK(motor_relays() == 0 && state() == MS_STOPPING);
    run_ms(2200);
    CHECK(state() == MS_IDLE);
    CHECK(has_event(EV_START, MT_NONE) && has_event(EV_RUNNING, MT_NONE) && has_event(EV_STOP, MT_NONE));
    CHECK(!overlap);
}

static void test_star_delta(void)
{
    setup();
    g_cfg.starter_mode = STARTER_STAR_DELTA;
    g_cfg.star_delta_ms = 5000;
    uint32_t t0 = now;
    CHECK(motor_start(now) == MR_OK);
    run_ms(8000);
    CHECK(state() == MS_RUNNING);

    CHECK(nrl == 0 || rl[0].r != 0);
    printf("star-delta relays:");
    for (int i = 0; i < nrl; i++) printf(" +%lums=%u", (unsigned long)(rl[i].t - t0), rl[i].r);
    printf("\n");
    CHECK(motor_relays() == (MOTOR_RLY_MAIN | MOTOR_RLY_DELTA));

    CHECK(nrl == 3);
    CHECK(rl[0].r == (MOTOR_RLY_MAIN | MOTOR_RLY_STAR) && rl[0].t - t0 == 10);
    CHECK(rl[1].r == MOTOR_RLY_MAIN && rl[1].t - t0 >= 5000 && rl[1].t - t0 <= 5010);
    CHECK(rl[2].r == (MOTOR_RLY_MAIN | MOTOR_RLY_DELTA) && rl[2].t - rl[1].t >= MOTOR_DEAD_TIME_MS
          && rl[2].t - rl[1].t <= MOTOR_DEAD_TIME_MS + 10);
    CHECK(!overlap);
    /* A trip in the middle of the star stage opens everything. */
    setup();
    g_cfg.starter_mode = STARTER_STAR_DELTA;
    CHECK(motor_start(now) == MR_OK);
    CHECK(motor_relays() == (MOTOR_RLY_MAIN | MOTOR_RLY_STAR));
    run_ms(1000);
    supply(500000, 500000, 500000);
    run_until(MS_TRIPPED, 5000);
    CHECK(state() == MS_TRIPPED && cause() == MT_OVER_VOLTAGE && motor_relays() == 0);
    CHECK(!overlap);
}

static double analytic_trip_s(double i_over_flc, int cls)
{
    double x = pow(i_over_flc / 1.05, 2);
    return -cls * 40.0 * log(1 - 1 / x);
}

static uint32_t overload_trip_ms(double mult, int cls, uint32_t limit)
{
    setup();
    g_cfg.trip_class = (uint8_t)cls;
    int32_t i = (int32_t)(mult * 10000);
    load(i, i, i);
    CHECK(motor_start(now) == MR_OK);
    uint32_t t = run_until(MS_TRIPPED, limit);
    return state() == MS_TRIPPED && cause() == MT_OVERLOAD ? t : 0;
}

static void test_overload(void)
{
    static const struct { double mult; int cls; } c[] = { {7.2, 10}, {7.2, 20}, {3.0, 10}, {1.5, 10}, {1.2, 10}, {7.2, 5} };
    for (unsigned k = 0; k < sizeof c / sizeof c[0]; k++) {
        double want = analytic_trip_s(c[k].mult, c[k].cls);
        uint32_t got = overload_trip_ms(c[k].mult, c[k].cls, (uint32_t)(want * 2000));
        printf("overload %.1f x FLC class %d: trip after %.2f s, analytic %.2f s\n", c[k].mult, c[k].cls,
               got / 1000.0, want);
        CHECK(got > 0 && fabs(got / 1000.0 - want) / want < 0.05);
    }
    /* IEC 60947-4-1 class 10: 7.2 x FLC must trip within 4..10 s from cold. */
    CHECK(analytic_trip_s(7.2, 10) > 4 && analytic_trip_s(7.2, 10) <= 10);
    /* 1.05 x FLC never trips (one hour). */
    CHECK(overload_trip_ms(1.05, 10, 3600000u) == 0 && state() == MS_RUNNING);
    /* After an overload trip the motor is hot: reset is refused until it has cooled to 50 %. */
    overload_trip_ms(7.2, 10, 20000);
    CHECK(motor_reset(now) == MR_THERMAL);

    run_ms(1080000);   /* 18 min: about 0.51 */
    CHECK(motor_reset(now) == MR_THERMAL);
    run_ms(60000);     /* 19 min: about 0.49 */
    CHECK(motor_reset(now) == MR_OK && state() == MS_IDLE);
}

static void test_voltage_trips(void)
{
    struct { int32_t v[3]; motor_trip_t cause; uint32_t delay; } c[] = {
        { {480000, 480000, 480000}, MT_OVER_VOLTAGE, MOTOR_OV_DELAY_MS },
        { {340000, 340000, 340000}, MT_UNDER_VOLTAGE, MOTOR_UV_DELAY_MS },
        /* L1 lost on a 3-wire supply: L1-L2 and L3-L1 collapse to about half */
        { {240000, 415000, 240000}, MT_PHASE_LOSS, MOTOR_PHASE_LOSS_MS },
        /* 12 % imbalance (setting 10 %): 415, 415, 365 -> avg 398.3, max dev 33.3 = 8.4 %... */
        { {440000, 415000, 360000}, MT_V_IMBALANCE, MOTOR_IMBALANCE_MS },   /* dev 49 / 405 = 12.1 % */
    };
    for (unsigned k = 0; k < sizeof c / sizeof c[0]; k++) {
        setup();
        CHECK(motor_start(now) == MR_OK);
        run_ms(3000);
        CHECK(state() == MS_RUNNING);
        supply(c[k].v[0], c[k].v[1], c[k].v[2]);
        uint32_t t = run_until(MS_TRIPPED, 20000);
        printf("%s: trip after %lu ms (delay %lu ms)\n", motor_trip_str(c[k].cause), (unsigned long)t,
               (unsigned long)c[k].delay);
        CHECK(state() == MS_TRIPPED && cause() == c[k].cause);
        /* the condition is seen at the next 200 ms window, then must hold for the delay */
        CHECK(t >= c[k].delay && t <= c[k].delay + 410);
        CHECK(motor_relays() == 0);
        /* the event carries the readings at the trip */
        CHECK(evs[nev - 1].type == EV_TRIP && evs[nev - 1].meas.vll_mv[0] == c[k].v[0]);
    }
    /* A short dip (below the delay) does not trip. */
    setup();
    CHECK(motor_start(now) == MR_OK);
    run_ms(3000);
    supply(340000, 340000, 340000);
    run_ms(2000);
    supply(415000, 415000, 415000);
    run_ms(10000);
    CHECK(state() == MS_RUNNING);
}

static void test_current_trips(void)
{
    /* current imbalance 30 % (setting 25 %) */
    setup();
    CHECK(motor_start(now) == MR_OK);
    run_ms(3000);
    load(8000, 8000, 4000);   /* avg 6.67, dev 2.67 = 40 % */
    uint32_t t = run_until(MS_TRIPPED, 20000);
    CHECK(cause() == MT_I_IMBALANCE && t >= MOTOR_IMBALANCE_MS && t <= MOTOR_IMBALANCE_MS + 410);
    /* below half FLC the imbalance check is off (light load imbalance is normal) */
    setup();
    CHECK(motor_start(now) == MR_OK);
    load(4500, 4500, 2000);   /* avg 3.67 A: above dry run (3 A), below FLC/2 (5 A); 45 % */
    run_ms(20000);
    CHECK(state() == MS_RUNNING);
    /* current phase loss: one line near zero while loaded */
    setup();
    CHECK(motor_start(now) == MR_OK);
    run_ms(3000);
    load(9000, 9000, 300);
    t = run_until(MS_TRIPPED, 20000);
    CHECK(cause() == MT_I_PHASE_LOSS && t <= MOTOR_PHASE_LOSS_MS + 410);
}

static void test_dry_run_and_restart_delay(void)
{
    setup();
    CHECK(motor_start(now) == MR_OK);
    run_ms(3000);
    load(2000, 2000, 2000);   /* 2 A < 3 A: pump running dry */
    uint32_t t = run_until(MS_TRIPPED, 30000);
    printf("dry run: trip after %lu ms (delay %u s)\n", (unsigned long)t, g_cfg.dry_run_delay_s);
    CHECK(cause() == MT_DRY_RUN && t >= 10000u && t <= 10410u);
    /* auto restart off: stays tripped */
    run_ms(400000);
    CHECK(state() == MS_TRIPPED);
    CHECK(motor_start(now) == MR_TRIPPED);
    CHECK(motor_reset(now) == MR_OK && state() == MS_IDLE);
    /* restart delay counts from the trip (180 s), long gone here; a stop -> start is refused */
    load(8000, 8000, 8000);
    CHECK(motor_start(now) == MR_OK);
    run_ms(3000);
    motor_stop(now);
    run_ms(2200);
    CHECK(motor_start(now) == MR_RESTART_DELAY);
    run_ms(180000 - 2200 - 10);
    CHECK(motor_start(now) == MR_RESTART_DELAY);
    run_ms(20);
    CHECK(motor_start(now) == MR_OK);
}

static void test_auto_restart(void)
{
    setup();
    g_cfg.auto_restart = 1;
    g_cfg.restart_delay_s = 60;
    CHECK(motor_start(now) == MR_OK);
    run_ms(3000);
    supply(330000, 330000, 330000);
    run_until(MS_TRIPPED, 10000);
    CHECK(cause() == MT_UNDER_VOLTAGE);
    run_ms(120000);                 /* supply still low: no restart */
    CHECK(state() == MS_TRIPPED);
    supply(415000, 415000, 415000);
    uint32_t t = run_until(MS_STARTING, 120000);
    printf("auto restart: %lu ms after the supply returned (restart delay 60 s)\n", (unsigned long)t);
    CHECK(t >= 60000 && t <= 60410 && has_event(EV_AUTO_START, MT_NONE));
    /* overload is never restarted automatically */
    overload_trip_ms(7.2, 10, 20000);
    g_cfg.auto_restart = 1;
    run_ms(4000000);
    CHECK(state() == MS_TRIPPED && cause() == MT_OVERLOAD);
}

static void test_max_starts_and_lockout(void)
{
    setup();
    g_cfg.restart_delay_s = 0;
    g_cfg.max_starts_per_hour = 3;
    for (int k = 0; k < 3; k++) {
        CHECK(motor_start(now) == MR_OK);
        run_ms(3000);
        motor_stop(now);
        run_ms(2200);
    }
    CHECK(motor_start(now) == MR_MAX_STARTS);
    run_ms(3600000 - 3 * 5200);
    CHECK(motor_start(now) == MR_OK);   /* the first start is now an hour old */

    /* three motor-side trips (dry run) in an hour -> lockout; reset clears it */
    setup();
    g_cfg.restart_delay_s = 0;
    for (int k = 0; k < 3; k++) {
        load(8000, 8000, 8000);
        CHECK(motor_start(now) == MR_OK);
        run_ms(3000);
        load(1000, 1000, 1000);
        run_ms(11000);
        if (k < 2) {
            CHECK(state() == MS_TRIPPED && cause() == MT_DRY_RUN);
            CHECK(motor_reset(now) == MR_OK);
        }
    }
    CHECK(state() == MS_LOCKOUT && has_event(EV_LOCKOUT, MT_DRY_RUN));
    load(8000, 8000, 8000);
    CHECK(motor_start(now) == MR_LOCKOUT);
    CHECK(motor_reset(now) == MR_OK && motor_start(now) == MR_OK);

    /* supply trips do not count towards lockout: five over-voltage trips in an hour */
    setup();
    g_cfg.restart_delay_s = 0;
    for (int k = 0; k < 5; k++) {
        supply(415000, 415000, 415000);
        run_ms(400);
        CHECK(motor_start(now) == MR_OK);
        run_ms(1000);
        supply(500000, 500000, 500000);
        run_ms(3000);
        CHECK(state() == MS_TRIPPED && cause() == MT_OVER_VOLTAGE);
        CHECK(motor_reset(now) == MR_OK);
    }
    CHECK(!has_event(EV_LOCKOUT, MT_NONE));
}

static void test_contactor_and_no_data(void)
{
    /* welded contactor: current keeps flowing after stop -> lockout */
    setup();
    CHECK(motor_start(now) == MR_OK);
    run_ms(3000);
    welded = 1;
    motor_stop(now);
    run_ms(2400);
    CHECK(state() == MS_LOCKOUT && cause() == MT_CONTACTOR);
    /* current while idle (contactor closed by hand / welded) */
    setup();
    welded = 1;
    run_ms(2600);
    CHECK(state() == MS_LOCKOUT && cause() == MT_CONTACTOR);
    /* measurements stop while running -> fail safe */
    setup();
    CHECK(motor_start(now) == MR_OK);
    run_ms(3000);
    data_on = 0;
    uint32_t t = run_until(MS_TRIPPED, 5000);
    CHECK(cause() == MT_NO_DATA && t > MOTOR_NO_DATA_MS - 200 && t <= MOTOR_NO_DATA_MS + 20);
}

static void test_start_refusals(void)
{
    setup();
    motor_init(now, cb, 0);           /* no measurement yet */
    CHECK(motor_start(now) == MR_NO_DATA);
    setup();
    supply(500000, 500000, 500000);
    run_ms(400);
    CHECK(motor_start(now) == MR_SUPPLY);
    supply(415000, 410000, 240000);   /* phase loss */
    run_ms(400);
    CHECK(motor_start(now) == MR_SUPPLY);
    supply(415000, 415000, 415000);
    run_ms(400);
    CHECK(motor_start(now) == MR_OK);
    CHECK(motor_start(now) == MR_BUSY);
    CHECK(motor_reset(now) == MR_BUSY);
}

static void test_hot_restart(void)
{
    setup();
    load(10000, 10000, 10000);
    CHECK(motor_start(now) == MR_OK);
    run_ms(7200000);
    motor_status_t st;
    motor_status(&st);
    printf("after 2 h at FLC: thermal %u permille\n", st.thermal_permille);
    CHECK(state() == MS_RUNNING && st.thermal_permille >= 140 && st.thermal_permille <= 160);
    motor_stop(now);
    run_ms(180200);
    CHECK(motor_start(now) == MR_OK);
    /* Hot overload: from the 15 % steady state, 7.2 x FLC trips at about 85 % of the cold 8.6 s. */
    run_ms(3600000);
    motor_status(&st);
    CHECK(st.thermal_permille >= 140 && st.thermal_permille <= 160);
    load(72000, 72000, 72000);
    uint32_t t = run_until(MS_TRIPPED, 20000);
    printf("hot 7.2 x FLC trip: %.2f s (cold 8.60 s)\n", t / 1000.0);
    CHECK(cause() == MT_OVERLOAD && t >= 7000 && t <= 7600);
}

static void test_tick_wrap(void)
{
    setup();
    g_cfg.restart_delay_s = 0;
    g_cfg.max_starts_per_hour = 2;
    for (int k = 0; k < 2; k++) {
        CHECK(motor_start(now) == MR_OK);
        run_ms(3000);
        motor_stop(now);
        run_ms(2200);
    }
    CHECK(motor_start(now) == MR_MAX_STARTS);
    uint32_t first = now - 2 * 5200;
    run_ms(3600000);

    now = first;
    run_ms(400);
    motor_status_t st;
    motor_status(&st);
    CHECK(st.starts_last_hour == 0);
    CHECK(motor_start(now) == MR_OK);
}

static void test_power_up(void)
{
    /* Restart delay runs from boot. */
    cfg_defaults(&g_cfg);
    now = 5000;
    nev = 0;
    welded = 0;
    data_on = 1;
    supply(415000, 415000, 415000);
    load(8000, 8000, 8000);
    motor_init(now, cb, 0);
    run_ms(400);
    CHECK(motor_start(now) == MR_RESTART_DELAY);
    run_ms(180000);
    CHECK(motor_start(now) == MR_OK);

    /* Was running before the reset, auto restart on: starts by itself after the delay. */
    g_cfg.auto_restart = 1;
    motor_init(now, cb, 1);
    uint32_t t = run_until(MS_STARTING, 300000);
    CHECK(state() == MS_STARTING && t >= 180000 && t <= 180410 && has_event(EV_AUTO_START, MT_NONE));
    /* ... but not if it was stopped before the reset */
    motor_init(now, cb, 0);
    run_ms(300000);
    CHECK(state() == MS_IDLE);
    /* ... and a stop command cancels a pending automatic restart */
    motor_init(now, cb, 1);
    run_ms(1000);
    motor_stop(now);
    run_ms(300000);
    CHECK(state() == MS_IDLE);
    /* auto restart off: never by itself */
    g_cfg.auto_restart = 0;
    motor_init(now, cb, 1);
    run_ms(300000);
    CHECK(state() == MS_IDLE);
}

static void test_mode_latched(void)
{
    /* motor.starter changed during the star stage: the running start keeps its sequence. */
    setup();
    g_cfg.starter_mode = STARTER_STAR_DELTA;
    CHECK(motor_start(now) == MR_OK);
    run_ms(2000);
    g_cfg.starter_mode = STARTER_DOL;
    run_ms(8000);
    CHECK(state() == MS_RUNNING && motor_relays() == (MOTOR_RLY_MAIN | MOTOR_RLY_DELTA) && !overlap);
}

static void test_interlock(void)
{
    CHECK(motor_safe_relays(MOTOR_RLY_MAIN | MOTOR_RLY_STAR | MOTOR_RLY_DELTA) == 0);
    CHECK(motor_safe_relays(MOTOR_RLY_STAR | MOTOR_RLY_DELTA) == 0);
    CHECK(motor_safe_relays(MOTOR_RLY_MAIN | MOTOR_RLY_STAR) == (MOTOR_RLY_MAIN | MOTOR_RLY_STAR));
    CHECK(motor_safe_relays(MOTOR_RLY_MAIN | MOTOR_RLY_DELTA) == (MOTOR_RLY_MAIN | MOTOR_RLY_DELTA));
    CHECK(motor_safe_relays(0xF8u | MOTOR_RLY_MAIN) == MOTOR_RLY_MAIN);
}

static void test_hot_start_refused(void)
{
    setup();
    load(30000, 30000, 30000);
    CHECK(motor_start(now) == MR_OK);
    run_ms(40000);
    CHECK(state() != MS_TRIPPED);
    motor_stop(now);
    run_ms(180200);
    motor_status_t st;
    motor_status(&st);
    printf("after 40 s at 3 x FLC and 180 s stopped: thermal %u permille\n", st.thermal_permille);
    CHECK(st.thermal_permille > 500 && motor_start(now) == MR_THERMAL);
    run_ms(1200000);   /* 20 min more: below 50 % */
    CHECK(motor_start(now) == MR_OK);
}

static void test_stop_cancels_auto_restart(void)
{
    setup();
    g_cfg.auto_restart = 1;
    g_cfg.restart_delay_s = 10;
    CHECK(motor_start(now) == MR_OK);
    run_ms(3000);
    supply(330000, 330000, 330000);
    run_until(MS_TRIPPED, 10000);
    CHECK(cause() == MT_UNDER_VOLTAGE);
    motor_stop(now);                  /* operator: stay off */
    supply(415000, 415000, 415000);
    run_ms(60000);
    CHECK(state() == MS_TRIPPED);
    /* a manual start afterwards re-arms auto restart */
    CHECK(motor_reset(now) == MR_OK && motor_start(now) == MR_OK);
    run_ms(3000);
    supply(330000, 330000, 330000);
    run_until(MS_TRIPPED, 10000);
    supply(415000, 415000, 415000);
    CHECK(run_until(MS_STARTING, 30000) <= 10410 && state() == MS_STARTING);
}

static void test_strings(void)
{
    for (int i = 0; i < MT_COUNT; i++) CHECK(strcmp(motor_trip_str((motor_trip_t)i), "?") != 0);
    CHECK(strcmp(motor_state_str(MS_LOCKOUT), "LOCKOUT") == 0);
    CHECK(strcmp(motor_result_str(MR_THERMAL), "motor still hot") == 0);
}

int main(void)
{
    test_dol_start_stop();
    test_star_delta();
    test_overload();
    test_voltage_trips();
    test_current_trips();
    test_dry_run_and_restart_delay();
    test_auto_restart();
    test_max_starts_and_lockout();
    test_contactor_and_no_data();
    test_start_refusals();
    test_hot_restart();
    test_tick_wrap();
    test_power_up();
    test_mode_latched();
    test_interlock();
    test_hot_start_refused();
    test_stop_cancels_auto_restart();
    test_strings();
    return CHECK_DONE();
}
