#include "mqtt.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sha256.h"

#define CLIENT 0   /* MQTT client index on the module (0..5) */

#define T_CFG_MS      2000u
#define T_OPEN_MS     125000u
#define T_CLOSE_MS    35000u
#define T_CONN_MS     30000u
#define T_SUB_MS      25000u
#define T_PUB_MS      25000u
#define BACKOFF_MIN   5000u
#define BACKOFF_MAX   300000u

static bool due(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

static void event(mqtt_t *s, const char *text)
{
    snprintf(s->last_event, sizeof s->last_event, "%s", text);
    s->event_seq++;
}

const char *mqtt_state_str(mqtt_state_t st)
{
    static const char *const n[] = { "idle", "configuring", "opening", "opening", "connecting", "connecting", "subscribing",
                                     "subscribing", "connected", "closing", "closing", "back-off" };
    return (unsigned)st < sizeof n / sizeof *n ? n[st] : "?";
}

bool mqtt_connected(const mqtt_t *s) { return s->state == MQ_READY; }

void mqtt_init(mqtt_t *s, at_t *at, const mqtt_cfg_t *cfg, const char *imei, bool (*online)(void *),
               size_t (*status_json)(char *, size_t, void *), const rcmd_env_t *env,
               bool (*store_ctr)(uint32_t, void *), void (*data_reset)(void *), void *ctx)
{
    memset(s, 0, sizeof *s);
    s->at = at; s->cfg = cfg; s->imei = imei; s->online = online; s->status_json = status_json; s->env = *env;
    s->store_ctr = store_ctr; s->data_reset = data_reset; s->ctx = ctx;
    s->backoff_ms = BACKOFF_MIN;
}

/* ------------------------------------------------------------------ queue */

int mqtt_publish(mqtt_t *s, const char *suffix, const char *payload, bool retain, uint8_t prio, uint32_t now)
{
    if (!suffix || !payload || !suffix[0] || strlen(suffix) >= MQTT_SUFFIX_MAX) return -1;
    size_t len = strlen(payload);
    if (len > MQTT_PAYLOAD_MAX) return -1;
    if (!s->cfg->enable) return -2;
    if (s->n >= MQTT_QUEUE) {
        /* full: drop the oldest message of the lowest priority present (never the one in flight: slot 0 while publishing) */
        int victim = -1;
        uint8_t first = (s->state == MQ_READY && s->phase != 0) ? 1 : 0;
        for (uint8_t p = 0; p <= 2 && victim < 0; p++) {
            for (uint8_t i = first; i < s->n; i++) {
                if (s->q[i].prio == p) { victim = i; break; }
            }
        }
        if (victim < 0 || s->q[victim].prio > prio) { s->st.dropped++; return 0; }   /* the new one is the least important: drop it */
        memmove(&s->q[victim], &s->q[victim + 1], (size_t)(s->n - victim - 1) * sizeof s->q[0]);
        s->n--;
        s->st.dropped++;
    }
    mqtt_msg_t *m = &s->q[s->n++];
    memset(m, 0, sizeof *m);
    snprintf(m->suffix, sizeof m->suffix, "%s", suffix);
    memcpy(m->payload, payload, len);
    m->len = (uint16_t)len;
    m->retain = retain;
    m->prio = prio;
    m->queued_ms = now;
    s->st.queued++;
    return 0;
}

static void pop_front(mqtt_t *s)
{
    if (s->n == 0) return;
    memmove(&s->q[0], &s->q[1], (size_t)(s->n - 1u) * sizeof s->q[0]);
    s->n--;
}

/* a status message goes in front of everything else (a reconnect is the moment the dashboard wants to know) */
static void push_front_status(mqtt_t *s)
{
    char buf[MQTT_PAYLOAD_MAX + 1];
    if (!s->status_json) return;
    size_t n = s->status_json(buf, sizeof buf, s->ctx);
    if (n == 0 || n > MQTT_PAYLOAD_MAX) return;
    if (s->n >= MQTT_QUEUE) { memmove(&s->q[1], &s->q[2], (size_t)(MQTT_QUEUE - 2) * sizeof s->q[0]); s->n--; s->st.dropped++; }
    memmove(&s->q[1], &s->q[0], (size_t)s->n * sizeof s->q[0]);
    mqtt_msg_t *m = &s->q[0];
    memset(m, 0, sizeof *m);
    snprintf(m->suffix, sizeof m->suffix, "status");
    memcpy(m->payload, buf, n);
    m->len = (uint16_t)n;
    m->retain = 1;
    m->prio = 2;
    m->queued_ms = s->now;
    s->n++;
}

/* ------------------------------------------------------------------ URCs */

static bool starts(const char *l, const char *p) { return strncmp(l, p, strlen(p)) == 0; }

static void on_recv(mqtt_t *s, const char *line)
{
    const char *p = line + strlen("+QMTRECV:");
    char *e;
    long idx = strtol(p, &e, 10);
    if (e == p || *e != ',' || idx != CLIENT) { s->st.recv_other++; return; }   /* "+QMTRECV: 0,<recv_id>" would be the buffered mode: not configured */
    p = e + 1;
    (void)strtol(p, &e, 10);
    if (e == p || e[0] != ',' || e[1] != '"') { s->st.recv_other++; return; }
    const char *topic = e + 2;
    const char *tq = strchr(topic, '"');
    if (!tq || tq[1] != ',') { s->st.recv_other++; return; }
    size_t tlen = (size_t)(tq - topic);
    p = tq + 2;
    long plen = strtol(p, &e, 10);
    if (e == p || e[0] != ',' || e[1] != '"' || plen < 0) { s->st.recv_other++; return; }
    const char *pay = e + 2;
    size_t have = strlen(pay);
    if (have < 1 || pay[have - 1] != '"' || (long)(have - 1u) != plen) { s->st.recv_other++; return; }   /* length must match what arrived */
    char want[MQTT_ROOT_MAX + 8];
    snprintf(want, sizeof want, "%s/cmd", s->root);
    if (tlen != strlen(want) || strncmp(topic, want, tlen) != 0) { s->st.recv_other++; return; }
    if (s->recv_pending || (size_t)plen > MQTT_RECV_MAX) { s->st.recv_dropped++; return; }
    memcpy(s->recv, pay, (size_t)plen);
    s->recv[plen] = '\0';
    s->recv_pending = true;
}

void mqtt_on_urc(mqtt_t *s, const char *line)
{
    int v[6];
    if (starts(line, "+QMTRECV:")) { on_recv(s, line); return; }
    int n = at_parse_ints(line, v, 6);
    if (starts(line, "+QMTOPEN:") && n >= 2 && v[0] == CLIENT) { s->open_res = v[1]; s->f_open = true; }
    else if (starts(line, "+QMTCONN:") && n >= 2 && v[0] == CLIENT) { s->conn_res = v[1]; s->conn_ret = n >= 3 ? v[2] : 0; s->f_conn = true; }
    else if (starts(line, "+QMTSUB:") && n >= 3 && v[0] == CLIENT) { s->sub_id = (uint16_t)v[1]; s->sub_res = v[2]; s->sub_val = n >= 4 ? v[3] : 0; s->f_sub = true; }
    else if (starts(line, "+QMTPUBEX:") && n >= 3 && v[0] == CLIENT) { s->pub_id = v[1]; s->pub_res = v[2]; s->f_pub = true; }
    else if (starts(line, "+QMTCLOSE:") || starts(line, "+QMTDISC:")) { s->f_close = true; }
    else if (starts(line, "+QMTSTAT:") && n >= 2 && v[0] == CLIENT) { s->stat_err = v[1]; s->f_stat = true; }
    else if (starts(line, "+QMTPING:") && n >= 2 && v[0] == CLIENT && v[1] == 1) { s->stat_err = 2; s->f_stat = true; }   /* the client closes the connection; same recovery as a ping timeout */
}

/* ------------------------------------------------------------------ AT plumbing */

static void done_cb(const at_done_t *d, void *ctx)
{
    mqtt_t *s = ctx;
    s->res = d->result;
    s->res_code = d->code;
    s->cmd_out = false;
    s->cmd_done = true;
}

static bool run(mqtt_t *s, const char *cmd, uint32_t timeout, const char *data, uint16_t data_len)
{
    if (s->cmd_done) return true;
    if (!s->cmd_out && due(s->now, s->next_at)) {
        at_cmd_t c = { .cmd = cmd, .timeout_ms = timeout, .data = data, .data_len = data_len, .prompt_gt = data != NULL,
                       .done = done_cb, .ctx = s };
        if (at_submit(s->at, &c) == 0) s->cmd_out = true;
    }
    return false;
}

static void clear_flags(mqtt_t *s) { s->f_open = s->f_conn = s->f_sub = s->f_pub = s->f_close = s->f_stat = false; }

static void goto_state(mqtt_t *s, mqtt_state_t st)
{
    s->state = st;
    s->step = 0;
    s->tries = 0;
    s->cmd_done = false;
    s->deadline = 0;
}

/* a failure: remember why, close what is open, wait, try again */
static void fail(mqtt_t *s, const char *why, bool need_close)
{
    snprintf(s->last_error, sizeof s->last_error, "%s", why);
    event(s, why);
    if (s->state == MQ_READY) s->st.link_lost++; else s->st.connect_fail++;
    goto_state(s, need_close ? MQ_CLOSE : MQ_BACKOFF);
    if (!need_close) { s->next_at = s->now + s->backoff_ms; }
    s->phase = 0;
}

static bool safe_text(const char *t)
{
    for (; *t; t++) if ((unsigned char)*t < 0x20 || (unsigned char)*t > 0x7E || *t == '"' || *t == '\\') return false;
    return true;
}

/* ------------------------------------------------------------------ downlink command */

static int hexval(char c) { return isdigit((unsigned char)c) ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1; }

static void process_recv(mqtt_t *s)
{
    char *p = s->recv;
    s->recv_pending = false;
    if (!s->cfg->key[0]) { s->st.cmd_disabled++; event(s, "command ignored: mqtt.key not set"); return; }
    /* "<counter> <64 hex> <command>" */
    char *e;
    unsigned long long ctr = isdigit((unsigned char)*p) ? strtoull(p, &e, 10) : (e = p, 0);
    if (ctr == 0 || e - p > 10 || *e != ' ' || ctr > 0xFFFFFFFFull) { s->st.cmd_bad_format++; event(s, "command ignored: bad format"); return; }
    char *hexs = e + 1;
    for (int i = 0; i < 64; i++) {
        if (hexval(hexs[i]) < 0) { s->st.cmd_bad_format++; event(s, "command ignored: bad format"); return; }
    }
    if (hexs[64] != ' ' || hexs[65] == '\0') { s->st.cmd_bad_format++; event(s, "command ignored: bad format"); return; }
    char *cmd = hexs + 65;
    char msg[MQTT_RECV_MAX + 16];
    char cs[12];
    memcpy(cs, p, (size_t)(e - p));
    cs[e - p] = '\0';
    int ml = snprintf(msg, sizeof msg, "%s %s", cs, cmd);   /* what is signed: "<counter> <command>", the counter as sent */
    uint8_t mac[32], got[32];
    hmac_sha256(s->cfg->key, strlen(s->cfg->key), msg, (size_t)ml, mac);
    for (int i = 0; i < 32; i++) got[i] = (uint8_t)(hexval(hexs[2 * i]) << 4 | hexval(hexs[2 * i + 1]));
    if (!ct_equal(mac, got, 32)) { s->st.cmd_bad_auth++; event(s, "command ignored: bad signature"); return; }
    uint32_t floor_ctr = s->cfg->cmd_ctr > s->last_ctr ? s->cfg->cmd_ctr : s->last_ctr;
    if ((uint32_t)ctr <= floor_ctr) { s->st.cmd_replay++; event(s, "command ignored: counter not newer (replay)"); return; }
    /* the counter is made permanent first: a power cut after the command must not allow it to be replayed */
    if (s->store_ctr && !s->store_ctr((uint32_t)ctr, s->ctx)) {
        s->st.cmd_refused++;
        event(s, "command refused: counter could not be stored");
        return;
    }
    s->last_ctr = (uint32_t)ctr;
    char reply[150], out[MQTT_PAYLOAD_MAX + 1];
    rcmd_result_t r = rcmd_run(&s->env, cmd, reply, sizeof reply);
    if (r == RC_DONE) s->st.cmd_ok++; else s->st.cmd_refused++;
    event(s, "command accepted");
    snprintf(out, sizeof out, "ctr=%u %s", (unsigned)ctr, reply);
    mqtt_publish(s, "cmd/resp", out, false, 1, s->now);
}

/* ------------------------------------------------------------------ the state machine */

static const char *const CFG_STEPS_FMT[] = {
    "AT+QMTCFG=\"version\",0,4",
    "AT+QMTCFG=\"pdpcid\",0,1",
    "AT+QMTCFG=\"ssl\",0,0",
    "AT+QMTCFG=\"keepalive\",0,%u",
    "AT+QMTCFG=\"session\",0,1",
    "AT+QMTCFG=\"timeout\",0,5,3,0",
    "AT+QMTCFG=\"recv/mode\",0,0,1",
    "AT+QMTCFG=\"send/mode\",0,0",
    "AT+QMTCFG=\"dataformat\",0,0,0",
    NULL,   /* willex, with data */
};
#define N_CFG ((unsigned)(sizeof CFG_STEPS_FMT / sizeof *CFG_STEPS_FMT))
#define CFG_OPTIONAL(i) ((i) == 7u || (i) == 8u)   /* send/mode and dataformat: which of them a given firmware has is not certain, defaults are string */

static const char WILL[] = "{\"state\":\"offline\"}";

static void poll_cfg(mqtt_t *s)
{
    char cmd[AT_CMD_MAX];
    const char *data = NULL;
    uint16_t dlen = 0;
    if (s->step < N_CFG - 1u) {
        snprintf(cmd, sizeof cmd, CFG_STEPS_FMT[s->step], (unsigned)s->cfg->keepalive);
    } else {
        snprintf(cmd, sizeof cmd, "AT+QMTCFG=\"willex\",0,1,1,1,\"%s/status\",%u", s->root, (unsigned)(sizeof WILL - 1u));
        data = WILL;
        dlen = (uint16_t)(sizeof WILL - 1u);
    }
    if (!run(s, cmd, T_CFG_MS, data, dlen)) return;
    bool ok = s->res == AT_OK;
    s->cmd_done = false;
    if (ok || CFG_OPTIONAL(s->step)) {
        if (!ok) event(s, "optional QMTCFG setting not accepted");
        s->step++;
        s->tries = 0;
        if (s->step >= N_CFG) { clear_flags(s); goto_state(s, MQ_OPEN); }
    } else if (++s->tries >= 3) {
        fail(s, "QMTCFG rejected", true);
    } else {
        s->next_at = s->now + 1000u;
    }
}

static void poll_ready(mqtt_t *s)
{
    char cmd[AT_CMD_MAX + 40];
    if (s->f_stat) {
        s->f_stat = false;
        s->st.link_lost++;
        snprintf(s->last_error, sizeof s->last_error, "link lost (QMTSTAT %d)", s->stat_err);
        event(s, s->last_error);
        if (s->stat_err == 2) s->want_data_reset = true;   /* the note: deactivate the PDP context, activate it, then reopen */
        if (s->stat_err == 5) { /* normal close after our DISC */ }
        goto_state(s, MQ_BACKOFF);
        s->phase = 0;
        s->next_at = s->now + (s->want_data_reset ? 15000u : s->backoff_ms);
        at_abort_all(s->at);
        return;
    }
    switch (s->phase) {
    case 0:   /* idle */
        if (s->recv_pending) { process_recv(s); return; }
        if (s->n == 0 || !due(s->now, s->next_at)) return;
        s->msgid = (uint16_t)(s->msgid >= 65535u ? 1u : s->msgid + 1u);
        s->f_pub = false;
        s->phase = 1;
        s->cmd_done = false;
        return;
    case 1:
        {
            mqtt_msg_t *m = &s->q[0];
            snprintf(cmd, sizeof cmd, "AT+QMTPUBEX=0,%u,1,%u,\"%s/%s\",%u", (unsigned)s->msgid, (unsigned)m->retain, s->root, m->suffix, (unsigned)m->len);
            if (!run(s, cmd, T_PUB_MS, m->payload, m->len)) return;
            bool ok = s->res == AT_OK;
            s->cmd_done = false;
            if (ok) { s->phase = 2; s->deadline = s->now + T_PUB_MS; }
            else {
                m->fails++;
                s->st.publish_failed++;
                s->phase = 0;
                if (m->fails >= 3) { fail(s, "QMTPUBEX rejected three times", true); return; }
                s->next_at = s->now + 2000u;
            }
        }
        return;
    case 2:   /* wait for +QMTPUBEX: 0,<msgid>,<result> */
        if (s->f_pub) {
            s->f_pub = false;
            if (s->pub_id != (int)s->msgid) return;   /* a late answer of an earlier attempt */
            if (s->pub_res == 0) { s->st.bytes_published += s->q[0].len; pop_front(s); s->st.published++; s->phase = 0; s->next_at = s->now; s->backoff_ms = BACKOFF_MIN; return; }
            if (s->pub_res == 1) { s->deadline = s->now + T_PUB_MS; return; }   /* the module is retransmitting */
            s->q[0].fails++;
            s->st.publish_failed++;
            fail(s, "publish failed (QMTPUBEX result 2)", true);
            return;
        }
        if (due(s->now, s->deadline)) {
            s->q[0].fails++;
            s->st.publish_failed++;
            fail(s, "publish timed out", true);
        }
        return;
    default:
        s->phase = 0;
        return;
    }
}

void mqtt_poll(mqtt_t *s, uint32_t now_ms)
{
    char cmd[AT_CMD_MAX + 40];
    s->now = now_ms;
    bool on = s->online(s->ctx) && s->cfg->enable && s->imei[0] != '\0';
    if (!on) {
        if (s->state != MQ_IDLE) {
            s->state = MQ_IDLE;
            s->step = s->phase = s->tries = 0;
            s->cmd_out = s->cmd_done = false;
            clear_flags(s);
            s->f_stat = false;
            s->recv_pending = false;
            s->backoff_ms = BACKOFF_MIN;
        }
        return;
    }
    if (s->state == MQ_IDLE) {
        /* the topic root needs the IMEI; a client id with a space or quote would break the command line */
        if (!safe_text(s->imei) || !safe_text(s->cfg->host) || !safe_text(s->cfg->user) || !safe_text(s->cfg->pass) || !s->cfg->host[0]) {
            if (!s->last_error[0]) s->st.bad_config++;
            snprintf(s->last_error, sizeof s->last_error, "bad settings (host empty, or \" or \\ in a text)");
            return;
        }
        snprintf(s->root, sizeof s->root, "ctx/%s", s->imei);
        s->last_error[0] = '\0';
        clear_flags(s);
        goto_state(s, MQ_CFG);
        s->next_at = now_ms;
    }
    switch (s->state) {
    case MQ_CFG:
        poll_cfg(s);
        break;
    case MQ_OPEN:
        snprintf(cmd, sizeof cmd, "AT+QMTOPEN=0,\"%s\",%u", s->cfg->host, (unsigned)s->cfg->port);
        if (!run(s, cmd, T_OPEN_MS, NULL, 0)) break;
        {
            bool ok = s->res == AT_OK;
            s->cmd_done = false;
            if (!ok) { fail(s, "QMTOPEN rejected", true); break; }
            s->state = MQ_OPEN_WAIT;
            s->deadline = now_ms + T_OPEN_MS;
        }
        break;
    case MQ_OPEN_WAIT:
        if (s->f_open) {
            s->f_open = false;
            if (s->open_res == 0) { clear_flags(s); goto_state(s, MQ_CONN); }
            else { char w[48]; snprintf(w, sizeof w, "QMTOPEN result %d", s->open_res); fail(s, w, true); }
        } else if (due(now_ms, s->deadline)) {
            fail(s, "QMTOPEN timed out", true);
        }
        break;
    case MQ_CONN:
        if (s->cfg->user[0]) snprintf(cmd, sizeof cmd, "AT+QMTCONN=0,\"ctx-%s\",\"%s\",\"%s\"", s->imei, s->cfg->user, s->cfg->pass);
        else snprintf(cmd, sizeof cmd, "AT+QMTCONN=0,\"ctx-%s\"", s->imei);
        if (!run(s, cmd, T_CONN_MS, NULL, 0)) break;
        {
            bool ok = s->res == AT_OK;
            s->cmd_done = false;
            if (!ok) { fail(s, "QMTCONN rejected", true); break; }
            s->state = MQ_CONN_WAIT;
            s->deadline = now_ms + T_CONN_MS;
        }
        break;
    case MQ_CONN_WAIT:
        if (s->f_conn) {
            s->f_conn = false;
            if (s->conn_res == 0 && s->conn_ret == 0) {
                s->st.connects++;
                goto_state(s, s->cfg->key[0] ? MQ_SUB : MQ_READY);
                if (s->state == MQ_READY) { s->phase = 0; s->ready_since = now_ms; s->next_at = now_ms; push_front_status(s); s->backoff_ms = BACKOFF_MIN; event(s, "connected"); }
            } else {
                char w[56];
                static const char *const rc[] = { "accepted", "unacceptable protocol version", "identifier rejected", "server unavailable", "bad user name or password", "not authorized" };
                if (s->conn_res == 0 && s->conn_ret >= 0 && s->conn_ret <= 5) snprintf(w, sizeof w, "broker refused: %s", rc[s->conn_ret]);
                else snprintf(w, sizeof w, "QMTCONN result %d,%d", s->conn_res, s->conn_ret);
                fail(s, w, true);
            }
        } else if (s->f_stat) {
            s->f_stat = false;
            fail(s, "link closed while connecting", false);
        } else if (due(now_ms, s->deadline)) {
            fail(s, "QMTCONN timed out", true);
        }
        break;
    case MQ_SUB:
        s->sub_id = 0;
        snprintf(cmd, sizeof cmd, "AT+QMTSUB=0,1,\"%s/cmd\",1", s->root);
        if (!run(s, cmd, T_SUB_MS, NULL, 0)) break;
        {
            bool ok = s->res == AT_OK;
            s->cmd_done = false;
            if (!ok) { fail(s, "QMTSUB rejected", true); break; }
            s->state = MQ_SUB_WAIT;
            s->deadline = now_ms + T_SUB_MS;
        }
        break;
    case MQ_SUB_WAIT:
        if (s->f_sub) {
            s->f_sub = false;
            if (s->sub_res == 0) {
                goto_state(s, MQ_READY);
                s->phase = 0; s->ready_since = now_ms; s->next_at = now_ms; push_front_status(s); s->backoff_ms = BACKOFF_MIN; event(s, "connected");
            } else if (s->sub_res == 2) {
                fail(s, "QMTSUB failed", true);
            } else {
                s->deadline = now_ms + T_SUB_MS;   /* 1 = the module is retransmitting */
            }
        } else if (s->f_stat) {
            s->f_stat = false;
            fail(s, "link closed while subscribing", false);
        } else if (due(now_ms, s->deadline)) {
            fail(s, "QMTSUB timed out", true);
        }
        break;
    case MQ_READY:
        poll_ready(s);
        break;
    case MQ_CLOSE:
        s->f_close = false;
        if (!run(s, "AT+QMTCLOSE=0", T_CLOSE_MS, NULL, 0)) break;
        s->cmd_done = false;
        s->state = MQ_CLOSE_WAIT;   /* ERROR here means there was nothing to close: fine */
        s->deadline = now_ms + (s->res == AT_OK ? T_CLOSE_MS : 0u);
        break;
    case MQ_CLOSE_WAIT:
        if (s->f_close || due(now_ms, s->deadline)) {
            s->f_close = false;
            goto_state(s, MQ_BACKOFF);
            s->phase = 0;
            s->next_at = now_ms + s->backoff_ms;
        }
        break;
    case MQ_BACKOFF:
        if (due(now_ms, s->next_at)) {
            if (s->want_data_reset) { s->want_data_reset = false; if (s->data_reset) s->data_reset(s->ctx); }
            if (s->backoff_ms < BACKOFF_MAX) s->backoff_ms = s->backoff_ms * 2u > BACKOFF_MAX ? BACKOFF_MAX : s->backoff_ms * 2u;
            clear_flags(s);
            goto_state(s, MQ_CFG);   /* the module forgets QMTCFG when it restarts: configure again every time */
            s->next_at = now_ms;
        }
        break;
    default:
        s->state = MQ_IDLE;
        break;
    }
}

int32_t mqtt_slot(const char *rtc, uint32_t period_s)
{
    if (!rtc || strlen(rtc) < 19 || period_s == 0) return -1;
    for (int i = 0; i < 19; i++) {
        bool digit = i != 4 && i != 7 && i != 10 && i != 13 && i != 16;
        if (digit ? !isdigit((unsigned char)rtc[i]) : (rtc[i] != (i == 4 || i == 7 ? '-' : i == 10 ? ' ' : ':'))) return -1;
    }
    uint32_t h = (uint32_t)((rtc[11] - '0') * 10 + (rtc[12] - '0'));
    uint32_t m = (uint32_t)((rtc[14] - '0') * 10 + (rtc[15] - '0'));
    uint32_t s = (uint32_t)((rtc[17] - '0') * 10 + (rtc[18] - '0'));
    if (h > 23 || m > 59 || s > 59) return -1;
    return (int32_t)((h * 3600u + m * 60u + s) / period_s);
}
