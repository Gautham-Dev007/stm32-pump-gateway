#include <string.h>

#include "check.h"
#include "loranet.h"

/* ---------------- fake air with 20 nodes ---------------- */
typedef struct {
    bool online;
    int drop_polls, drop_acks, drop_cmds, drop_replies;   /* frames to swallow before behaving */
    uint8_t seq;
    bool unacked;
    int last_cmd_seq;
    int polls, cmds, cmd_dup, acks;
    char last_cmd[LN_CMD_MAX + 1];
    uint8_t sample[7];
    bool bad_ack_seq;                                     /* answer a CMD with an ACK of another sequence number */
} fnode_t;

static struct {
    fnode_t n[LN_NODES + 1];
    uint8_t reply[LN_MAX_FRAME]; int reply_len; bool have_reply;
    uint32_t ev;
    uint8_t rx_data[LN_MAX_FRAME]; int rx_len;
    int tx_count, tx_fail, never_txdone;
    uint32_t air_per_frame;
    uint32_t lcg; int loss_pct;
    int corrupt_next, foreign_next;
    bool fail_ack;                                        /* the radio refuses to send an ACK frame */
    uint32_t tx_start[4000], tx_air[4000]; int ntx;
    uint32_t *clock;
} A;

static bool lose(void)
{
    if (!A.loss_pct) return false;
    A.lcg = A.lcg * 1103515245u + 12345u;
    return (int)((A.lcg >> 16) % 100u) < A.loss_pct;
}

static void queue_reply(const ln_frame_t *f)
{
    if (A.loss_pct && lose()) return;
    A.reply_len = (int)ln_encode(f, A.reply, sizeof A.reply);
    A.have_reply = true;
    if (A.corrupt_next) { A.corrupt_next--; A.reply[7] ^= 0x10; }
}

static int a_tx(void *c, const uint8_t *d, size_t n)
{
    (void)c;
    if (A.tx_fail) return -1;
    if (A.fail_ack && n > 1 && (d[1] & 0x0F) == LN_ACK) return -1;
    A.tx_count++;
    if (A.ntx < 4000) { A.tx_start[A.ntx] = *A.clock; A.tx_air[A.ntx] = A.air_per_frame + (uint32_t)n; A.ntx++; }
    if (!A.never_txdone) A.ev |= LN_EV_TXDONE;
    A.have_reply = false;
    ln_frame_t f;
    if (ln_decode(d, n, &f) != 0 || f.src != 0 || f.dst < 1 || f.dst > LN_NODES) return 0;
    fnode_t *x = &A.n[f.dst];
    if (!x->online) return 0;
    if (f.type == LN_POLL) {
        if (x->drop_polls > 0) { x->drop_polls--; return 0; }
        x->polls++;
        if (!x->unacked) { x->seq++; x->unacked = true; }
        if (A.foreign_next) {
            A.foreign_next--;
            ln_frame_t g = { .type = LN_DATA, .src = 9, .dst = 0, .seq = 77, .len = 7 };
            queue_reply(&g);
            return 0;
        }
        if (x->drop_replies > 0) { x->drop_replies--; return 0; }
        ln_frame_t r = { .type = LN_DATA, .src = f.dst, .dst = 0, .seq = x->seq, .len = 7 };
        memcpy(r.payload, x->sample, 7);
        queue_reply(&r);
    } else if (f.type == LN_ACK) {
        if (x->drop_acks > 0) { x->drop_acks--; return 0; }
        if (x->unacked && f.seq == x->seq) x->unacked = false;
        x->acks++;
    } else if (f.type == LN_CMD) {
        if (x->drop_cmds > 0) { x->drop_cmds--; return 0; }
        if ((int)f.seq == x->last_cmd_seq) x->cmd_dup++;
        else { x->last_cmd_seq = f.seq; x->cmds++; memcpy(x->last_cmd, f.payload, f.len); x->last_cmd[f.len] = '\0'; }
        if (x->drop_replies > 0) { x->drop_replies--; return 0; }
        ln_frame_t r = { .type = LN_ACK, .src = f.dst, .dst = 0, .seq = x->bad_ack_seq ? (uint8_t)(f.seq ^ 0x55) : f.seq, .len = 0 };
        queue_reply(&r);
    }
    return 0;
}
static int a_rx(void *c, uint32_t t) { (void)c; (void)t; if (A.have_reply) { memcpy(A.rx_data, A.reply, (size_t)A.reply_len); A.rx_len = A.reply_len; A.have_reply = false; A.ev |= LN_EV_RXDONE; } else A.ev |= LN_EV_TIMEOUT; return 0; }
static uint32_t a_events(void *c) { (void)c; uint32_t e = A.ev; A.ev = 0; return e; }
static int a_read(void *c, uint8_t *b, size_t max, int *rssi, int *snr)
{
    (void)c;
    if ((size_t)A.rx_len > max) return -1;
    memcpy(b, A.rx_data, (size_t)A.rx_len);
    *rssi = -90; *snr = 7;
    return A.rx_len;
}
static uint32_t a_air(void *c, size_t n) { (void)c; return A.air_per_frame + (uint32_t)n; }

/* ---------------- callbacks ---------------- */
static struct { int samples, dups, online_ev, offline_ev, cmd_ok, cmd_fail; uint8_t last_node; int per_node[LN_NODES + 1]; } CB;
static void cb_sample(void *c, uint8_t n, const ln_node_t *x, bool dup) { (void)c; (void)x; if (dup) CB.dups++; else { CB.samples++; CB.per_node[n]++; } CB.last_node = n; }
static void cb_state(void *c, uint8_t n, bool on) { (void)c; (void)n; if (on) CB.online_ev++; else CB.offline_ev++; }
static void cb_cmd(void *c, uint8_t n, bool ok) { (void)c; (void)n; if (ok) CB.cmd_ok++; else CB.cmd_fail++; }

static ln_t L;
static uint32_t now;

static void fresh(uint32_t mask, uint32_t air)
{
    memset(&A, 0, sizeof A);
    memset(&CB, 0, sizeof CB);
    A.clock = &now;
    A.air_per_frame = air;
    for (int i = 1; i <= LN_NODES; i++) { A.n[i].online = true; A.n[i].last_cmd_seq = -1; for (int k = 0; k < 7; k++) A.n[i].sample[k] = (uint8_t)(i * 16 + k); }
    ln_radio_t r = { NULL, a_tx, a_rx, a_events, a_read, a_air };
    ln_cb_t cb = { NULL, cb_sample, cb_state, cb_cmd };
    ln_init(&L, &r, &cb);
    ln_configure(&L, mask, 60);
    now = 0;
    L.next_cycle = 0;
}

/* run until n more cycles have completed (1 ms steps) */
static void cycles(int n)
{
    uint32_t target = L.st.cycles + (uint32_t)n;
    for (uint32_t guard = 0; L.st.cycles < target && guard < 3000000u; guard++) { ln_poll(&L, now); now++; }
}

static void hex(const uint8_t *d, size_t n, char *out) { for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", d[i]); }

int main(void)
{
    /* ---- frame format (vectors computed independently, with a Python CRC-16/MODBUS) ---- */
    char h[80];
    uint8_t b[LN_MAX_FRAME];
    ln_frame_t f = { .type = LN_POLL, .src = 0, .dst = 7, .seq = 3, .len = 0 };
    size_t n = ln_encode(&f, b, sizeof b);
    hex(b, n, h); CHECK(n == 8 && !strcmp(h, "c711000703005d9e"));
    ln_frame_t d = { .type = LN_DATA, .src = 7, .dst = 0, .seq = 9, .len = 7 };
    memcpy(d.payload, "\x09\x29\x1a\x2c\x0f\xa0\x00", 7);
    n = ln_encode(&d, b, sizeof b); hex(b, n, h); CHECK(n == 15 && !strcmp(h, "c7120700090709291a2c0fa00087ff"));
    ln_frame_t c = { .type = LN_CMD, .src = 0, .dst = 20, .seq = 0xFF, .len = 8 };
    memcpy(c.payload, "PUMP OFF", 8);
    n = ln_encode(&c, b, sizeof b); hex(b, n, h); CHECK(n == 16 && !strcmp(h, "c7140014ff0850554d50204f464608bc"));
    ln_frame_t a = { .type = LN_ACK, .src = 20, .dst = 0, .seq = 0xFF, .len = 0 };
    n = ln_encode(&a, b, sizeof b); hex(b, n, h); CHECK(n == 8 && !strcmp(h, "c7131400ff00d16f"));
    /* decode round trip */
    uint8_t v[] = { 0xC7, 0x12, 0x07, 0x00, 0x09, 0x07, 0x09, 0x29, 0x1a, 0x2c, 0x0f, 0xa0, 0x00, 0x87, 0xff };
    ln_frame_t g;
    CHECK(ln_decode(v, sizeof v, &g) == 0 && g.type == LN_DATA && g.src == 7 && g.dst == 0 && g.seq == 9 && g.len == 7 && g.payload[1] == 0x29);
    /* every single-bit error is rejected (CRC-16 detects all of them) */
    int accepted = 0;
    for (size_t i = 0; i < sizeof v; i++) for (int bit = 0; bit < 8; bit++) {
        uint8_t w[sizeof v]; memcpy(w, v, sizeof v); w[i] ^= (uint8_t)(1 << bit);
        if (ln_decode(w, sizeof w, &g) == 0) accepted++;
    }
    CHECK(accepted == 0);
    CHECK(ln_decode(v, 7, &g) == LN_E_SHORT && ln_decode(v, 0, &g) == LN_E_SHORT);
    { uint8_t w[sizeof v]; memcpy(w, v, sizeof v); w[0] = 0xC6; CHECK(ln_decode(w, sizeof w, &g) == LN_E_MAGIC); }
    { uint8_t w[sizeof v]; memcpy(w, v, sizeof v); w[1] = 0x22; CHECK(ln_decode(w, sizeof w, &g) == LN_E_VERSION); }
    CHECK(ln_decode(v, sizeof v - 1, &g) == LN_E_LEN);                          /* length field disagrees with the frame */
    { uint8_t w[40]; memset(w, 0, sizeof w); w[0] = 0xC7; w[1] = 0x12; w[5] = 25; CHECK(ln_decode(w, 33, &g) == LN_E_LEN); }
    { uint8_t w[sizeof v + 1]; memcpy(w, v, sizeof v); w[sizeof v] = 0x00; CHECK(ln_decode(w, sizeof w, &g) == LN_E_LEN); }   /* a byte too many */
    /* valid CRC but bad type or address */
    { ln_frame_t t = { .type = LN_POLL, .src = 0, .dst = 1, .seq = 0 }; uint8_t w[16]; size_t m = ln_encode(&t, w, sizeof w);
      w[1] = 0x10; uint16_t cc = 0xFFFF; for (int i = 0; i < 6; i++) { cc ^= w[i]; for (int k = 0; k < 8; k++) cc = (cc & 1) ? (uint16_t)((cc >> 1) ^ 0xA001) : (uint16_t)(cc >> 1); }
      w[6] = (uint8_t)cc; w[7] = (uint8_t)(cc >> 8);
      CHECK(m == 8 && ln_decode(w, m, &g) == LN_E_TYPE);
      w[1] = 0x11; w[2] = 21; cc = 0xFFFF; for (int i = 0; i < 6; i++) { cc ^= w[i]; for (int k = 0; k < 8; k++) cc = (cc & 1) ? (uint16_t)((cc >> 1) ^ 0xA001) : (uint16_t)(cc >> 1); }
      w[6] = (uint8_t)cc; w[7] = (uint8_t)(cc >> 8);
      CHECK(ln_decode(w, m, &g) == LN_E_ADDR);
      w[2] = 0; w[3] = 21; cc = 0xFFFF; for (int i = 0; i < 6; i++) { cc ^= w[i]; for (int k = 0; k < 8; k++) cc = (cc & 1) ? (uint16_t)((cc >> 1) ^ 0xA001) : (uint16_t)(cc >> 1); }
      w[6] = (uint8_t)cc; w[7] = (uint8_t)(cc >> 8);
      CHECK(ln_decode(w, m, &g) == LN_E_ADDR);                 /* destination 21 */
      w[3] = 20; cc = 0xFFFF; for (int i = 0; i < 6; i++) { cc ^= w[i]; for (int k = 0; k < 8; k++) cc = (cc & 1) ? (uint16_t)((cc >> 1) ^ 0xA001) : (uint16_t)(cc >> 1); }
      w[6] = (uint8_t)cc; w[7] = (uint8_t)(cc >> 8);
      CHECK(ln_decode(w, m, &g) == 0 && g.dst == 20); }
    { ln_frame_t t = { .type = 9, .len = 0 }; CHECK(ln_encode(&t, b, sizeof b) == 0); t.type = LN_POLL; t.len = LN_MAX_PAYLOAD + 1; CHECK(ln_encode(&t, b, sizeof b) == 0);
      t.len = 0; CHECK(ln_encode(&t, b, 7) == 0); }

    /* ---- a clean cycle over all 20 nodes ---- */
    fresh((1u << LN_NODES) - 1u, 30);
    cycles(1);
    CHECK(CB.samples == 20 && CB.dups == 0 && CB.online_ev == 20 && CB.offline_ev == 0 && ln_online_count(&L) == 20);
    CHECK(A.tx_count == 40 && L.st.tx_frames == 40 && L.st.rx_frames == 20 && L.st.bad_frames == 0 && L.st.foreign == 0);
    for (int i = 1; i <= LN_NODES; i++) {
        CHECK(L.node[i].rx == 1 && L.node[i].polls == 1 && L.node[i].retries == 0 && CB.per_node[i] == 1 && A.n[i].acks == 1 && !A.n[i].unacked);
        CHECK(L.node[i].len == 7 && L.node[i].data[0] == (uint8_t)(i * 16) && L.node[i].data[6] == (uint8_t)(i * 16 + 6) && L.node[i].rssi == -90 && L.node[i].snr == 7);
    }
    uint32_t first_cycle_end = now, cs1 = L.cycle_start;
    /* the next cycle starts one poll period after the previous one began, not before */
    cycles(1);
    CHECK(now - first_cycle_end >= 50000u && L.st.cycles == 2 && L.cycle_start - cs1 == 60000u);      /* cycles start on a fixed 60 s grid */
    CHECK(CB.samples == 40 && CB.dups == 0 && L.node[5].last_seq == 2);

    /* ---- node mask ---- */
    fresh((1u << 2) | (1u << 19), 30);
    cycles(1);
    CHECK(CB.samples == 2 && L.node[3].rx == 1 && L.node[20].rx == 1 && L.node[1].polls == 0 && L.node[4].polls == 0 && A.tx_count == 4);
    fresh(0, 30);
    for (int i = 0; i < 2000; i++) { ln_poll(&L, now); now++; }
    CHECK(A.tx_count == 0 && L.st.cycles >= 1);

    /* ---- losses: retries, then offline, then back ---- */
    fresh(1u << 3, 30);           /* node 4 only */
    A.n[4].drop_polls = 2;
    cycles(1);
    CHECK(L.node[4].rx == 1 && L.node[4].retries == 2 && L.node[4].misses == 0 && L.node[4].polls == 3 && A.n[4].polls == 1 && CB.samples == 1 && A.tx_count == 4);   /* 3 polls + ACK, the node heard only the last */
    fresh(1u << 3, 30);
    A.n[4].drop_replies = 1;      /* the answer is lost once: the poll is repeated, the node resends the same sample */
    cycles(1);
    CHECK(L.node[4].rx == 1 && L.node[4].retries == 1 && A.n[4].polls == 2 && A.n[4].seq == 1 && CB.samples == 1 && CB.dups == 0);
    fresh(1u << 3, 30);
    A.n[4].online = false;
    cycles(1);
    CHECK(L.node[4].misses == 1 && L.node[4].rx == 0 && !L.node[4].online && A.tx_count == LN_TRIES && CB.offline_ev == 0 && CB.online_ev == 0);   /* never seen: not "offline" */
    fresh(1u << 3, 30);
    cycles(1);
    CHECK(L.node[4].online && CB.online_ev == 1);
    A.n[4].online = false;
    L.next_cycle = now; cycles(1); CHECK(L.node[4].online && L.node[4].consec_miss == 1 && CB.offline_ev == 0);
    L.next_cycle = now; cycles(1); CHECK(L.node[4].online && L.node[4].consec_miss == 2 && CB.offline_ev == 0);
    L.next_cycle = now; cycles(1); CHECK(!L.node[4].online && L.node[4].consec_miss == 3 && CB.offline_ev == 1);                  /* LN_OFFLINE_AFTER cycles */
    L.next_cycle = now; cycles(1); CHECK(!L.node[4].online && CB.offline_ev == 1);                                                /* reported once */
    A.n[4].online = true;
    L.next_cycle = now; cycles(1); CHECK(L.node[4].online && CB.online_ev == 2 && L.node[4].consec_miss == 0);

    /* ---- duplicate rejection: the ACK is lost, the node sends the same sample again ---- */
    fresh(1u << 6, 30);
    A.n[7].drop_acks = 1;
    cycles(1);
    CHECK(CB.samples == 1 && CB.dups == 0 && A.n[7].unacked);
    L.next_cycle = now; cycles(1);
    CHECK(CB.samples == 1 && CB.dups == 1 && L.node[7].dup == 1 && L.node[7].rx == 2 && !A.n[7].unacked);      /* not published twice, and ACKed this time */
    L.next_cycle = now; cycles(1);
    CHECK(CB.samples == 2 && CB.dups == 1 && L.node[7].last_seq == 2);                                         /* a new sample */

    /* ---- commands ---- */
    fresh(1u << 6, 30);
    CHECK(ln_send_cmd(&L, 7, "PUMP OFF") == 0 && ln_send_cmd(&L, 7, "X") == -1);                                /* one at a time */
    CHECK(ln_send_cmd(&L, 0, "X") == -1 && ln_send_cmd(&L, 21, "X") == -1 && ln_send_cmd(&L, 8, "") == -1 &&
          ln_send_cmd(&L, 8, "123456789012345678901234") == 0 && ln_send_cmd(&L, 9, "1234567890123456789012345") == -1);   /* 24 fits, 25 does not */
    L.node[8].cmd_pending = false;
    cycles(1);
    CHECK(A.n[7].cmds == 1 && !strcmp(A.n[7].last_cmd, "PUMP OFF") && CB.cmd_ok == 1 && CB.cmd_fail == 0 && L.node[7].cmds_ok == 1 && !L.node[7].cmd_pending);
    CHECK(A.tx_count == 3);                                                                                        /* POLL, ACK, CMD */
    L.next_cycle = now; cycles(1);
    CHECK(A.n[7].cmds == 1 && A.tx_count == 5);                                                                    /* it is not sent again */
    {   /* arrange: after the poll exchange, drop the first CMD answer */
        fresh(1u << 6, 30);
        ln_send_cmd(&L, 7, "PUMP ON");
        for (uint32_t k = 0; k < 400 && A.tx_count < 2; k++) { ln_poll(&L, now); now++; }      /* poll + ACK sent */
        A.n[7].drop_replies = 1;
        cycles(1);
        CHECK(A.n[7].cmds == 1 && A.n[7].cmd_dup == 1 && CB.cmd_ok == 1 && CB.cmd_fail == 0 && !strcmp(A.n[7].last_cmd, "PUMP ON"));   /* retried with the same seq: run once */
    }
    {   /* the command never gets through */
        fresh(1u << 6, 30);
        ln_send_cmd(&L, 7, "PUMP ON");
        A.n[7].drop_cmds = 99;
        cycles(1);
        CHECK(A.n[7].cmds == 0 && CB.cmd_fail == 1 && CB.cmd_ok == 0 && L.node[7].cmds_failed == 1 && !L.node[7].cmd_pending && A.tx_count == 2 + LN_TRIES);
    }
    {   /* the node's ACK carries another sequence number: it does not confirm the command */
        fresh(1u << 6, 30);
        ln_send_cmd(&L, 7, "PUMP ON");
        A.n[7].bad_ack_seq = true;
        cycles(1);
        CHECK(CB.cmd_ok == 0 && CB.cmd_fail == 1 && L.node[7].cmds_ok == 0);
    }
    {   /* a failed ACK transmission is not repeated: the node resends its sample instead */
        fresh(1u << 3, 30);
        A.fail_ack = true;
        cycles(1);
        CHECK(L.st.radio_errors == 1 && CB.samples == 1);
    }
    {   /* the command is for a node that is offline: no command is sent after a failed poll */
        fresh(1u << 6, 30);
        A.n[7].online = false;
        ln_send_cmd(&L, 7, "PUMP ON");
        cycles(1);
        CHECK(A.tx_count == LN_TRIES && L.node[7].cmd_pending && CB.cmd_fail == 0);                                  /* it waits for the node */
        A.n[7].online = true;
        L.next_cycle = now; cycles(1);
        CHECK(A.n[7].cmds == 1 && CB.cmd_ok == 1);
    }

    /* ---- bad and foreign frames ---- */
    fresh(1u << 3, 30);
    A.corrupt_next = 1;
    cycles(1);
    CHECK(L.st.bad_frames == 1 && L.node[4].rx == 1 && L.node[4].retries == 1 && CB.samples == 1);
    fresh(1u << 3, 30);
    A.foreign_next = 1;
    cycles(1);
    CHECK(L.st.foreign == 1 && L.node[4].rx == 1 && CB.samples == 1 && CB.per_node[9] == 0);

    /* ---- the air-time budget: never more than LN_BUDGET_MS of transmission in any rolling 60 s ---- */
    fresh((1u << LN_NODES) - 1u, 1000);        /* every frame takes about 1 s of air */
    cycles(1);
    CHECK(L.st.budget_waits > 0 && CB.samples == 20);
    uint32_t worst = 0;
    for (int i = 0; i < A.ntx; i++) {
        uint32_t sum = 0;
        for (int k = 0; k < A.ntx; k++) if (A.tx_start[k] <= A.tx_start[i] && A.tx_start[i] - A.tx_start[k] < 60000u) sum += A.tx_air[k];
        if (sum > worst) worst = sum;
    }
    CHECK(worst <= LN_BUDGET_MS + 100);

    /* ---- 20 nodes, 20 % of the frames lost in both directions ---- */
    fresh((1u << LN_NODES) - 1u, 30);
    A.loss_pct = 20; A.lcg = 12345;
    cycles(6);
    int all = 1; for (int i = 1; i <= LN_NODES; i++) if (CB.per_node[i] == 0) all = 0;
    uint32_t retries = 0, offs = 0;
    for (int i = 1; i <= LN_NODES; i++) { retries += L.node[i].retries; offs += !L.node[i].online; }
    CHECK(all && retries > 0 && CB.dups >= 0 && CB.samples >= 100 && CB.offline_ev == 0 && offs == 0);
    for (int i = 1; i <= LN_NODES; i++) CHECK(A.n[i].seq >= CB.per_node[i] && (int)A.n[i].seq <= CB.per_node[i] + 1 + (int)L.node[i].dup);   /* no sample lost, none counted twice */

    /* ---- radio failures ---- */
    fresh(1u << 3, 30);
    A.tx_fail = 1;
    cycles(1);
    CHECK(L.st.radio_errors >= LN_TRIES && L.node[4].misses == 1 && L.st.cycles == 1);
    fresh(1u << 3, 30);
    A.never_txdone = 1;                         /* the radio never reports the end of a transmission */
    cycles(1);
    CHECK(L.st.stuck >= 1 && L.st.cycles == 1);
    return CHECK_DONE();
}
