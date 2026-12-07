#include "at.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_TIMEOUT_MS 300u

static bool starts_with(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

void at_init(at_t *a, at_write_fn write, void *wctx)
{
    memset(a, 0, sizeof *a);
    a->write = write;
    a->wctx = wctx;
}

int at_add_urc(at_t *a, const char *prefix, at_urc_fn fn, void *ctx)
{
    if (a->n_urcs >= AT_URC_MAX || !prefix || !fn) return -1;
    a->urcs[a->n_urcs++] = (at_urc_t){ prefix, fn, ctx };
    return 0;
}

static void copy_str(char *dst, size_t n, const char *src)
{
    if (!src) { dst[0] = '\0'; return; }
    strncpy(dst, src, n - 1u);
    dst[n - 1u] = '\0';
}

int at_submit(at_t *a, const at_cmd_t *c)
{
    if (!c || !c->cmd || a->q_count >= AT_QUEUE || strlen(c->cmd) >= AT_CMD_MAX - 1u) return -1;
    if (c->data_len > AT_DATA_MAX) return -1;
    at_slot_t *s = &a->q[(a->q_head + a->q_count) % AT_QUEUE];
    memset(s, 0, sizeof *s);
    copy_str(s->cmd, sizeof s->cmd, c->cmd);
    if (c->data && c->data_len) {
        memcpy(s->data, c->data, c->data_len);
        s->data_len = c->data_len;
    }
    s->prompt_gt = c->prompt_gt;
    s->timeout_ms = c->timeout_ms ? c->timeout_ms : DEFAULT_TIMEOUT_MS;
    copy_str(s->rsp_prefix, sizeof s->rsp_prefix, c->rsp_prefix);
    copy_str(s->final_ok, sizeof s->final_ok, c->final_ok);
    copy_str(s->final_err, sizeof s->final_err, c->final_err);
    s->no_urc = c->no_urc;
    s->done = c->done;
    s->ctx = c->ctx;
    a->q_count++;
    return 0;
}

bool at_busy(const at_t *a) { return a->inflight || a->q_count > 0; }

static void finish(at_t *a, at_result_t r, int code)
{
    at_slot_t s = a->q[a->q_head];   /* the callback may submit, so take a copy first */
    a->q_head = (uint8_t)((a->q_head + 1u) % AT_QUEUE);
    a->q_count--;
    a->inflight = false;
    a->data_sent = false;
    a->rsp[a->rsp_len] = '\0';
    switch (r) {
    case AT_OK: a->stats.ok++; break;
    case AT_TIMEOUT: a->stats.timeouts++; break;
    case AT_ABORTED: a->stats.aborted++; break;
    default: a->stats.errors++; break;
    }
    if (s.done) {
        at_done_t d = { r, code, a->rsp, a->rsp_len, a->now_ms - a->sent_ms };
        s.done(&d, s.ctx);
    }
    a->rsp_len = 0;
}

void at_abort_all(at_t *a)
{
    while (a->q_count) {
        if (!a->inflight) {   /* never sent: report as aborted with no response */
            a->rsp_len = 0;
            a->sent_ms = a->now_ms;
            a->inflight = true;
        }
        finish(a, AT_ABORTED, 0);
    }
    a->line_len = 0;
    a->line_over = false;
}

static void send_line(at_t *a, const char *cmd)
{
    size_t n = strlen(cmd);
    a->write(cmd, n, a->wctx);
    a->write("\r", 1, a->wctx);
}

void at_poll(at_t *a, uint32_t now_ms)
{
    a->now_ms = now_ms;
    if (!a->inflight && a->q_count) {
        at_slot_t *s = &a->q[a->q_head];
        a->rsp_len = 0;
        a->sent_ms = now_ms;
        a->inflight = true;
        a->data_sent = false;
        a->stats.cmds++;
        send_line(a, s->cmd);
    } else if (a->inflight) {
        at_slot_t *s = &a->q[a->q_head];
        if ((uint32_t)(now_ms - a->sent_ms) >= s->timeout_ms) {
            finish(a, AT_TIMEOUT, 0);
        }
    }
}

static void dispatch_urc(at_t *a, const char *line)
{
    for (unsigned i = 0; i < a->n_urcs; i++) {
        if (starts_with(line, a->urcs[i].prefix)) {
            a->stats.urcs++;
            a->urcs[i].fn(line, a->urcs[i].ctx);
            return;
        }
    }
    a->stats.unknown_lines++;
}

static void on_line(at_t *a, const char *line)
{
    if (line[0] == '\0') return;
    {   /* a line of blanks only (the space of a "> " prompt after the data was already sent) */
        const char *q = line;
        while (*q == ' ') q++;
        if (*q == '\0') return;
    }
    if (!a->inflight) {
        dispatch_urc(a, line);
        return;
    }
    at_slot_t *s = &a->q[a->q_head];
    if (strcmp(line, s->cmd) == 0) return;                       /* echo */
    if (strcmp(line, "OK") == 0) { finish(a, AT_OK, 0); return; }
    if (strcmp(line, "ERROR") == 0) { finish(a, AT_ERROR, 0); return; }
    if (starts_with(line, "+CME ERROR:")) { finish(a, AT_CME_ERROR, atoi(line + 11)); return; }
    if (starts_with(line, "+CMS ERROR:")) { finish(a, AT_CMS_ERROR, atoi(line + 11)); return; }
    if (s->final_ok[0] && strcmp(line, s->final_ok) == 0) { finish(a, AT_OK, 0); return; }
    if (s->final_err[0] && strcmp(line, s->final_err) == 0) { finish(a, AT_ERROR, 0); return; }
    bool mine = s->rsp_prefix[0] && starts_with(line, s->rsp_prefix);
    if (mine) s->hdr_seen = true;
    if (!mine && !(s->no_urc && s->hdr_seen)) {   /* no_urc: the lines after the header are user text */
        for (unsigned i = 0; i < a->n_urcs; i++) {
            if (starts_with(line, a->urcs[i].prefix)) { dispatch_urc(a, line); return; }
        }
    }
    size_t n = strlen(line);
    if (a->rsp_len + n + 2u > AT_RSP_MAX) { a->stats.overflows++; return; }
    if (a->rsp_len) a->rsp[a->rsp_len++] = '\n';
    memcpy(a->rsp + a->rsp_len, line, n);
    a->rsp_len = (uint16_t)(a->rsp_len + n);
    a->rsp[a->rsp_len] = '\0';
}

void at_rx(at_t *a, uint8_t b, uint32_t now_ms)
{
    a->now_ms = now_ms;
    if (b == '\n' || b == '\r') {
        if (a->line_len && !a->line_over) {
            a->line[a->line_len] = '\0';
            on_line(a, a->line);
        } else if (a->line_over) {
            a->stats.overflows++;
        }
        a->line_len = 0;
        a->line_over = false;
        return;
    }
    if (a->line_len < AT_LINE_MAX - 1u) {
        a->line[a->line_len++] = (char)b;
    } else {
        a->line_over = true;
    }

    if (a->inflight && !a->data_sent && a->q[a->q_head].data_len && !a->line_over && a->line[0] == '>' &&
        ((a->q[a->q_head].prompt_gt && a->line_len == 1u) || (b == ' ' && a->line_len == 2u))) {
        a->write(a->q[a->q_head].data, a->q[a->q_head].data_len, a->wctx);
        a->data_sent = true;
        a->line_len = 0;
    }
}

const char *at_result_str(at_result_t r)
{
    static const char *const s[] = { "OK", "ERROR", "CME ERROR", "CMS ERROR", "timeout", "aborted" };
    return (unsigned)r < sizeof s / sizeof *s ? s[r] : "?";
}

const char *at_find_line(const char *rsp, const char *prefix)
{
    size_t n = strlen(prefix);
    const char *p = rsp;
    while (p && *p) {
        if (strncmp(p, prefix, n) == 0) return p;
        p = strchr(p, '\n');
        if (p) p++;
    }
    return NULL;
}

int at_parse_ints(const char *s, int *out, int max)
{
    int n = 0;
    bool in_quote = false;
    for (; *s && *s != '\n' && n < max; s++) {
        if (*s == '"') { in_quote = !in_quote; continue; }
        if (in_quote) continue;
        if (isdigit((unsigned char)*s) || (*s == '-' && isdigit((unsigned char)s[1]))) {
            char *end;
            out[n++] = (int)strtol(s, &end, 10);
            s = end - 1;
        }
    }
    return n;
}

bool at_get_string(const char *s, int index, char *out, size_t outlen)
{
    int k = 0;
    while (*s && *s != '\n') {
        if (*s == '"') {
            const char *e = strchr(s + 1, '"');
            if (!e) return false;
            if (k == index) {
                size_t n = (size_t)(e - s - 1);
                if (n >= outlen) n = outlen - 1u;
                memcpy(out, s + 1, n);
                out[n] = '\0';
                return true;
            }
            k++;
            s = e + 1;
        } else {
            s++;
        }
    }
    return false;
}
