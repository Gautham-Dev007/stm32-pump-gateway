/* Frame: C7 | ver<<4|type | src | dst | seq | len | payload | crc16
 * The gateway polls nodes 1..20 one at a time (not LoRaWAN). */
#ifndef LORANET_H
#define LORANET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LN_MAGIC          0xC7
#define LN_VERSION        1
#define LN_HDR            6
#define LN_MAX_PAYLOAD    24
#define LN_MAX_FRAME      (LN_HDR + LN_MAX_PAYLOAD + 2)
#define LN_NODES          20
#define LN_CMD_MAX        LN_MAX_PAYLOAD
#define LN_TRIES          3          /* transmissions of a poll or of a command per node and cycle */
#define LN_OFFLINE_AFTER  3          /* cycles without an answer before a node is marked offline */
#define LN_TURNAROUND_MS  150        /* time a node needs to answer (assumed, set in the node firmware) */
#define LN_GUARD_MS       100
#define LN_BUDGET_MS      6000       /* own limit on the gateway's air time per rolling minute (10 %) */

enum { LN_POLL = 1, LN_DATA = 2, LN_ACK = 3, LN_CMD = 4 };
enum { LN_E_SHORT = -1, LN_E_MAGIC = -2, LN_E_VERSION = -3, LN_E_LEN = -4, LN_E_CRC = -5, LN_E_TYPE = -6, LN_E_ADDR = -7 };
enum { LN_EV_TXDONE = 1, LN_EV_RXDONE = 2, LN_EV_TIMEOUT = 4, LN_EV_CRCERR = 8 };

typedef struct {
    uint8_t type, src, dst, seq, len;
    uint8_t payload[LN_MAX_PAYLOAD];
} ln_frame_t;

size_t ln_encode(const ln_frame_t *f, uint8_t *out, size_t max);        /* bytes written, 0 on error */
int ln_decode(const uint8_t *in, size_t n, ln_frame_t *f);              /* 0 or LN_E_* */

typedef struct {
    void *ctx;
    int (*tx)(void *ctx, const uint8_t *data, size_t len);              /* start a transmission, 0 = started */
    int (*rx)(void *ctx, uint32_t timeout_ms);                          /* start one reception */
    uint32_t (*events)(void *ctx);                                       /* LN_EV_* since the last call, cleared */
    int (*read)(void *ctx, uint8_t *buf, size_t max, int *rssi, int *snr);   /* length or -1 */
    uint32_t (*airtime_ms)(void *ctx, size_t len);
} ln_radio_t;

typedef struct {
    bool known, online;
    bool have_seq;
    uint8_t last_seq, len;
    uint8_t data[LN_MAX_PAYLOAD];
    int rssi, snr;
    uint32_t last_ms, polls, rx, dup, retries, misses, consec_miss;
    uint8_t cmd_len;
    bool cmd_pending;
    char cmd[LN_CMD_MAX + 1];
    uint32_t cmds_ok, cmds_failed;
} ln_node_t;

typedef struct {
    uint32_t cycles, tx_frames, rx_frames, bad_frames, foreign, budget_waits, radio_errors, stuck;
    uint32_t last_cycle_ms;
} ln_stats_t;

typedef struct ln ln_t;
typedef struct {
    void *ctx;
    void (*sample)(void *ctx, uint8_t node, const ln_node_t *n, bool duplicate);
    void (*state)(void *ctx, uint8_t node, bool online);
    void (*cmd_done)(void *ctx, uint8_t node, bool ok);
} ln_cb_t;

struct ln {
    ln_radio_t radio;
    ln_cb_t cb;
    ln_node_t node[LN_NODES + 1];                /* index = address; 0 unused */
    ln_stats_t st;
    uint32_t mask, poll_ms;
    /* engine */
    int state, phase, cur, attempt;
    uint8_t mseq, expect_seq;
    uint32_t next_cycle, cycle_start, wait_ms, state_since, rx_deadline;
    uint16_t bucket[60];
    uint32_t bucket_sec;
    uint8_t out[LN_MAX_FRAME];
    size_t out_len;
};

void ln_init(ln_t *l, const ln_radio_t *r, const ln_cb_t *cb);
void ln_configure(ln_t *l, uint32_t node_mask, uint32_t poll_s);     /* bit n-1 = node n */
void ln_poll(ln_t *l, uint32_t now_ms);
int ln_send_cmd(ln_t *l, uint8_t node, const char *text);            /* 0 queued; -1 unknown node / too long / one already pending */
const char *ln_state_str(const ln_t *l);
unsigned ln_online_count(const ln_t *l);

#endif
