#ifndef AT_H
#define AT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AT_LINE_MAX 256   /* a +QMTRECV line holds the topic, the length and the whole payload */
#define AT_RSP_MAX  320
#define AT_CMD_MAX  160
#define AT_DATA_MAX 300   /* text after the data prompt: SMS (161), MQTT publish (telemetry JSON) */
#define AT_QUEUE    6
#define AT_URC_MAX  20

typedef enum {
    AT_OK = 0,
    AT_ERROR,        /* "ERROR" */
    AT_CME_ERROR,    /* "+CME ERROR: n"; code in .code */
    AT_CMS_ERROR,    /* "+CMS ERROR: n" */
    AT_TIMEOUT,      /* no final result in time */
    AT_ABORTED,      /* at_abort_all() */
} at_result_t;

typedef struct {
    at_result_t result;
    int code;               /* CME / CMS error number, else 0 */
    const char *rsp;        /* response lines (without the final result), '\n' between them; valid in the callback only */
    uint16_t rsp_len;
    uint32_t elapsed_ms;
} at_done_t;

typedef void (*at_done_fn)(const at_done_t *d, void *ctx);
typedef void (*at_urc_fn)(const char *line, void *ctx);
typedef size_t (*at_write_fn)(const void *data, size_t len, void *ctx);

typedef struct {
    const char *cmd;         /* "AT+CSQ" (no CR); copied */
    uint32_t timeout_ms;     /* 0 = 300 ms */
    const char *rsp_prefix;  /* optional: lines starting with this are response lines, not URCs */
    const char *final_ok;    /* optional: a line equal to this ends the command like OK ("SEND OK") */
    const char *final_err;   /* optional: a line equal to this ends the command like ERROR ("NO CARRIER" for ATA) */
    const char *data;        /* optional: sent after the data prompt (copied) */
    uint16_t data_len;
    bool prompt_gt;          /* the prompt is ">" alone (Quectel MQTT publish / willex) instead of "> " (SMS) */
    bool no_urc;             /* the answer carries user text (SMS bodies): after the rsp_prefix line no line is taken for a URC */
    at_done_fn done;         /* may be NULL */
    void *ctx;
} at_cmd_t;

typedef struct {
    const char *prefix;      /* "+CMTI:" */
    at_urc_fn fn;
    void *ctx;
} at_urc_t;

typedef struct {
    uint32_t cmds, ok, errors, timeouts, urcs, unknown_lines, overflows, aborted;
} at_stats_t;

typedef struct {
    char cmd[AT_CMD_MAX];
    char data[AT_DATA_MAX];
    uint16_t data_len;
    bool prompt_gt;
    uint32_t timeout_ms;
    char rsp_prefix[16];
    char final_ok[16];
    char final_err[16];
    bool no_urc;
    bool hdr_seen;
    at_done_fn done;
    void *ctx;
} at_slot_t;

typedef struct {
    at_write_fn write;
    void *wctx;
    at_slot_t q[AT_QUEUE];
    uint8_t q_head, q_count;
    bool inflight, data_sent;
    uint32_t sent_ms;
    char line[AT_LINE_MAX];
    uint16_t line_len;
    bool line_over;
    char rsp[AT_RSP_MAX];
    uint16_t rsp_len;
    at_urc_t urcs[AT_URC_MAX];
    uint8_t n_urcs;
    at_stats_t stats;
    uint32_t now_ms;
} at_t;

void at_init(at_t *a, at_write_fn write, void *wctx);
int at_add_urc(at_t *a, const char *prefix, at_urc_fn fn, void *ctx);   /* 0 = ok, -1 = table full */
/* Queues a command. 0 = ok, -1 = queue full or bad arguments. */
int at_submit(at_t *a, const at_cmd_t *c);
void at_rx(at_t *a, uint8_t byte, uint32_t now_ms);
void at_poll(at_t *a, uint32_t now_ms);          /* sends the next command, detects timeouts */
bool at_busy(const at_t *a);                      /* a command is in flight or queued */
void at_abort_all(at_t *a);                       /* ends every command with AT_ABORTED (modem reset) */
const char *at_result_str(at_result_t r);

/* Small parsing helpers for response lines. */
const char *at_find_line(const char *rsp, const char *prefix);        /* line starting with prefix, or NULL */
int at_parse_ints(const char *s, int *out, int max);                  /* "1,5,\"x\"" -> numbers, skipping text; returns count */
bool at_get_string(const char *s, int index, char *out, size_t outlen); /* index-th "quoted" string of the line */

#endif
