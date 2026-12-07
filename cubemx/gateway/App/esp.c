#include "esp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RESET_MS      100u
#define READY_MS      6000u
#define PROBE_MS      700u
#define PROBES        10u
#define HEALTH_MS     20000u
#define BACKOFF_MIN   5000u
#define BACKOFF_MAX   60000u
#define LOCK_MS       (15u * 60u * 1000u)
#define MAX_WRONG     3u
#define STEPS         6u

#define SRV_INDEX     1
#define CHAR_ANSWER   2
#define CHAR_COMMAND  3

enum { C_IDLE = 0, C_SENT, C_OK, C_FAIL };   /* progress of the command of the current step */

const char *esp_state_str(esp_state_t s)
{
    static const char *const n[] = { "off", "reset", "booting", "probing", "initialising", "advertising", "connected", "back-off" };
    return (unsigned)s < sizeof n / sizeof n[0] ? n[s] : "?";
}

static void set_state(esp_t *e, esp_state_t s, uint32_t now) { e->state = s; e->state_since = now; }

/* any failure: module off, wait, start again (the wait doubles up to a minute) */
static void fail(esp_t *e, const char *why, uint32_t now)
{
    snprintf(e->last_failure, sizeof e->last_failure, "%s", why);
    e->st.init_failures++;
    at_abort_all(&e->at);
    e->ops.en(false);
    e->conn = -1;
    e->cmd = C_IDLE;
    set_state(e, ES_BACKOFF, now);
    if (e->backoff_ms == 0) e->backoff_ms = BACKOFF_MIN;
}

/* ---- parsing ---- */

static bool printable(const char *s) { for (; *s; s++) if ((unsigned char)*s < 0x20 || (unsigned char)*s > 0x7E) return false; return true; }

/* one decimal field ending at ',' (or at the end if last); empty is allowed only if allow_empty */
static const char *num_field(const char *p, int *out, bool *empty)
{
    const char *q = p;
    int v = 0;
    while (*q >= '0' && *q <= '9') { v = v * 10 + (*q - '0'); if (v > 100000) return NULL; q++; }
    if (*q != ',') return NULL;
    *empty = (q == p);
    *out = v;
    return q + 1;
}

int esp_parse_write(const char *line, esp_write_t *w)
{
    static const char P[] = "+WRITE:";
    if (strncmp(line, P, sizeof P - 1) != 0) return -1;
    const char *p = line + sizeof P - 1;
    bool em;
    int desc = 0;
    memset(w, 0, sizeof *w);
    if (!(p = num_field(p, &w->conn, &em)) || em) return -1;
    if (!(p = num_field(p, &w->srv, &em)) || em) return -1;
    if (!(p = num_field(p, &w->chr, &em)) || em) return -1;
    if (!(p = num_field(p, &desc, &em))) return -1;
    w->has_desc = !em;
    if (!(p = num_field(p, &w->len, &em)) || em) return -1;
    size_t n = strlen(p);
    if (n > ESP_WRITE_MAX) return -1;
    memcpy(w->value, p, n + 1u);
    return 0;
}

/* ---- AT callbacks ---- */

static void step_done(const at_done_t *d, void *ctx)
{
    esp_t *e = ctx;
    e->cmd = d->result == AT_OK ? C_OK : C_FAIL;
}

static void health_done(const at_done_t *d, void *ctx)
{
    esp_t *e = ctx;
    if (d->result == AT_OK) e->health_miss = 0;
    else if (d->result != AT_ABORTED) e->health_miss++;
}

static void adv_done(const at_done_t *d, void *ctx)
{
    esp_t *e = ctx;
    if (d->result != AT_OK && d->result != AT_ABORTED) e->adv_failed = true;
}

static void reply_done(const at_done_t *d, void *ctx)
{
    esp_t *e = ctx;
    if (d->result == AT_OK) e->st.replies++;
    else if (d->result != AT_ABORTED) e->st.reply_failures++;
}

static void urc_ready(const char *line, void *ctx)
{
    (void)line;
    esp_t *e = ctx;
    e->ready_seen = true;
    if (e->state == ES_INIT || e->state == ES_ADVERTISING || e->state == ES_CONNECTED) e->restarted = true;   /* it restarted by itself */
}

static void urc_conn(const char *line, void *ctx)
{
    esp_t *e = ctx;
    int v = atoi(line + sizeof "+BLECONN:" - 1);
    if (strchr(line, '"') == NULL) return;            /* "+BLECONN:0,-1" is a failed outgoing connection, not ours */
    e->conn = v;
    e->st.connects++;
    if (e->state == ES_ADVERTISING || e->state == ES_INIT) e->state = ES_CONNECTED;
}

static void urc_disc(const char *line, void *ctx)
{
    (void)line;
    esp_t *e = ctx;
    e->st.disconnects++;
    e->conn = -1;
    if (e->state == ES_CONNECTED) e->readvertise = true;
}

static void urc_write(const char *line, void *ctx)
{
    esp_t *e = ctx;
    esp_write_t w;
    e->st.writes++;
    if (esp_parse_write(line, &w) != 0 || w.srv != SRV_INDEX || w.chr != CHAR_COMMAND || w.has_desc ||
        w.len < 1 || (size_t)w.len != strlen(w.value) || !printable(w.value) || e->have_pending) {
        e->st.ignored++;
        return;
    }
    memcpy(e->pending, w.value, strlen(w.value) + 1u);
    e->have_pending = true;
}

/* ---- setup ---- */

void esp_init(esp_t *e, const esp_ops_t *ops, const rcmd_env_t *env, const char *pin, const char *name)
{
    memset(e, 0, sizeof *e);
    e->ops = *ops;
    e->env = *env;
    e->env.local = true;
    e->pin = pin;
    e->conn = -1;
    size_t j = 0;
    for (size_t i = 0; name && name[i] && j < ESP_NAME_MAX; i++) {     /* only characters that cannot break the AT line */
        char c = name[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == ' ';
        e->name[j++] = ok ? c : '_';
    }
    if (j == 0) { memcpy(e->name, "CTX-GW", 7); j = 6; }
    e->name[j] = '\0';
    at_init(&e->at, ops->write, ops->ctx);
    at_add_urc(&e->at, "ready", urc_ready, e);
    at_add_urc(&e->at, "+BLECONN:", urc_conn, e);
    at_add_urc(&e->at, "+BLEDISCONN:", urc_disc, e);
    at_add_urc(&e->at, "+WRITE:", urc_write, e);
}

void esp_start(esp_t *e, uint32_t now)
{
    e->enabled = true;
    e->backoff_ms = 0;
    e->ops.en(false);
    set_state(e, ES_RESET, now);
}

void esp_stop(esp_t *e)
{
    e->enabled = false;
    at_abort_all(&e->at);
    e->ops.en(false);
    e->conn = -1;
    e->state = ES_OFF;
}

void esp_rx(esp_t *e, uint8_t b, uint32_t now) { at_rx(&e->at, b, now); }

/* ---- the application protocol ---- */

static bool pin_equal(const char *a, const char *b)
{
    unsigned char d = 0;
    for (size_t i = 0; i < 8; i++) d |= (unsigned char)((i < strlen(a) ? a[i] : 0) ^ (i < strlen(b) ? b[i] : 0));   /* time does not depend on where it differs */
    return d == 0 && strlen(a) <= 7 && strlen(b) <= 7;
}

static void send_reply(esp_t *e, const char *text)
{
    char cmd[48];
    size_t n = strlen(text);
    if (n > ESP_REPLY_MAX) n = ESP_REPLY_MAX;
    snprintf(cmd, sizeof cmd, "AT+BLEGATTSSETATTR=%d,%d,,%u", SRV_INDEX, CHAR_ANSWER, (unsigned)n);
    at_cmd_t c = { .cmd = cmd, .timeout_ms = 2000, .data = text, .data_len = (uint16_t)n, .prompt_gt = true, .done = reply_done, .ctx = e };
    if (at_submit(&e->at, &c) != 0) e->st.reply_failures++;
}

static void handle_write(esp_t *e, uint32_t now)
{
    char text[ESP_WRITE_MAX + 1];
    char reply[ESP_REPLY_MAX + 1];
    memcpy(text, e->pending, sizeof text);
    e->have_pending = false;
    if (e->locked && (int32_t)(now - e->locked_until) >= 0) { e->locked = false; e->wrong_pins = 0; }
    char *p = text;
    while (*p == ' ') p++;
    char *sp = strchr(p, ' ');
    const char *cmd = "";
    if (sp) { *sp++ = '\0'; while (*sp == ' ') sp++; cmd = sp; }
    size_t cl = strlen(cmd);
    while (cl && cmd[cl - 1] == ' ') ((char *)cmd)[--cl] = '\0';
    if (e->locked) { e->st.locked++; send_reply(e, "ERR denied"); return; }
    if (!e->pin[0]) { e->st.denied++; send_reply(e, "ERR denied"); return; }
    if (!pin_equal(p, e->pin)) {
        e->st.denied++;
        if (++e->wrong_pins >= MAX_WRONG) { e->locked = true; e->locked_until = now + LOCK_MS; }
        send_reply(e, "ERR denied");
        return;
    }
    e->wrong_pins = 0;
    switch (rcmd_run(&e->env, cmd, reply, sizeof reply)) {
    case RC_DONE: e->st.executed++; break;
    case RC_REFUSED: e->st.refused++; break;
    default: e->st.bad++; break;
    }
    send_reply(e, reply);
}

static const char *step_cmd(const esp_t *e, uint8_t step, char *buf, size_t n)
{
    switch (step) {
    case 0: return "ATE0";
    case 1: return "AT+BLEINIT=2";
    case 2: snprintf(buf, n, "AT+BLENAME=\"%s\"", e->name); return buf;
    case 3: return "AT+BLEGATTSSRVCRE";
    case 4: return "AT+BLEGATTSSRVSTART";
    default: return "AT+BLEADVSTART";
    }
}

void esp_poll(esp_t *e, uint32_t now)
{
    at_poll(&e->at, now);
    uint32_t el = now - e->state_since;
    char buf[48];
    switch (e->state) {
    case ES_OFF: break;
    case ES_RESET:
        if (el >= RESET_MS) { e->ready_seen = false; e->ops.en(true); e->st.resets++; set_state(e, ES_BOOT, now); }
        break;
    case ES_BOOT:
        if (e->ready_seen) { e->step = 0; e->cmd = C_IDLE; set_state(e, ES_INIT, now); }
        else if (el >= READY_MS) { e->probes = 0; e->cmd = C_IDLE; set_state(e, ES_PROBE, now); }
        break;
    case ES_PROBE:
        if (e->ready_seen) { e->step = 0; e->cmd = C_IDLE; set_state(e, ES_INIT, now); break; }
        if (e->cmd == C_OK) { e->step = 0; e->cmd = C_IDLE; set_state(e, ES_INIT, now); break; }
        if (e->cmd == C_SENT) break;
        if (e->cmd == C_FAIL) e->cmd = C_IDLE;
        if (el >= (uint32_t)(e->probes + 1u) * PROBE_MS && !at_busy(&e->at)) {
            if (e->probes >= PROBES) { fail(e, "no answer to AT", now); break; }
            e->probes++;
            at_cmd_t c = { .cmd = "AT", .timeout_ms = 500, .done = step_done, .ctx = e };
            if (at_submit(&e->at, &c) == 0) e->cmd = C_SENT;
        }
        break;
    case ES_INIT:
        if (e->restarted) { e->restarted = false; e->step = 0; e->cmd = C_IDLE; at_abort_all(&e->at); }
        if (e->cmd == C_OK) { e->cmd = C_IDLE; e->step++; }
        else if (e->cmd == C_FAIL) { snprintf(buf, sizeof buf, "init step %u failed", (unsigned)e->step); fail(e, buf, now); break; }
        if (e->step >= STEPS) { e->backoff_ms = 0; e->next_health = now + HEALTH_MS; set_state(e, ES_ADVERTISING, now); break; }
        if (e->cmd == C_IDLE && !at_busy(&e->at)) {
            at_cmd_t c = { .cmd = step_cmd(e, e->step, buf, sizeof buf), .timeout_ms = e->step == 1 ? 5000u : 2000u, .done = step_done, .ctx = e };
            if (at_submit(&e->at, &c) == 0) e->cmd = C_SENT;
        }
        break;
    case ES_ADVERTISING:
    case ES_CONNECTED:
        if (e->restarted) { e->restarted = false; e->step = 0; e->cmd = C_IDLE; e->conn = -1; e->st.init_failures++; at_abort_all(&e->at); set_state(e, ES_INIT, now); break; }
        if (e->adv_failed) { e->adv_failed = false; fail(e, "advertising did not restart", now); break; }
        if (e->health_miss >= 3) { e->st.health_failures++; e->health_miss = 0; fail(e, "no answer to AT", now); break; }
        if (e->readvertise) {
            e->readvertise = false;
            at_cmd_t c = { .cmd = "AT+BLEADVSTART", .timeout_ms = 2000, .done = adv_done, .ctx = e };
            (void)at_submit(&e->at, &c);
            set_state(e, ES_ADVERTISING, now);
        }
        if (e->have_pending) handle_write(e, now);
        if ((int32_t)(now - e->next_health) >= 0) {
            e->next_health = now + HEALTH_MS;
            if (!at_busy(&e->at)) {
                at_cmd_t c = { .cmd = "AT", .timeout_ms = 1000, .done = health_done, .ctx = e };
                (void)at_submit(&e->at, &c);
            }
        }
        break;
    case ES_BACKOFF:
        if (el >= e->backoff_ms) {
            e->backoff_ms = e->backoff_ms * 2u > BACKOFF_MAX ? BACKOFF_MAX : e->backoff_ms * 2u;
            set_state(e, ES_RESET, now);
        }
        break;
    }
}
