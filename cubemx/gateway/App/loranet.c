#include "loranet.h"

#include <string.h>

#include "crc.h"

enum { S_IDLE, S_GAP, S_TX, S_RX };
enum { P_POLL, P_ACK, P_CMD };

size_t ln_encode(const ln_frame_t *f, uint8_t *out, size_t max)
{
    if (f->len > LN_MAX_PAYLOAD || f->type < LN_POLL || f->type > LN_CMD) return 0;
    size_t n = (size_t)LN_HDR + f->len + 2;
    if (max < n) return 0;
    out[0] = LN_MAGIC;
    out[1] = (uint8_t)((LN_VERSION << 4) | f->type);
    out[2] = f->src; out[3] = f->dst; out[4] = f->seq; out[5] = f->len;
    memcpy(out + LN_HDR, f->payload, f->len);
    uint16_t c = crc16_modbus(out, LN_HDR + f->len);
    out[LN_HDR + f->len] = (uint8_t)c;
    out[LN_HDR + f->len + 1] = (uint8_t)(c >> 8);
    return n;
}

int ln_decode(const uint8_t *in, size_t n, ln_frame_t *f)
{
    if (n < (size_t)LN_HDR + 2) return LN_E_SHORT;
    if (in[0] != LN_MAGIC) return LN_E_MAGIC;
    if ((in[1] >> 4) != LN_VERSION) return LN_E_VERSION;
    if (in[5] > LN_MAX_PAYLOAD || n != (size_t)LN_HDR + in[5] + 2) return LN_E_LEN;
    uint16_t c = crc16_modbus(in, LN_HDR + in[5]);
    if (in[LN_HDR + in[5]] != (uint8_t)c || in[LN_HDR + in[5] + 1] != (uint8_t)(c >> 8)) return LN_E_CRC;
    f->type = in[1] & 0x0F;
    if (f->type < LN_POLL || f->type > LN_CMD) return LN_E_TYPE;
    f->src = in[2]; f->dst = in[3]; f->seq = in[4]; f->len = in[5];
    if (f->src > LN_NODES || (f->dst > LN_NODES)) return LN_E_ADDR;
    memcpy(f->payload, in + LN_HDR, f->len);
    return 0;
}

void ln_init(ln_t *l, const ln_radio_t *r, const ln_cb_t *cb)
{
    memset(l, 0, sizeof *l);
    l->radio = *r;
    if (cb) l->cb = *cb;
    l->poll_ms = 60000;
    l->state = S_IDLE;
    l->cur = 0;
    for (int i = 1; i <= LN_NODES; i++) l->node[i].known = true;
}

void ln_configure(ln_t *l, uint32_t mask, uint32_t poll_s)
{
    l->mask = mask & ((1u << LN_NODES) - 1u);
    l->poll_ms = poll_s * 1000u;
}

const char *ln_state_str(const ln_t *l)
{
    switch (l->state) { case S_IDLE: return "idle"; case S_GAP: return "waiting for air-time budget"; case S_TX: return "transmitting"; default: return "listening"; }
}

unsigned ln_online_count(const ln_t *l)
{
    unsigned n = 0;
    for (int i = 1; i <= LN_NODES; i++) n += l->node[i].online;
    return n;
}

/* rolling-minute air-time budget, 1 s buckets */
static void bucket_advance(ln_t *l, uint32_t now)
{
    uint32_t sec = now / 1000u;
    while (l->bucket_sec < sec) {
        l->bucket_sec++;
        l->bucket[l->bucket_sec % 60u] = 0;
        if (sec - l->bucket_sec > 60u) l->bucket_sec = sec - 60u;
    }
}

static uint32_t budget_used(const ln_t *l)
{
    uint32_t s = 0;
    for (int i = 0; i < 60; i++) s += l->bucket[i];
    return s;
}

static void set_state(ln_t *l, int st, uint32_t now) { l->state = st; l->state_since = now; }

static void finish_node(ln_t *l, uint32_t now)
{
    l->cur++;
    l->phase = P_POLL;
    l->attempt = 0;
    set_state(l, S_IDLE, now);
}

static void send_frame(ln_t *l, uint32_t now, const ln_frame_t *f)
{
    l->out_len = ln_encode(f, l->out, sizeof l->out);
    set_state(l, S_GAP, now);        /* the budget check happens in ln_poll */
}

static void build(ln_t *l, uint32_t now)
{
    ln_frame_t f;
    memset(&f, 0, sizeof f);
    f.src = 0; f.dst = (uint8_t)l->cur;
    ln_node_t *n = &l->node[l->cur];
    if (l->phase == P_POLL) { f.type = LN_POLL; f.seq = ++l->mseq; n->polls++; if (l->attempt) n->retries++; }
    else if (l->phase == P_ACK) { f.type = LN_ACK; f.seq = n->last_seq; }
    else { f.type = LN_CMD; if (l->attempt == 0) ++l->mseq; f.seq = l->mseq; f.len = n->cmd_len; memcpy(f.payload, n->cmd, n->cmd_len); }
    if (l->phase != P_ACK) l->expect_seq = f.seq;
    send_frame(l, now, &f);
}

static void node_failed(ln_t *l, uint32_t now)
{
    ln_node_t *n = &l->node[l->cur];
    if (l->phase == P_POLL) {
        n->misses++;
        n->consec_miss++;
        if (n->online && n->consec_miss >= LN_OFFLINE_AFTER) {
            n->online = false;
            if (l->cb.state) l->cb.state(l->cb.ctx, (uint8_t)l->cur, false);
        }
    } else if (l->phase == P_CMD) {
        n->cmds_failed++;
        n->cmd_pending = false;
        if (l->cb.cmd_done) l->cb.cmd_done(l->cb.ctx, (uint8_t)l->cur, false);
    }
    finish_node(l, now);
}

/* a transmission or a listening attempt of this phase did not work */
static void attempt_failed(ln_t *l, uint32_t now)
{
    if (l->phase == P_ACK) { finish_node(l, now); return; }       /* a lost ACK is repaired by the node's retransmission */
    if (++l->attempt >= LN_TRIES) { node_failed(l, now); return; }
    build(l, now);
}

static void got_frame(ln_t *l, uint32_t now, const ln_frame_t *f, int rssi, int snr)
{
    ln_node_t *n = &l->node[l->cur];
    if (f->src != l->cur || f->dst != 0) { l->st.foreign++; return; }
    if (l->phase == P_POLL && f->type == LN_DATA) {
        bool dup = n->have_seq && n->last_seq == f->seq;
        n->rx++;
        if (dup) n->dup++;
        n->have_seq = true; n->last_seq = f->seq;
        n->len = f->len; memcpy(n->data, f->payload, f->len);
        n->rssi = rssi; n->snr = snr; n->last_ms = now;
        n->consec_miss = 0;
        if (!n->online) { n->online = true; if (l->cb.state) l->cb.state(l->cb.ctx, (uint8_t)l->cur, true); }
        if (l->cb.sample) l->cb.sample(l->cb.ctx, (uint8_t)l->cur, n, dup);
        l->phase = P_ACK; l->attempt = 0;
        build(l, now);
    } else if (l->phase == P_CMD && f->type == LN_ACK && f->seq == l->expect_seq) {
        n->cmd_pending = false;
        n->cmds_ok++;
        n->rssi = rssi; n->snr = snr; n->last_ms = now;
        if (l->cb.cmd_done) l->cb.cmd_done(l->cb.ctx, (uint8_t)l->cur, true);
        finish_node(l, now);
    } else {
        l->st.foreign++;
    }
}

int ln_send_cmd(ln_t *l, uint8_t node, const char *text)
{
    size_t n = strlen(text);
    if (node < 1 || node > LN_NODES || n == 0 || n > LN_CMD_MAX || l->node[node].cmd_pending) return -1;
    memcpy(l->node[node].cmd, text, n);
    l->node[node].cmd[n] = '\0';
    l->node[node].cmd_len = (uint8_t)n;
    l->node[node].cmd_pending = true;
    return 0;
}

void ln_poll(ln_t *l, uint32_t now)
{
    uint32_t ev = l->radio.events ? l->radio.events(l->radio.ctx) : 0;
    bucket_advance(l, now);

    if (l->state != S_IDLE && now - l->state_since > 5000u) {      /* nothing should take this long: start over */
        l->st.stuck++;
        finish_node(l, now);
        return;
    }

    switch (l->state) {
    case S_IDLE:
        if (l->cur == 0 && now >= l->next_cycle) {                 /* a cycle starts */
            l->cycle_start = now;
            l->cur = 1;
            l->phase = P_POLL;
            l->attempt = 0;
        }
        if (l->cur == 0) return;
        while (l->cur <= LN_NODES && !(l->mask & (1u << (l->cur - 1)))) l->cur++;
        if (l->cur > LN_NODES) {                                   /* cycle over */
            l->st.cycles++;
            l->st.last_cycle_ms = now - l->cycle_start;
            l->cur = 0;
            l->next_cycle = l->cycle_start + l->poll_ms;
            if (l->next_cycle < now) l->next_cycle = now;
            return;
        }
        build(l, now);
        /* fall through to the budget check */
        /* FALLTHROUGH */
    case S_GAP: {
        if (l->state != S_GAP) return;
        uint32_t air = l->radio.airtime_ms(l->radio.ctx, l->out_len);
        if (budget_used(l) + air > LN_BUDGET_MS) { l->st.budget_waits++; l->state_since = now; return; }   /* waiting for budget is not 'stuck' */
        if (l->radio.tx(l->radio.ctx, l->out, l->out_len) != 0) { l->st.radio_errors++; attempt_failed(l, now); return; }
        l->bucket[(now / 1000u) % 60u] += (uint16_t)air;
        l->st.tx_frames++;
        l->wait_ms = LN_TURNAROUND_MS + l->radio.airtime_ms(l->radio.ctx, LN_MAX_FRAME) + LN_GUARD_MS;
        set_state(l, S_TX, now);
        return;
    }
    case S_TX:
        if (ev & LN_EV_TXDONE) {
            if (l->phase == P_ACK) {
                if (l->node[l->cur].cmd_pending) { l->phase = P_CMD; l->attempt = 0; build(l, now); }
                else finish_node(l, now);
                return;
            }
            if (l->radio.rx(l->radio.ctx, l->wait_ms) != 0) { l->st.radio_errors++; attempt_failed(l, now); return; }
            l->rx_deadline = now + l->wait_ms + 2000u;
            set_state(l, S_RX, now);
        }
        return;
    case S_RX:
        if (ev & LN_EV_RXDONE) {
            uint8_t buf[LN_MAX_FRAME];
            int rssi = 0, snr = 0;
            int n = l->radio.read(l->radio.ctx, buf, sizeof buf, &rssi, &snr);
            ln_frame_t f;
            if (n < 0 || ln_decode(buf, (size_t)n, &f) != 0) {
                l->st.bad_frames++;
                attempt_failed(l, now);
                return;
            }
            l->st.rx_frames++;
            got_frame(l, now, &f, rssi, snr);
            if (l->state == S_RX) {                                    /* a frame that was not for this exchange: keep listening */
                if (l->radio.rx(l->radio.ctx, l->wait_ms) != 0) attempt_failed(l, now);
            }
        } else if (ev & (LN_EV_TIMEOUT | LN_EV_CRCERR)) {
            if (ev & LN_EV_CRCERR) l->st.bad_frames++;
            attempt_failed(l, now);
        } else if (now > l->rx_deadline) {
            attempt_failed(l, now);
        }
        return;
    }
}
