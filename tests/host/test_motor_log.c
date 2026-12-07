#include <string.h>

#include "check.h"
#include "eeprom.h"
#include "fake_eeprom.h"
#include "motor_log.h"

static motor_event_t ev(motor_ev_type_t t, motor_trip_t c, uint32_t ms)
{
    motor_event_t e;
    memset(&e, 0, sizeof e);
    e.type = (uint8_t)t;
    e.cause = (uint8_t)c;
    e.t_ms = ms;
    e.thermal_pct = 42;
    for (int p = 0; p < 3; p++) {
        e.meas.vll_mv[p] = 415000 + p;
        e.meas.i_ma[p] = 8000 + (int32_t)ms;
    }
    e.meas.freq_mhz = 50000;
    return e;
}

int main(void)
{
    fe_reset();
    ee_init(&fe_bus);
    /* config records live below 0x1000: make sure the log never touches them */
    memset(fe_mem, 0xA5, 0x1000);
    memset(fe_mem + 0x1FC0, 0x5A, 0x40);

    CHECK(mlog_init() == 0 && mlog_count() == 0 && !mlog_was_running());
    mlog_rec_t r;
    CHECK(mlog_get(0, &r) == -1);

    motor_event_t e = ev(EV_START, MT_NONE, 1000);
    CHECK(mlog_append(&e, "2026-12-06 10:00:00") == 0);
    CHECK(mlog_count() == 1 && mlog_was_running());
    CHECK(mlog_get(0, &r) == 0 && r.type == EV_START && r.seq == 1 && strcmp(r.rtc, "2026-12-06 10:00:00") == 0);
    CHECK(r.vll_mv[2] == 415002 && r.i_ma[0] == 9000 && r.freq_mhz == 50000 && r.thermal_pct == 42);

    /* survives a "reboot" */
    CHECK(mlog_init() == 1 && mlog_was_running());

    /* 100 records: the ring keeps the newest 63, in order */
    for (uint32_t k = 0; k < 100; k++) {
        e = ev(k % 2 ? EV_TRIP : EV_START, k % 2 ? MT_OVERLOAD : MT_NONE, 2000 + k);
        CHECK(mlog_append(&e, "") == 0);
    }
    CHECK(mlog_count() == 63);
    CHECK(mlog_init() == 63);
    for (unsigned b = 0; b < 63; b++) {
        CHECK(mlog_get(b, &r) == 0 && r.seq == 101 - b && r.uptime_ms == 2000 + 99 - b);
    }
    CHECK(mlog_get(63, &r) == -1);
    CHECK(!mlog_was_running());   /* newest: overload trip (not auto-restartable) */
    for (unsigned a = 0; a < 0x1000; a++) if (fe_mem[a] != 0xA5) { CHECK(0); break; }
    for (unsigned a = 0x1FC0; a < 0x2000; a++) if (fe_mem[a] != 0x5A) { CHECK(0); break; }

    /* a supply trip is still "run requested" (auto restart after a later power cut) */
    e = ev(EV_TRIP, MT_UNDER_VOLTAGE, 5000);
    CHECK(mlog_append(&e, "") == 0 && mlog_was_running());
    CHECK(mlog_init() == 63 && mlog_was_running());
    e = ev(EV_STOP, MT_NONE, 5100);
    CHECK(mlog_append(&e, "") == 0 && !mlog_was_running());

    uint32_t before = mlog_next_seq();
    fe_power_fail_after = 1;   /* first page of the record programs, the second is lost */
    e = ev(EV_START, MT_NONE, 6000);
    (void)mlog_append(&e, "");
    fe_power_fail_after = -1;
    CHECK(mlog_init() >= 1);
    CHECK(mlog_get(0, &r) == 0 && r.type == EV_STOP && mlog_next_seq() == before);
    CHECK(!mlog_was_running());
    e = ev(EV_START, MT_NONE, 6100);
    CHECK(mlog_append(&e, "") == 0 && mlog_get(0, &r) == 0 && r.uptime_ms == 6100);

    /* clear: a marker, listings stop there, survives a reboot */
    CHECK(mlog_clear() == 0 && mlog_count() == 0 && !mlog_was_running());
    CHECK(mlog_init() == 0);
    e = ev(EV_START, MT_NONE, 7000);
    CHECK(mlog_append(&e, "") == 0 && mlog_count() == 1);
    CHECK(mlog_init() == 1 && mlog_get(0, &r) == 0 && r.uptime_ms == 7000 && mlog_get(1, &r) == -1);

    /* write-protect stuck: append reports the error, nothing changes */
    fe_stuck_wp = 1;
    e = ev(EV_STOP, MT_NONE, 8000);
    CHECK(mlog_append(&e, "") != 0 && mlog_count() == 1);
    fe_stuck_wp = 0;
    CHECK(mlog_init() == 1);
    return CHECK_DONE();
}
