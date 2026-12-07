#include "modem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LADDER_STEPS 6u   /* retry x2, reset x2, power cycle x2, then back-off */

void modem_default_timing(mdm_timing_t *t)
{
    *t = (mdm_timing_t){
        .vbat_settle = 500, .pwrkey_on = 2500, .status_wait = 10000, .boot_wait = 8000,
        .pwrkey_off = 3500, .off_wait = 65000, .vbat_off = 2000, .reset_pulse = 300,
        .reg_timeout = 120000, .pdp_timeout = 160000, .sim_wait = 20000, .health_period = 30000,
        .backoff_min = 30000, .backoff_max = 600000,
    };
}

const char *modem_state_str(mdm_state_t s)
{
    static const char *const n[] = { "off", "power-on", "booting", "probe", "init", "sim", "registration",
                                     "data", "online", "resetting", "power-cycle", "back-off", "stopped" };
    return (unsigned)s < sizeof n / sizeof *n ? n[s] : "?";
}

/* ------------------------------------------------------------------ helpers */

static void set_state(modem_t *m, mdm_state_t s)
{
    m->st.state = s;
    m->st.state_since = m->now;
    m->step = 0;
    m->tries = 0;
    m->cmd_out = false;
    m->cmd_done = false;
    m->next_at = 0;
}

static void done_cb(const at_done_t *d, void *ctx)
{
    modem_t *m = ctx;
    m->res = d->result;
    m->res_code = d->code;
    size_t n = d->rsp_len < sizeof m->rsp - 1u ? d->rsp_len : sizeof m->rsp - 1u;
    memcpy(m->rsp, d->rsp, n);
    m->rsp[n] = '\0';
    m->at_alive = d->result != AT_TIMEOUT && d->result != AT_ABORTED;
    m->cmd_out = false;
    m->cmd_done = true;
}

/* Runs one command of the current step. Returns true when its result is in m->res / m->rsp. */
static bool run(modem_t *m, const char *cmd, uint32_t timeout, const char *prefix)
{
    if (m->cmd_done) return true;
    if (!m->cmd_out && (int32_t)(m->now - m->next_at) >= 0) {
        at_cmd_t c = { .cmd = cmd, .timeout_ms = timeout, .rsp_prefix = prefix, .done = done_cb, .ctx = m };
        if (at_submit(&m->at, &c) == 0) m->cmd_out = true;
    }
    return false;
}

static void next_step(modem_t *m)
{
    m->step++;
    m->tries = 0;
    m->cmd_done = false;
    m->next_at = 0;
}

static void again(modem_t *m, uint32_t delay_ms)   /* repeat the same command later */
{
    m->tries++;
    m->cmd_done = false;
    m->next_at = m->now + delay_ms;
}

static bool ok(const modem_t *m) { return m->res == AT_OK; }

static void fail_text(modem_t *m, const char *why)
{
    m->st.last_failure = why;
    m->st.last_error = m->res == AT_CME_ERROR ? m->res_code : 0;
    m->st.failures++;
}

/* A step is out of retries. Climb the recovery ladder. */
static void escalate(modem_t *m, const char *why)
{
    fail_text(m, why);
    bool alive = m->at_alive;   /* an abort is not a timeout: the module may still answer AT+CFUN=1,1 */
    at_abort_all(&m->at);
    m->at_alive = alive;
    m->cmd_out = false;
    uint8_t rung = m->attempts++;
    m->st.retry_level = (uint8_t)(rung / 2u + 1u);
    if (rung < 2u) {
        set_state(m, MDM_PROBE);                        /* just try the bring-up again */
    } else if (rung < 4u) {
        set_state(m, MDM_RESETTING);
    } else if (rung < LADDER_STEPS) {
        set_state(m, MDM_POWER_CYCLE);
    } else {
        m->attempts = 0;
        m->backoff = m->backoff ? (m->backoff * 2u > m->t.backoff_max ? m->t.backoff_max : m->backoff * 2u) : m->t.backoff_min;
        set_state(m, MDM_BACKOFF);
    }
}

/* A cause that no reset can fix (no SIM, SIM PIN): wait a long time instead of climbing the ladder. */
static void give_up(modem_t *m, const char *why)
{
    fail_text(m, why);
    at_abort_all(&m->at);
    m->cmd_out = false;
    m->backoff = m->t.backoff_min;
    set_state(m, MDM_BACKOFF);
}

/* ------------------------------------------------------------------ URC handlers */

static void urc_rdy(const char *line, void *ctx) { (void)line; ((modem_t *)ctx)->rdy_seen = true; }

static void urc_reg(const char *line, void *ctx)
{
    modem_t *m = ctx;
    int v[2];
    if (at_parse_ints(line, v, 2) < 1) return;
    bool eps = strncmp(line, "+CEREG", 6) == 0;
    if (eps) m->st.cereg = v[0]; else m->st.creg = v[0];
    m->pending_reg_urc = 1;
}

static void urc_qiurc(const char *line, void *ctx)
{
    modem_t *m = ctx;
    if (strstr(line, "\"pdpdeact\"")) {
        m->st.pdp_active = false;
        m->deact_pending = true;   /* the manual: after pdpdeact the host must AT+QIDEACT before activating again */
        if (m->st.state == MDM_ONLINE) set_state(m, MDM_PDP);
    }
}

void modem_data_reset(modem_t *m)
{
    if (m->st.state != MDM_ONLINE) return;
    m->st.pdp_active = false;
    m->deact_pending = true;
    set_state(m, MDM_PDP);
}

static void urc_powered_down(const char *line, void *ctx)
{
    (void)line;
    modem_t *m = ctx;
    if (m->st.state >= MDM_PROBE && m->st.state <= MDM_ONLINE) {
        m->st.last_failure = "module powered down by itself";
        m->st.failures++;
        set_state(m, MDM_POWER_CYCLE);
    }
}

static void urc_ignore(const char *line, void *ctx) { (void)line; (void)ctx; }

/* ------------------------------------------------------------------ init */

void modem_init(modem_t *m, const mdm_ops_t *ops, const mdm_timing_t *timing)
{
    memset(m, 0, sizeof *m);
    m->ops = *ops;
    if (timing) m->t = *timing; else modem_default_timing(&m->t);
    at_init(&m->at, ops->write, ops->ctx);
    at_add_urc(&m->at, "+CEREG:", urc_reg, m);
    at_add_urc(&m->at, "+CREG:", urc_reg, m);
    at_add_urc(&m->at, "+QIURC:", urc_qiurc, m);
    at_add_urc(&m->at, "RDY", urc_rdy, m);
    at_add_urc(&m->at, "POWERED DOWN", urc_powered_down, m);
    at_add_urc(&m->at, "NORMAL POWER DOWN", urc_powered_down, m);
    at_add_urc(&m->at, "+CPIN:", urc_ignore, m);
    at_add_urc(&m->at, "APP RDY", urc_ignore, m);
    at_add_urc(&m->at, "+CFUN:", urc_ignore, m);
    m->st.state = MDM_OFF;
    m->st.csq = 99;
    m->st.creg = m->st.cereg = m->st.act = -1;
}

void modem_set_apn(modem_t *m, const char *apn, const char *user, const char *pass)
{
    snprintf(m->apn, sizeof m->apn, "%s", apn ? apn : "");
    snprintf(m->user, sizeof m->user, "%s", user ? user : "");
    snprintf(m->pass, sizeof m->pass, "%s", pass ? pass : "");
}

void modem_start(modem_t *m)
{
    m->enabled = true;
    if (m->st.state == MDM_OFF || m->st.state == MDM_STOPPED) {
        m->attempts = 0;
        set_state(m, MDM_POWER_ON);
    }
}

void modem_stop(modem_t *m)
{
    m->enabled = false;
    at_abort_all(&m->at);
    m->st.online_since = 0;
    m->st.registered = m->st.pdp_active = false;
    set_state(m, MDM_POWER_CYCLE);   /* the cycle ends in STOPPED while not enabled */
}

void modem_rx(modem_t *m, uint8_t byte, uint32_t now_ms)
{
    m->now = now_ms;
    at_rx(&m->at, byte, now_ms);
}

bool modem_online(const modem_t *m) { return m->st.state == MDM_ONLINE; }

int modem_at_submit(modem_t *m, const at_cmd_t *c)
{
    if (m->st.state != MDM_ONLINE) return -1;
    return at_submit(&m->at, c);
}

/* ------------------------------------------------------------------ state handlers */

static void st_power_on(modem_t *m)
{
    switch (m->step) {
    case 0:
        m->ops.reset_n(false);
        m->ops.pwr_en(true);
        m->ops.pwrkey(false);
        m->rdy_seen = false;
        m->st.power_ons++;
        if (m->ops.status_on()) {                  /* already running (the MCU restarted alone): no pulse, it would switch it off */
            set_state(m, MDM_BOOTING);
            break;
        }
        m->next_at = m->now + m->t.vbat_settle;
        m->step = 1;
        break;
    case 1:
        if ((int32_t)(m->now - m->next_at) >= 0) {
            m->ops.pwrkey(true);
            m->next_at = m->now + m->t.pwrkey_on;
            m->step = 2;
        }
        break;
    case 2:
        if ((int32_t)(m->now - m->next_at) >= 0) {
            m->ops.pwrkey(false);
            m->phase_start = m->now;
            m->step = 3;
        }
        break;
    default:
        if (m->ops.status_on()) {
            set_state(m, MDM_BOOTING);
        } else if (m->now - m->phase_start >= m->t.status_wait) {
            escalate(m, "no STATUS after the PWRKEY pulse");
        }
        break;
    }
}

static void st_booting(modem_t *m)
{
    uint32_t in = m->now - m->st.state_since;
    bool on = m->ops.status_on();
    if (on && ((m->rdy_seen && in >= 300) || in >= 2500)) {
        set_state(m, MDM_PROBE);
    } else if (in >= m->t.status_wait + m->t.boot_wait) {
        escalate(m, "module did not come up");
    }
}

static void st_probe(modem_t *m)
{
    if (!run(m, "AT", 500, NULL)) return;
    if (ok(m)) {
        set_state(m, MDM_INIT);
    } else if (m->tries >= 30) {
        escalate(m, "no answer to AT");
    } else {
        again(m, 300);
    }
}

static void parse_imei(modem_t *m, const char *r) { snprintf(m->st.imei, sizeof m->st.imei, "%.15s", r); }
static void parse_fw(modem_t *m, const char *r) { snprintf(m->st.fw, sizeof m->st.fw, "%.31s", r); }

static const struct { const char *cmd; uint32_t to; bool critical; void (*parse)(modem_t *, const char *); } INIT_STEPS[] = {
    { "ATE0", 500, true, NULL },                  /* echo off */
    { "AT+CMEE=1", 500, true, NULL },             /* numeric +CME ERROR codes */
    { "AT+IFC=2,2", 500, false, NULL },           /* RTS/CTS flow control on the module side */
    { "AT+GSN", 500, true, parse_imei },          /* IMEI */
    { "AT+CGMR", 500, false, parse_fw },          /* firmware revision */
};

static void st_init(modem_t *m)
{
    unsigned n = sizeof INIT_STEPS / sizeof *INIT_STEPS;
    if (m->step >= n) { set_state(m, MDM_SIM); return; }
    if (!run(m, INIT_STEPS[m->step].cmd, INIT_STEPS[m->step].to, NULL)) return;
    if (ok(m)) {
        if (INIT_STEPS[m->step].parse) INIT_STEPS[m->step].parse(m, m->rsp);
        next_step(m);
    } else if (!INIT_STEPS[m->step].critical) {
        next_step(m);
    } else if (m->tries >= 2) {
        escalate(m, "init command failed");
    } else {
        again(m, 500);
    }
}

static void st_sim(modem_t *m)
{
    switch (m->step) {
    case 0:
        if (!run(m, "AT+CPIN?", 5000, "+CPIN:")) return;
        if (ok(m) && strstr(m->rsp, "READY")) {
            m->st.sim_ready = true;
            next_step(m);
        } else if (ok(m) && strstr(m->rsp, "SIM PIN")) {
            m->st.sim_ready = false;
            give_up(m, "SIM is PIN locked");
        } else if (ok(m) && strstr(m->rsp, "SIM PUK")) {
            m->st.sim_ready = false;
            give_up(m, "SIM is PUK locked");
        } else if (m->now - m->st.state_since >= m->t.sim_wait) {
            m->st.sim_ready = false;
            if (m->res == AT_CME_ERROR && m->res_code == 10) give_up(m, "no SIM card");
            else escalate(m, "SIM not ready");
        } else {
            again(m, 1000);   /* the SIM needs a few seconds after power-up */
        }
        break;
    case 1:
        if (!run(m, "AT+QCCID", 1000, "+QCCID:")) return;
        if (ok(m)) {
            const char *l = at_find_line(m->rsp, "+QCCID:");
            if (l) { l += 7; while (*l == ' ') l++; snprintf(m->st.iccid, sizeof m->st.iccid, "%.20s", l); }
            next_step(m);
        } else if (m->tries >= 2) {
            escalate(m, "ICCID not readable");
        } else {
            again(m, 500);
        }
        break;
    default:
        if (!run(m, "AT+CIMI", 1000, NULL)) return;
        if (ok(m)) {
            snprintf(m->st.imsi, sizeof m->st.imsi, "%.15s", m->rsp);
            set_state(m, MDM_REG);
        } else if (m->tries >= 2) {
            escalate(m, "IMSI not readable");
        } else {
            again(m, 500);
        }
        break;
    }
}

static bool reg_stat_ok(int s) { return s == 1 || s == 5; }   /* home network or roaming */

static void parse_reg(modem_t *m, bool eps)
{
    int v[4];
    const char *l = at_find_line(m->rsp, eps ? "+CEREG:" : "+CREG:");
    if (l && at_parse_ints(l, v, 4) >= 2) {
        if (eps) m->st.cereg = v[1]; else m->st.creg = v[1];
    }
}

static void st_reg(modem_t *m)
{
    if (m->now - m->st.state_since >= m->t.reg_timeout) {
        escalate(m, "not registered in time");
        return;
    }
    switch (m->step) {
    case 0:
        if (!run(m, "AT+CEREG?", 1000, "+CEREG:")) return;
        if (ok(m)) parse_reg(m, true);
        m->cmd_done = false;
        m->step = 1;
        break;
    case 1:
        if (!run(m, "AT+CREG?", 1000, "+CREG:")) return;
        if (ok(m)) parse_reg(m, false);
        m->cmd_done = false;
        if (reg_stat_ok(m->st.cereg) || reg_stat_ok(m->st.creg)) {
            m->st.registered = true;
            m->step = 2;
        } else {
            m->step = 0;
            m->next_at = m->now + 2000;
        }
        break;
    case 2:
        if (!run(m, "AT+CSQ", 1000, "+CSQ:")) return;
        if (ok(m)) {
            int v[2];
            const char *l = at_find_line(m->rsp, "+CSQ:");
            if (l && at_parse_ints(l, v, 2) >= 1) m->st.csq = v[0];
        }
        next_step(m);
        break;
    default:
        if (!run(m, "AT+COPS?", 3000, "+COPS:")) return;
        if (ok(m)) {
            const char *l = at_find_line(m->rsp, "+COPS:");
            if (l) {
                int v[4];
                int n = at_parse_ints(l, v, 4);
                if (!at_get_string(l, 0, m->st.oper, sizeof m->st.oper)) m->st.oper[0] = '\0';
                m->st.act = n >= 3 ? v[2] : -1;
            }
        }
        set_state(m, MDM_PDP);
        break;
    }
}

static int auth_type(const modem_t *m) { return m->user[0] ? 1 : 0; }   /* QICSGP: 0 none, 1 PAP, 2 CHAP (no "either" value exists) */

/* Parses "+QIACT: 1,1,1,"ip"" lines; true if context 1 is active. */
static bool parse_qiact(modem_t *m)
{
    const char *p = m->rsp;
    while ((p = at_find_line(p, "+QIACT:")) != NULL) {
        int v[3];
        if (at_parse_ints(p, v, 3) >= 2 && v[0] == 1 && v[1] == 1) {
            if (!at_get_string(p, 0, m->st.ip, sizeof m->st.ip)) m->st.ip[0] = '\0';
            return true;
        }
        p = strchr(p, '\n');
        if (!p) break;
        p++;
    }
    return false;
}

static void go_online(modem_t *m)
{
    m->st.pdp_active = true;
    m->st.online_since = m->now ? m->now : 1u;
    m->attempts = 0;
    m->backoff = 0;
    m->st.retry_level = 0;
    set_state(m, MDM_ONLINE);
    m->next_at = m->now + m->t.health_period;
}

static void st_pdp(modem_t *m)
{
    char cmd[AT_CMD_MAX];
    if (m->now - m->st.state_since >= m->t.pdp_timeout + 30000u) {
        escalate(m, "data connection not established in time");
        return;
    }
    if (m->step == 0 && m->deact_pending) m->step = 20;
    switch (m->step) {
    case 20:
        if (!run(m, "AT+QIDEACT=1", 40000, NULL)) return;   /* manual: up to 40 s */
        m->deact_pending = false;
        m->cmd_done = false;
        m->step = 0;
        break;
    case 0:   /* packet service attached? */
        if (!run(m, "AT+CGATT?", 3000, "+CGATT:")) return;
        if (ok(m)) {
            const char *l = at_find_line(m->rsp, "+CGATT:");
            int v[1];
            if (l && at_parse_ints(l, v, 1) == 1 && v[0] == 1) { next_step(m); break; }
        }
        if (m->tries >= 10) { escalate(m, "packet service not attached"); break; }
        m->cmd_done = false;
        m->step = 10;   /* attach */
        break;
    case 10:
        if (!run(m, "AT+CGATT=1", 140000, NULL)) return;   /* manual: up to 140 s, network dependent */
        m->cmd_done = false;
        m->tries++;
        m->step = 0;
        m->next_at = m->now + 2000;
        break;
    case 1:
        snprintf(cmd, sizeof cmd, "AT+QICSGP=1,1,\"%s\",\"%s\",\"%s\",%d", m->apn, m->user, m->pass, auth_type(m));
        if (!run(m, cmd, 1000, NULL)) return;
        if (ok(m)) next_step(m);
        else if (m->tries >= 2) escalate(m, "QICSGP rejected");
        else again(m, 500);
        break;
    case 2:   /* already active? (after an MCU restart the module may still hold the context) */
        if (!run(m, "AT+QIACT?", 3000, "+QIACT:")) return;
        if (ok(m) && parse_qiact(m)) go_online(m);
        else next_step(m);
        break;
    case 3:
        if (!run(m, "AT+QIACT=1", m->t.pdp_timeout, NULL)) return;
        if (ok(m)) {
            next_step(m);
        } else if (m->tries >= 2) {
            escalate(m, "QIACT failed");
        } else {
            /* ERROR 563/566 "already active / busy" are retried too */
            again(m, 3000);
        }
        break;
    case 4:
        if (!run(m, "AT+QIACT?", 3000, "+QIACT:")) return;
        if (ok(m) && parse_qiact(m)) {
            go_online(m);
        } else if (m->tries >= 3) {
            escalate(m, "context not active after QIACT");
        } else {
            again(m, 1000);
        }
        break;
    default:
        break;
    }
}

static void st_online(modem_t *m)
{
    if (m->pending_reg_urc) {
        m->pending_reg_urc = 0;
        if (!reg_stat_ok(m->st.cereg) && !reg_stat_ok(m->st.creg) && (m->st.cereg >= 0 || m->st.creg >= 0)) {
            /* registration lost: wait for it back in REG; the context is re-checked afterwards */
            if (m->st.cereg == 2 || m->st.creg == 2 || m->st.cereg == 0 || m->st.creg == 0) {
                m->st.registered = false;
                m->st.online_since = 0;
                set_state(m, MDM_REG);
                return;
            }
        } else {
            m->st.registered = true;
        }
    }
    if ((int32_t)(m->now - m->next_at) < 0) return;
    switch (m->step) {
    case 0:
        if (!run(m, "AT+CSQ", 1000, "+CSQ:")) return;
        if (ok(m)) {
            int v[2];
            const char *l = at_find_line(m->rsp, "+CSQ:");
            if (l && at_parse_ints(l, v, 2) >= 1) m->st.csq = v[0];
            m->tries = 0;
            next_step(m);
        } else if (++m->tries >= 3) {
            escalate(m, "modem stopped answering");
        } else {
            m->cmd_done = false;
        }
        break;
    case 1:
        if (!run(m, "AT+CEREG?", 1000, "+CEREG:")) return;
        if (ok(m)) parse_reg(m, true);
        m->cmd_done = false;
        if (ok(m) && !reg_stat_ok(m->st.cereg) && !reg_stat_ok(m->st.creg)) {
            m->st.registered = false;
            m->st.online_since = 0;
            set_state(m, MDM_REG);
        } else {
            m->step = 2;
        }
        break;
    default:
        if (!run(m, "AT+QIACT?", 3000, "+QIACT:")) return;
        if (ok(m) && !parse_qiact(m)) {
            m->st.pdp_active = false;
            m->st.online_since = 0;
            set_state(m, MDM_PDP);
            break;
        }
        m->cmd_done = false;
        set_state(m, MDM_ONLINE);
        m->next_at = m->now + m->t.health_period;
        break;
    }
}

static void st_resetting(modem_t *m)
{
    switch (m->step) {
    case 0:
        m->st.resets++;
        m->st.ladder_resets++;
        m->st.registered = m->st.pdp_active = false;
        m->st.online_since = 0;
        if (m->at_alive) {
            m->step = 1;   /* soft: AT+CFUN=1,1 */
        } else {
            m->ops.reset_n(true);   /* hard: RESET_N low */
            m->next_at = m->now + m->t.reset_pulse;
            m->step = 2;
        }
        break;
    case 1:
        if (!run(m, "AT+CFUN=1,1", 15000, NULL)) return;
        m->at_alive = false;
        m->rdy_seen = false;
        m->cmd_done = false;
        set_state(m, MDM_BOOTING);
        break;
    default:
        if ((int32_t)(m->now - m->next_at) >= 0) {
            m->ops.reset_n(false);
            m->rdy_seen = false;
            set_state(m, MDM_BOOTING);
        }
        break;
    }
}

static void st_power_cycle(modem_t *m)
{
    switch (m->step) {
    case 0:
        m->st.registered = m->st.pdp_active = false;
        m->st.online_since = 0;
        m->st.power_cycles++;
        m->ops.reset_n(false);
        if (!m->ops.status_on()) { m->step = 3; break; }          /* already off */
        if (m->at_alive) { m->step = 1; break; }                   /* clean: AT+QPOWD=1 */
        m->ops.pwrkey(true);                                       /* PWRKEY low long enough to power off */
        m->next_at = m->now + m->t.pwrkey_off;
        m->step = 2;
        break;
    case 1:
        if (!run(m, "AT+QPOWD=1", 2000, NULL)) return;
        m->cmd_done = false;
        m->phase_start = m->now;
        m->step = 4;
        break;
    case 2:
        if ((int32_t)(m->now - m->next_at) >= 0) {
            m->ops.pwrkey(false);
            m->phase_start = m->now;
            m->step = 4;
        }
        break;
    case 4:   /* wait for STATUS to go high */
        if (!m->ops.status_on() || m->now - m->phase_start >= m->t.off_wait) m->step = 3;
        break;
    case 3:
        m->ops.pwr_en(false);
        m->at_alive = false;
        m->next_at = m->now + m->t.vbat_off;
        m->step = 5;
        break;
    default:
        if ((int32_t)(m->now - m->next_at) >= 0) {
            if (m->enabled) set_state(m, MDM_POWER_ON);
            else set_state(m, MDM_STOPPED);
        }
        break;
    }
}

static void st_backoff(modem_t *m)
{
    if (m->now - m->st.state_since >= m->backoff) {
        m->attempts = 0;
        set_state(m, MDM_POWER_CYCLE);
    }
}

void modem_poll(modem_t *m, uint32_t now_ms)
{
    m->now = now_ms;
    at_poll(&m->at, now_ms);
    /* the module switched itself off (STATUS high) while we were working with it */
    if (m->st.state >= MDM_PROBE && m->st.state <= MDM_ONLINE && !m->ops.status_on()) {
        if (m->t.status_wait && now_ms - m->st.state_since > 1000u) {
            m->st.last_failure = "STATUS went high: module is off";
            m->st.failures++;
            at_abort_all(&m->at);
            m->cmd_out = false;
            set_state(m, MDM_POWER_CYCLE);
            return;
        }
    }
    switch (m->st.state) {
    case MDM_POWER_ON: st_power_on(m); break;
    case MDM_BOOTING: st_booting(m); break;
    case MDM_PROBE: st_probe(m); break;
    case MDM_INIT: st_init(m); break;
    case MDM_SIM: st_sim(m); break;
    case MDM_REG: st_reg(m); break;
    case MDM_PDP: st_pdp(m); break;
    case MDM_ONLINE: st_online(m); break;
    case MDM_RESETTING: st_resetting(m); break;
    case MDM_POWER_CYCLE: st_power_cycle(m); break;
    case MDM_BACKOFF: st_backoff(m); break;
    default: break;
    }
}
