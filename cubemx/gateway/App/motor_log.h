#ifndef MOTOR_LOG_H
#define MOTOR_LOG_H

#include <stdint.h>

#include "motor.h"

#define MLOG_BASE    0x1000u
#define MLOG_REC     64u
#define MLOG_SLOTS   63u
#define MLOG_CLEARED 0xFFu   /* type of the marker record written by mlog_clear() */

typedef struct {
    uint32_t seq;
    uint32_t uptime_ms;
    char rtc[20];          /* "YYYY-MM-DD HH:MM:SS" or "" */
    uint8_t type;          /* motor_ev_type_t or MLOG_CLEARED */
    uint8_t cause;         /* motor_trip_t */
    uint8_t state;         /* motor_state_t after the event */
    uint8_t thermal_pct;
    int32_t vll_mv[3];
    int32_t i_ma[3];
    uint32_t freq_mhz;
    uint32_t crc;          /* CRC-32 of the 60 bytes above */
} mlog_rec_t;

int mlog_init(void);                    /* scans the area; returns the number of listed records */
int mlog_append(const motor_event_t *e, const char *rtc);   /* 0 or an ee_status_t */
unsigned mlog_count(void);              /* records since the last clear (at most 63) */
int mlog_get(unsigned back, mlog_rec_t *out);   /* back 0 = newest; 0 ok, -1 none/invalid */
int mlog_clear(void);
int mlog_was_running(void);
uint32_t mlog_next_seq(void);

#endif
