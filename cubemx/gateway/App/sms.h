/* Message format: "<PIN> <COMMAND> [args]", admin numbers only. */
#ifndef SMS_H
#define SMS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "at.h"

#define SMS_ADMINS     4
#define SMS_PENDING    8
#define SMS_OUTBOX     8
#define SMS_TEXT_MAX   150   /* reply / alarm text; the data buffer of the AT engine holds 159 plus Ctrl-Z */
#define SMS_PIN_TRIES  3
#define SMS_LOCK_MS    (15u * 60u * 1000u)

typedef struct {
    char to[20];
    char text[SMS_TEXT_MAX + 1];
    uint8_t tries;
    uint32_t queued_ms;
} sms_out_t;

typedef struct {
    uint32_t received, ignored_sender, ignored_disabled, wrong_pin, locked_rx, executed, refused, bad_command;
    uint32_t sent, send_failed, alarms, alarms_dropped, deleted, read_errors;
} sms_stats_t;

typedef struct {
    /* inputs, set once */
    at_t *at;
    const char (*admin)[16];                         /* SMS_ADMINS entries, "" = unused */
    const char *pin;                                 /* "" = SMS commands disabled */
    bool (*online)(void *ctx);                       /* the modem is online */
    int (*exec)(const char *line, char *out, size_t outlen, void *ctx);   /* runs one console line, captures its output */
    size_t (*status)(char *out, size_t outlen, void *ctx);                /* one-line status for STATUS */
    void *ctx;
    /* state */
    uint8_t state, step, tries, phase;
    bool was_online, cmd_out, cmd_done;
    at_result_t res;
    int res_code;
    char rsp[AT_RSP_MAX];
    uint32_t next_at, now, ready_since;
    uint16_t pending[SMS_PENDING];
    uint8_t p_head, p_count;
    uint16_t cur_index;
    sms_out_t out[SMS_OUTBOX];
    uint8_t o_head, o_count;
    uint8_t fails[SMS_ADMINS];
    uint32_t locked_until[SMS_ADMINS];
    bool locked[SMS_ADMINS];
    char last_alarm[SMS_TEXT_MAX + 1];
    uint32_t last_alarm_ms;
    bool have_alarm;
    sms_stats_t st;
    uint32_t event_seq;                              /* increments with every last_event */
    char last_event[64];
} sms_t;

void sms_init(sms_t *s, at_t *at, const char (*admin)[16], const char *pin,
              bool (*online)(void *), int (*exec)(const char *, char *, size_t, void *),
              size_t (*status)(char *, size_t, void *), void *ctx);
void sms_poll(sms_t *s, uint32_t now_ms);
bool sms_ready(const sms_t *s);
/* Queue a message to a number. 0 = queued, -1 = outbox full or bad arguments. Long text is cut. */
int sms_send(sms_t *s, const char *to, const char *text, uint32_t now_ms);
/* Alarm to every admin number. The same text again within 60 s is not repeated. Returns messages queued. */
int sms_alarm(sms_t *s, const char *text, uint32_t now_ms);
void sms_on_cmti(sms_t *s, const char *line);       /* the "+CMTI: \"SM\",3" URC */
bool sms_number_match(const char *a, const char *b);   /* same subscriber: digits only, one is the suffix of the other (10 digits or more) */

#endif
