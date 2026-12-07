#ifndef IVRS_H
#define IVRS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "at.h"

#define IVRS_ADMINS     4
#define IVRS_PIN_MAX    8
#define IVRS_PIN_TRIES  3
#define IVRS_LOCK_MS    (15u * 60u * 1000u)
#define IVRS_IDLE_MS    20000u     /* no key for this long: goodbye */
#define IVRS_CALL_MAX_MS 180000u   /* a call never lasts longer */
#define IVRS_SAY_MAX    110

typedef struct {
    uint32_t calls, rejected_caller, rejected_disabled, rejected_locked, answered, answer_failed, dtmf_unsupported;
    uint32_t wrong_pin, locked_out, commands, refused, remote_hangups, timeouts, speak_failed, keys;
} ivrs_stats_t;

typedef struct {
    at_t *at;
    const char (*admin)[16];
    const char *pin;                                   /* digits only, 1..8; anything else: voice commands disabled */
    bool (*enabled)(void *ctx);                        /* modem online and the SIM profile allows voice */
    int (*exec)(const char *line, char *out, size_t outlen, void *ctx);
    size_t (*status)(char *out, size_t outlen, void *ctx);
    void *ctx;
    /* state */
    uint8_t state, phase, after, step;
    bool cmd_out, cmd_done, ringing, clip_seen, ended, spoken, authed, ring_pending_check;
    at_result_t res;
    uint32_t now, next_at, ring_ms, call_ms, key_ms, say_deadline, block_until;
    char number[24];
    int8_t slot;
    char say_text[IVRS_SAY_MAX + 1];
    char pinbuf[IVRS_PIN_MAX + 2];
    uint8_t pin_len;
    char keys[16];
    uint8_t n_keys;
    uint8_t fails[IVRS_ADMINS];
    uint32_t locked_until[IVRS_ADMINS];
    bool locked[IVRS_ADMINS];
    ivrs_stats_t st;
    uint32_t event_seq;
    char last_event[64];
} ivrs_t;

void ivrs_init(ivrs_t *s, at_t *at, const char (*admin)[16], const char *pin, bool (*enabled)(void *),
               int (*exec)(const char *, char *, size_t, void *), size_t (*status)(char *, size_t, void *), void *ctx);
void ivrs_poll(ivrs_t *s, uint32_t now_ms);
const char *ivrs_state_str(const ivrs_t *s);
bool ivrs_pin_valid(const char *pin);                 /* 1..8 digits */

/* URC handlers: "RING", "+CLIP: ...", "NO CARRIER", "+QTONEDET: ...", "+QWTTS: ..." */
void ivrs_on_ring(ivrs_t *s);
void ivrs_on_clip(ivrs_t *s, const char *line);
void ivrs_on_no_carrier(ivrs_t *s);
void ivrs_on_dtmf(ivrs_t *s, const char *line);
void ivrs_on_qwtts(ivrs_t *s, const char *line);

bool ivrs_parse_dtmf(const char *line, char *digit);

#endif
