#include "ivrs.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rcmd.h"
#include "sms.h"

enum { ST_OFF = 0, ST_SETUP, ST_IDLE, ST_REJECT, ST_ANSWER, ST_DTMFON, ST_CALL, ST_HANGUP };
enum { P_SAY = 0, P_SAYWAIT, P_PIN, P_MENU_PROMPT, P_MENU, P_BYE };

#define MENU_TEXT "Press 1 to start, 2 to stop, 3 for status, star to hang up."

static bool due(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

static void event(ivrs_t *s, const char *t)
{
    snprintf(s->last_event, sizeof s->last_event, "%s", t);
    s->event_seq++;
}

bool ivrs_pin_valid(const char *pin)
{
    size_t n = strlen(pin);
    if (n < 1 || n > IVRS_PIN_MAX) return false;
    for (size_t i = 0; i < n; i++) if (!isdigit((unsigned char)pin[i])) return false;
    return true;
}

static bool pin_equal(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    unsigned char diff = (unsigned char)(la != lb);
    for (size_t i = 0; i < lb; i++) diff |= (unsigned char)(a[i < la ? i : 0] ^ b[i]);
    return diff == 0;
}

void ivrs_init(ivrs_t *s, at_t *at, const char (*admin)[16], const char *pin, bool (*enabled)(void *),
               int (*exec)(const char *, char *, size_t, void *), size_t (*status)(char *, size_t, void *), void *ctx)
{
    memset(s, 0, sizeof *s);
    s->at = at; s->admin = admin; s->pin = pin; s->enabled = enabled; s->exec = exec; s->status = status; s->ctx = ctx;
    s->slot = -1;
}

const char *ivrs_state_str(const ivrs_t *s)
{
    static const char *const n[] = { "off", "setup", "idle", "rejecting", "answering", "starting keypad", "in call", "hanging up" };
    return s->state < sizeof n / sizeof *n ? n[s->state] : "?";
}

/* ------------------------------------------------------------------ URCs */

void ivrs_on_ring(ivrs_t *s)
{
    if (s->state != ST_IDLE || s->ringing || !due(s->now, s->block_until)) return;
    s->ringing = true;
    s->clip_seen = false;
    s->ring_ms = s->now;
    s->number[0] = '\0';
}

void ivrs_on_clip(ivrs_t *s, const char *line)
{
    if (s->state != ST_IDLE || !s->ringing || s->clip_seen) return;
    s->clip_seen = true;
    char num[sizeof s->number];
    num[0] = '\0';
    (void)at_get_string(line, 0, num, sizeof num);
    snprintf(s->number, sizeof s->number, "%s", num);
}

void ivrs_on_no_carrier(ivrs_t *s)
{
    if (s->state >= ST_REJECT) s->ended = true;       /* the far end hung up (or the call failed) */
    if (s->state == ST_IDLE) s->ringing = false;      /* the caller gave up while it rang */
}

bool ivrs_parse_dtmf(const char *line, char *digit)
{
    const char *p = strchr(line, ':');
    if (!p) return false;
    p++;
    while (*p == ' ') p++;
    char c = 0;
    size_t n = 0;
    while (p[n] && p[n] != ' ' && p[n] != '\r' && p[n] != '\n') n++;
    if (n == 1) {                                     /* the character */
        c = (char)toupper((unsigned char)p[0]);
        if (!(isdigit((unsigned char)c) || (c >= 'A' && c <= 'D') || c == '*' || c == '#')) return false;
    } else if (n == 2 && isdigit((unsigned char)p[0]) && isdigit((unsigned char)p[1])) {   /* the ASCII code */
        int v = (p[0] - '0') * 10 + (p[1] - '0');
        if ((v >= 48 && v <= 57) || (v >= 65 && v <= 68) || v == 42 || v == 35) c = (char)v;
        else return false;
    } else {
        return false;
    }
    *digit = c;
    return true;
}

void ivrs_on_dtmf(ivrs_t *s, const char *line)
{
    char c;
    if (s->state != ST_CALL || !ivrs_parse_dtmf(line, &c)) return;
    s->st.keys++;
    if (s->n_keys < sizeof s->keys) s->keys[s->n_keys++] = c;
}

void ivrs_on_qwtts(ivrs_t *s, const char *line)
{
    int v;
    if (at_parse_ints(line, &v, 1) == 1 && (v == 0 || v == 4111)) s->spoken = true;   /* finished, or interrupted by another call */
}

/* ------------------------------------------------------------------ AT plumbing */

static void done_cb(const at_done_t *d, void *ctx)
{
    ivrs_t *s = ctx;
    s->res = d->result;
    s->cmd_out = false;
    s->cmd_done = true;
}

static bool run(ivrs_t *s, const char *cmd, uint32_t timeout, const char *final_err)
{
    if (s->cmd_done) return true;
    if (!s->cmd_out && due(s->now, s->next_at)) {
        at_cmd_t c = { .cmd = cmd, .timeout_ms = timeout, .final_err = final_err, .done = done_cb, .ctx = s };
        if (at_submit(s->at, &c) == 0) s->cmd_out = true;
    }
    return false;
}

static void finish_cmd(ivrs_t *s) { s->cmd_done = false; }

/* ------------------------------------------------------------------ the call */

static void say(ivrs_t *s, const char *text, uint8_t after)
{
    size_t k = 0;
    bool sp = true;
    for (; *text && k < IVRS_SAY_MAX; text++) {
        char c = isalnum((unsigned char)*text) || *text == '.' || *text == ',' ? *text : ' ';   /* no quotes or control text in the AT line */
        if (c == ' ' && sp) continue;
        s->say_text[k++] = c;
        sp = c == ' ';
    }
    s->say_text[k] = '\0';
    s->after = after;
    s->phase = P_SAY;
}

static void end_call(ivrs_t *s)
{
    s->state = ST_IDLE;
    s->ringing = s->clip_seen = s->ended = s->authed = false;
    s->slot = -1;
    s->n_keys = 0;
    s->pin_len = 0;
    s->block_until = s->now + 2000u;
}

static bool next_key(ivrs_t *s, char *c)
{
    if (!s->n_keys) return false;
    *c = s->keys[0];
    memmove(s->keys, s->keys + 1, --s->n_keys);
    s->key_ms = s->now;
    return true;
}

static void command(ivrs_t *s, const char *text)
{
    char reply[160];
    rcmd_env_t env = { .exec = s->exec, .status = s->status, .ctx = s->ctx };
    switch (rcmd_run(&env, text, reply, sizeof reply)) {
    case RC_DONE: s->st.commands++; break;
    default: s->st.refused++; break;
    }
    event(s, text);
    say(s, reply, P_MENU_PROMPT);
}

static void listen(ivrs_t *s)
{
    char c;
    if (!s->authed) {
        while (next_key(s, &c)) {
            if (c == '#') {
                bool ok = s->pin_len && pin_equal(s->pinbuf, s->pin);
                s->pin_len = 0;
                s->pinbuf[0] = '\0';
                if (ok) {
                    s->fails[s->slot] = 0;
                    s->authed = true;
                    event(s, "caller authenticated");
                    say(s, "Welcome. " MENU_TEXT, P_MENU);
                } else {
                    s->st.wrong_pin++;
                    if (++s->fails[s->slot] >= IVRS_PIN_TRIES) {
                        s->locked[s->slot] = true;
                        s->locked_until[s->slot] = s->now + IVRS_LOCK_MS;
                        s->st.locked_out++;
                        event(s, "caller locked: 3 wrong PINs");
                        say(s, "Wrong PIN. Goodbye.", P_BYE);
                    } else {
                        event(s, "wrong PIN");
                        say(s, "Wrong PIN. Enter your PIN, then hash.", P_PIN);
                    }
                }
                return;
            } else if (c == '*') {
                s->pin_len = 0;
            } else if (isdigit((unsigned char)c)) {
                if (s->pin_len < IVRS_PIN_MAX) { s->pinbuf[s->pin_len++] = c; s->pinbuf[s->pin_len] = '\0'; }
                else s->pin_len = IVRS_PIN_MAX + 1u;   /* too long: can never match */
            }
        }
        if (s->pin_len > IVRS_PIN_MAX) { s->pin_len = 0; s->pinbuf[0] = '\0'; }
    } else {
        if (next_key(s, &c)) {
            s->n_keys = 0;   /* keys pressed while the answer was being acted on are dropped */
            if (c == '1') command(s, "START");
            else if (c == '2') command(s, "STOP");
            else if (c == '3') command(s, "STATUS");
            else if (c == '*') say(s, "Goodbye.", P_BYE);
            else say(s, "Invalid choice. " MENU_TEXT, P_MENU);
            return;
        }
    }
    if (due(s->now, s->key_ms + IVRS_IDLE_MS)) {
        s->st.timeouts++;
        event(s, "no key pressed: hanging up");
        say(s, "Goodbye.", P_BYE);
    }
}

static void poll_call(ivrs_t *s)
{
    if (s->ended) { event(s, "call ended by the far end"); s->st.remote_hangups++; end_call(s); return; }
    if (due(s->now, s->call_ms + IVRS_CALL_MAX_MS) && s->state == ST_CALL) { event(s, "call time limit"); s->state = ST_HANGUP; return; }
    switch (s->phase) {
    case P_SAY: {
        char cmd[AT_CMD_MAX];
        snprintf(cmd, sizeof cmd, "AT+QWTTS=1,0,2,\"%s\"", s->say_text);
        if (!run(s, cmd, 2000, NULL)) return;
        bool ok = s->res == AT_OK;
        finish_cmd(s);
        if (!ok) { s->st.speak_failed++; event(s, "could not speak"); s->state = ST_HANGUP; return; }
        s->spoken = false;
        s->say_deadline = s->now + 3000u + 130u * (uint32_t)strlen(s->say_text);
        s->phase = P_SAYWAIT;
        break;
    }
    case P_SAYWAIT:
        if (s->spoken || due(s->now, s->say_deadline)) { s->phase = s->after; s->key_ms = s->now; }
        break;
    case P_PIN:
    case P_MENU:
        listen(s);
        break;
    case P_MENU_PROMPT:
        say(s, MENU_TEXT, P_MENU);
        break;
    case P_BYE:
        s->state = ST_HANGUP;
        break;
    }
}

static int match_admin(const ivrs_t *s)
{
    if (!s->number[0]) return -1;
    for (int i = 0; i < IVRS_ADMINS; i++)
        if (s->admin[i][0] && sms_number_match(s->number, s->admin[i])) return i;
    return -1;
}

void ivrs_poll(ivrs_t *s, uint32_t now)
{
    s->now = now;
    if (s->cmd_done && s->state == ST_OFF) s->cmd_done = false;
    if (!s->enabled(s->ctx) || !ivrs_pin_valid(s->pin)) {
        if (s->state != ST_OFF && s->state < ST_REJECT) { s->state = ST_OFF; s->step = 0; s->ringing = false; }
        /* a call in progress may finish: the module keeps it up even if the modem layer changes */
        if (s->state < ST_REJECT) return;
    } else if (s->state == ST_OFF) {
        s->state = ST_SETUP;
        s->step = 0;
        s->next_at = now;
    }
    switch (s->state) {
    case ST_SETUP:
        if (!run(s, "AT+CLIP=1", 15000, NULL)) return;
        if (s->res == AT_OK) { s->state = ST_IDLE; event(s, "voice menu ready"); }
        else s->next_at = now + 10000u;
        finish_cmd(s);
        break;
    case ST_IDLE:
        if (!s->ringing) return;
        if (!s->clip_seen) {
            if (due(now, s->ring_ms + 4000u)) {
                s->st.calls++; s->st.rejected_caller++;
                event(s, "rejected: no caller id");
                s->state = ST_REJECT;
            }
            return;
        }
        s->st.calls++;
        s->slot = (int8_t)match_admin(s);
        if (s->slot < 0) { s->st.rejected_caller++; event(s, "rejected: caller not an admin"); s->state = ST_REJECT; return; }
        if (s->locked[s->slot]) {
            if (due(now, s->locked_until[s->slot])) { s->locked[s->slot] = false; s->fails[s->slot] = 0; }
            else { s->st.rejected_locked++; event(s, "rejected: caller locked after wrong PINs"); s->state = ST_REJECT; return; }
        }
        event(s, "answering an admin call");
        s->state = ST_ANSWER;
        break;
    case ST_REJECT:
        if (!run(s, "AT+CHUP", 15000, NULL)) return;
        finish_cmd(s);
        end_call(s);
        break;
    case ST_ANSWER:
        if (!run(s, "ATA", 90000, "NO CARRIER")) return;
        if (s->res == AT_OK && !s->ended) {
            finish_cmd(s);
            s->st.answered++;
            s->call_ms = now;
            s->state = ST_DTMFON;
        } else {
            finish_cmd(s);
            s->st.answer_failed++;
            event(s, "call not connected");
            end_call(s);
        }
        break;
    case ST_DTMFON:
        if (s->ended) { s->st.remote_hangups++; end_call(s); return; }
        if (!run(s, "AT+QTONEDET=1", 2000, NULL)) return;
        {
            bool ok = s->res == AT_OK;
            finish_cmd(s);
            s->state = ST_CALL;
            s->n_keys = 0; s->pin_len = 0; s->authed = false;
            s->key_ms = now;
            if (ok) say(s, "Enter your PIN, then hash.", P_PIN);
            else { s->st.dtmf_unsupported++; event(s, "this module does not detect DTMF"); say(s, "Keypad input is not available. Goodbye.", P_BYE); }
        }
        break;
    case ST_CALL:
        poll_call(s);
        break;
    case ST_HANGUP:
        if (s->ended) { end_call(s); return; }
        if (!run(s, "AT+CHUP", 15000, NULL)) return;
        finish_cmd(s);
        end_call(s);
        break;
    }
}
