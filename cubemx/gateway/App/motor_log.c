#include "motor_log.h"

#include <stddef.h>
#include <string.h>

#include "crc.h"
#include "eeprom.h"

_Static_assert(sizeof(mlog_rec_t) == MLOG_REC, "mlog_rec_t must be 64 bytes (2 EEPROM pages)");
_Static_assert(MLOG_BASE + MLOG_SLOTS * MLOG_REC <= 0x1FC0u, "log must end before 0x1FC0");

static struct {
    uint32_t head_seq;    /* sequence number of the newest record (0 = none) */
    uint8_t head_slot;
    uint8_t count;        /* listed records (since the last clear marker) */
    uint8_t running;
} lg;

static uint16_t slot_addr(unsigned slot) { return (uint16_t)(MLOG_BASE + slot * MLOG_REC); }

static uint32_t rec_crc(const mlog_rec_t *r) { return crc32(r, offsetof(mlog_rec_t, crc)); }

static int read_slot(unsigned slot, mlog_rec_t *r)
{
    if (ee_read(slot_addr(slot), r, sizeof *r) != EE_OK) return -1;
    if (r->seq == 0u || r->seq == 0xFFFFFFFFu || r->crc != rec_crc(r)) return -1;
    return 0;
}

static int is_on(const mlog_rec_t *r)
{
    return r->type == EV_START || r->type == EV_AUTO_START || r->type == EV_RUNNING ||
           (r->type == EV_TRIP && motor_auto_restartable((motor_trip_t)r->cause));
}

int mlog_init(void)
{
    memset(&lg, 0, sizeof lg);
    mlog_rec_t r;
    for (unsigned s = 0; s < MLOG_SLOTS; s++) {
        if (read_slot(s, &r) == 0 && r.seq > lg.head_seq) {
            lg.head_seq = r.seq;
            lg.head_slot = (uint8_t)s;
        }
    }
    if (lg.head_seq == 0u) return 0;
    /* Walk back while sequence numbers are consecutive and valid, up to a clear marker. */
    for (unsigned back = 0; back < MLOG_SLOTS; back++) {
        unsigned slot = (lg.head_slot + MLOG_SLOTS - back) % MLOG_SLOTS;
        if (read_slot(slot, &r) != 0 || r.seq != lg.head_seq - back) break;
        if (back == 0u) lg.running = (uint8_t)is_on(&r);
        if (r.type == MLOG_CLEARED) break;
        lg.count++;
    }
    return lg.count;
}

static int append_rec(mlog_rec_t *r)
{
    unsigned slot = lg.head_seq == 0u ? 0u : (lg.head_slot + 1u) % MLOG_SLOTS;
    r->seq = lg.head_seq + 1u;
    r->crc = rec_crc(r);
    int st = ee_write(slot_addr(slot), r, sizeof *r);
    if (st != EE_OK) return st;
    lg.head_seq = r->seq;
    lg.head_slot = (uint8_t)slot;
    return 0;
}

int mlog_append(const motor_event_t *e, const char *rtc)
{
    mlog_rec_t r;
    memset(&r, 0, sizeof r);
    r.uptime_ms = e->t_ms;
    if (rtc) strncpy(r.rtc, rtc, sizeof r.rtc - 1u);
    r.type = e->type;
    r.cause = e->cause;
    r.state = e->state;
    r.thermal_pct = e->thermal_pct;
    for (int p = 0; p < 3; p++) {
        r.vll_mv[p] = e->meas.vll_mv[p];
        r.i_ma[p] = e->meas.i_ma[p];
    }
    r.freq_mhz = e->meas.freq_mhz;
    int st = append_rec(&r);
    if (st == 0) {
        if (lg.count < MLOG_SLOTS) lg.count++;
        lg.running = (uint8_t)is_on(&r);
    }
    return st;
}

unsigned mlog_count(void) { return lg.count; }
uint32_t mlog_next_seq(void) { return lg.head_seq + 1u; }
int mlog_was_running(void) { return lg.running; }

int mlog_get(unsigned back, mlog_rec_t *out)
{
    if (back >= lg.count) return -1;
    unsigned slot = (lg.head_slot + MLOG_SLOTS - back) % MLOG_SLOTS;
    if (read_slot(slot, out) != 0 || out->seq != lg.head_seq - back) return -1;
    return 0;
}

int mlog_clear(void)
{
    mlog_rec_t r;
    memset(&r, 0, sizeof r);
    r.type = MLOG_CLEARED;
    int st = append_rec(&r);
    if (st == 0) {
        lg.count = 0;
        lg.running = 0;
    }
    return st;
}
