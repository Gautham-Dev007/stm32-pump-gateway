#include "sms.h"

#include "rcmd.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ST_INIT = 0, ST_READY };
enum { PH_IDLE = 0, PH_READ, PH_DELETE, PH_SEND, PH_LIST };

static bool due(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

static void event(sms_t *s, const char *text)
{
    snprintf(s->last_event, sizeof s->last_event, "%s", text);
    s->event_seq++;
}

/* ------------------------------------------------------------------ numbers */

static size_t digits(const char *in, char *out, size_t n)
{
    size_t k = 0;
    for (; *in && k + 1u < n; in++) if (isdigit((unsigned char)*in)) out[k++] = *in;
    out[k] = '\0';
    size_t z = 0;   /* a trunk prefix (0) or the international prefix (00) is not part of the number */
    while (out[z] == '0') z++;
    if (z) { memmove(out, out + z, k - z + 1u); k -= z; }
    return k;
}

bool sms_number_match(const char *a, const char *b)
{
    char da[24], db[24];
    size_t la = digits(a, da, sizeof da), lb = digits(b, db, sizeof db);
    if (la == 0 || lb == 0) return false;
    if (la == lb) return strcmp(da, db) == 0;
    while (*a == ' ') a++;
    while (*b == ' ') b++;
    if (*a == '+' && *b == '+') return false;   /* both in international format and different: +1 98765 43210 is not +91 98765 43210 */
    const char *lng = la > lb ? da : db, *sht = la > lb ? db : da;
    size_t ll = la > lb ? la : lb, ls = la > lb ? lb : la;
    return ls >= 10u && strcmp(lng + (ll - ls), sht) == 0;   /* +91 98765 43210 against 0 98765 43210 or 98765 43210 */
}

static int admin_slot(const sms_t *s, const char *from)
{
    for (int i = 0; i < SMS_ADMINS; i++) {
        if (s->admin[i][0] && sms_number_match(s->admin[i], from)) return i;
    }
    return -1;
}

/* ------------------------------------------------------------------ queues */

void sms_init(sms_t *s, at_t *at, const char (*admin)[16], const char *pin, bool (*online)(void *),
              int (*exec)(const char *, char *, size_t, void *), size_t (*status)(char *, size_t, void *), void *ctx)
{
    memset(s, 0, sizeof *s);
    s->at = at; s->admin = admin; s->pin = pin; s->online = online; s->exec = exec; s->status = status; s->ctx = ctx;
}

bool sms_ready(const sms_t *s) { return s->state == ST_READY; }

static void push_pending(sms_t *s, uint16_t idx)
{
    for (uint8_t i = 0; i < s->p_count; i++) {
        if (s->pending[(s->p_head + i) % SMS_PENDING] == idx) return;   /* already queued */
    }

    if (s->cur_index == idx && s->phase == PH_READ) return;
    if (s->p_count >= SMS_PENDING) return;   /* the messages stay in the SIM; the next CMGL at start finds them */
    s->pending[(s->p_head + s->p_count++) % SMS_PENDING] = idx;
}

int sms_send(sms_t *s, const char *to, const char *text, uint32_t now_ms)
{
    if (!to || !text || !to[0] || s->o_count >= SMS_OUTBOX) return -1;
    for (const char *p = to; *p; p++) if (!(isdigit((unsigned char)*p) || *p == '+')) return -1;   /* the number goes into a command line */
    sms_out_t *o = &s->out[(s->o_head + s->o_count++) % SMS_OUTBOX];
    memset(o, 0, sizeof *o);
    snprintf(o->to, sizeof o->to, "%s", to);
    size_t k = 0;
    for (; *text && k < SMS_TEXT_MAX; text++) {
        unsigned char c = (unsigned char)*text;
        if (c == '\r') continue;
        o->text[k++] = (c == '\n') ? ';' : (c >= 0x20 && c < 0x7F && c != 0x1A && c != 0x1B) ? (char)c : '?';
    }
    o->text[k] = '\0';
    o->queued_ms = now_ms;
    return 0;
}

int sms_alarm(sms_t *s, const char *text, uint32_t now_ms)
{
    if (s->have_alarm && strncmp(s->last_alarm, text, SMS_TEXT_MAX) == 0 && (uint32_t)(now_ms - s->last_alarm_ms) < 60000u) {
        return 0;
    }
    snprintf(s->last_alarm, sizeof s->last_alarm, "%s", text);
    s->last_alarm_ms = now_ms;
    s->have_alarm = true;
    int n = 0;
    for (int i = 0; i < SMS_ADMINS; i++) {
        if (!s->admin[i][0]) continue;
        if (sms_send(s, s->admin[i], text, now_ms) == 0) { n++; s->st.alarms++; }
        else s->st.alarms_dropped++;
    }
    return n;
}

/* ------------------------------------------------------------------ AT plumbing */

static void done_cb(const at_done_t *d, void *ctx)
{
    sms_t *s = ctx;
    s->res = d->result;
    s->res_code = d->code;
    size_t n = d->rsp_len < sizeof s->rsp - 1u ? d->rsp_len : sizeof s->rsp - 1u;
    memcpy(s->rsp, d->rsp, n);
    s->rsp[n] = '\0';
    s->cmd_out = false;
    s->cmd_done = true;
}

static bool run(sms_t *s, const char *cmd, uint32_t timeout, const char *prefix, bool no_urc, const char *data, uint16_t data_len)
{
    if (s->cmd_done) return true;
    if (!s->cmd_out && due(s->now, s->next_at)) {
        at_cmd_t c = { .cmd = cmd, .timeout_ms = timeout, .rsp_prefix = prefix, .no_urc = no_urc, .data = data,
                       .data_len = data_len, .done = done_cb, .ctx = s };
        if (at_submit(s->at, &c) == 0) s->cmd_out = true;
    }
    return false;
}

static void finish_cmd(sms_t *s) { s->cmd_done = false; }

/* ------------------------------------------------------------------ message handling */

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == '\t')) s[--n] = '\0';
}

static bool pin_equal(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    unsigned char diff = (unsigned char)(la != lb);
    for (size_t i = 0; i < lb; i++) diff |= (unsigned char)(a[i < la ? i : 0] ^ b[i]);   /* the time does not depend on where they differ */
    return diff == 0;
}

static void handle(sms_t *s, const char *from, char *body, uint32_t now)
{
    s->st.received++;
    int slot = admin_slot(s, from);
    if (slot < 0) { s->st.ignored_sender++; event(s, "ignored: sender not an admin"); return; }
    if (!s->pin[0]) { s->st.ignored_disabled++; event(s, "ignored: SMS commands disabled (no PIN set)"); return; }
    if (s->locked[slot]) {
        if (due(now, s->locked_until[slot])) { s->locked[slot] = false; s->fails[slot] = 0; }
        else { s->st.locked_rx++; event(s, "ignored: admin locked after wrong PINs"); return; }
    }
    trim(body);
    char *p = body;
    while (*p == ' ' || *p == '\t') p++;
    char *sp = p;
    while (*sp && *sp != ' ' && *sp != '\t') sp++;
    char saved = *sp;
    *sp = '\0';
    bool pin_ok = pin_equal(p, s->pin);
    *sp = saved;
    if (!pin_ok) {
        s->st.wrong_pin++;
        if (++s->fails[slot] >= SMS_PIN_TRIES) {
            s->locked[slot] = true;
            s->locked_until[slot] = now + SMS_LOCK_MS;
            event(s, "admin locked: 3 wrong PINs");
        } else {
            event(s, "ignored: wrong PIN");
        }
        return;
    }
    s->fails[slot] = 0;
    p = sp;
    while (*p == ' ' || *p == '\t') p++;
    event(s, "command accepted");
    char msg[SMS_TEXT_MAX + 1];
    rcmd_env_t env = { .exec = s->exec, .status = s->status, .ctx = s->ctx };
    switch (rcmd_run(&env, p, msg, sizeof msg)) {
    case RC_DONE: s->st.executed++; break;
    case RC_REFUSED: s->st.refused++; break;
    default: s->st.bad_command++; break;
    }
    sms_send(s, s->admin[slot], msg, now);
}

/* "+CMGR: "REC UNREAD","+919876543210",,"26/12/06,10:00:00+22"" then the body lines */
static bool parse_cmgr(const char *rsp, char *from, size_t fromlen, char *body, size_t bodylen)
{
    const char *l = at_find_line(rsp, "+CMGR:");
    if (!l) return false;
    if (!at_get_string(l, 1, from, fromlen)) return false;
    const char *nl = strchr(l, '\n');
    snprintf(body, bodylen, "%s", nl ? nl + 1 : "");
    return true;
}

/* ------------------------------------------------------------------ the state machine */

static const char *const SETUP[] = { "AT+CMGF=1", "AT+CSCS=\"GSM\"", "AT+CNMI=2,1,0,0,0", "AT+CPMS=\"SM\",\"SM\",\"SM\"" };
#define N_SETUP ((unsigned)(sizeof SETUP / sizeof *SETUP))

static void setup_failed(sms_t *s)
{
    s->step = 0;
    s->tries = 0;
    s->cmd_done = false;
    s->next_at = s->now + 30000u;   /* the modem or SIM is not ready for SMS: try again later */
}

static void poll_setup(sms_t *s)
{
    if (s->step < N_SETUP) {
        if (!run(s, SETUP[s->step], 1500, NULL, false, NULL, 0)) return;
        bool ok = s->res == AT_OK;
        finish_cmd(s);
        if (ok) { s->step++; s->tries = 0; }
        else if (++s->tries >= 3) setup_failed(s);
        else s->next_at = s->now + 1000u;
    } else if (s->step == N_SETUP) {   /* wait for the SMS part of the module to finish its start */
        if (!run(s, "AT+QINISTAT", 1500, "+QINISTAT:", false, NULL, 0)) return;
        int v = 0;
        const char *l = at_find_line(s->rsp, "+QINISTAT:");
        bool ok = s->res == AT_OK && l && at_parse_ints(l, &v, 1) == 1 && (v & 2);
        finish_cmd(s);
        if (ok) { s->step++; s->tries = 0; }
        else if (++s->tries >= 30) setup_failed(s);   /* 60 s */
        else s->next_at = s->now + 2000u;
    } else {   /* messages that arrived while we were down */
        if (!run(s, "AT+CMGL=\"ALL\"", 8000, "+CMGL:", true, NULL, 0)) return;
        if (s->res == AT_OK) {
            const char *p = s->rsp;
            while ((p = at_find_line(p, "+CMGL:")) != NULL) {
                int v;
                if (at_parse_ints(p, &v, 1) == 1 && v >= 0) push_pending(s, (uint16_t)v);
                p = strchr(p, '\n');
                if (!p) break;
                p++;
            }
            finish_cmd(s);
            s->state = ST_READY;
            s->ready_since = s->now;
            s->phase = PH_IDLE;
        } else {
            finish_cmd(s);
            if (++s->tries >= 3) setup_failed(s); else s->next_at = s->now + 2000u;
        }
    }
}

static void poll_ready(sms_t *s)
{
    char cmd[AT_CMD_MAX];
    switch (s->phase) {
    case PH_IDLE:
        if (!due(s->now, s->next_at)) return;
        if (s->o_count) { s->phase = PH_SEND; s->tries = 0; }
        else if (s->p_count) {
            s->cur_index = s->pending[s->p_head];
            s->p_head = (uint8_t)((s->p_head + 1u) % SMS_PENDING);
            s->p_count--;
            s->phase = PH_READ;
        }
        break;
    case PH_READ:
        snprintf(cmd, sizeof cmd, "AT+CMGR=%u", (unsigned)s->cur_index);
        if (!run(s, cmd, 3000, "+CMGR:", true, NULL, 0)) return;
        if (s->res == AT_OK) {
            char from[24] = "";
            char body[AT_RSP_MAX];
            if (parse_cmgr(s->rsp, from, sizeof from, body, sizeof body)) handle(s, from, body, s->now);
            else s->st.read_errors++;
            s->next_at = s->now + 300u;   /* a message line "OK" would have ended the read early: let the real OK arrive and be dropped as stray */
            finish_cmd(s);
            s->phase = PH_DELETE;
        } else {
            s->st.read_errors++;
            finish_cmd(s);
            s->phase = PH_IDLE;   /* no such message (CMS 321): nothing to delete */
        }
        break;
    case PH_DELETE:
        snprintf(cmd, sizeof cmd, "AT+CMGD=%u", (unsigned)s->cur_index);
        if (!run(s, cmd, 1500, NULL, false, NULL, 0)) return;
        if (s->res == AT_OK) s->st.deleted++;
        finish_cmd(s);
        s->phase = PH_IDLE;
        break;
    case PH_SEND: {
        sms_out_t *o = &s->out[s->o_head];
        char data[SMS_TEXT_MAX + 2];
        size_t n = strlen(o->text);
        memcpy(data, o->text, n);
        data[n++] = 0x1A;   /* Ctrl-Z ends the text */
        snprintf(cmd, sizeof cmd, "AT+CMGS=\"%s\"", o->to);
        if (!run(s, cmd, 120000, "+CMGS:", false, data, (uint16_t)n)) return;
        bool ok = s->res == AT_OK;
        finish_cmd(s);
        if (ok) {
            s->st.sent++;
        } else if (++o->tries < 2) {
            s->next_at = s->now + 5000u;   /* once more */
            s->phase = PH_IDLE;
            break;
        } else {
            s->st.send_failed++;
        }
        s->o_head = (uint8_t)((s->o_head + 1u) % SMS_OUTBOX);
        s->o_count--;
        s->phase = PH_IDLE;
        break;
    }
    default:
        s->phase = PH_IDLE;
        break;
    }
}

void sms_poll(sms_t *s, uint32_t now_ms)
{
    s->now = now_ms;
    bool on = s->online(s->ctx);
    if (!on) {
        s->state = ST_INIT;
        s->step = s->tries = 0;
        s->phase = PH_IDLE;
        s->cmd_out = s->cmd_done = false;
        s->was_online = false;
        return;
    }
    if (!s->was_online) {   /* the modem just came (back) online: set up again */
        s->was_online = true;
        s->state = ST_INIT;
        s->step = s->tries = 0;
        s->phase = PH_IDLE;
        s->cmd_out = s->cmd_done = false;
        s->next_at = now_ms;
    }
    if (s->state == ST_INIT) poll_setup(s);
    else poll_ready(s);
}

/* the URC handler is registered by the HAL: +CMTI: "SM",3 */
void sms_on_cmti(sms_t *s, const char *line)
{
    int v[2];
    char mem[8] = "";
    at_get_string(line, 0, mem, sizeof mem);
    if (at_parse_ints(line, v, 2) >= 1 && v[0] >= 0) push_pending(s, (uint16_t)v[0]);
}
