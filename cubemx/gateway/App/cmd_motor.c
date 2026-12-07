#include "cmd_motor.h"

#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "cli.h"
#include "config.h"
#include "log.h"
#include "meter.h"
#include "motor.h"
#include "motor_hal.h"
#include "motor_log.h"

static const char *ms(int32_t v, char *b) { return meter_fmt_milli(v, b, 12); }

static void show_status(void)
{
    motor_status_t st;
    motor_status(&st);
    char a[12], b[12], c[12];
    cli_printf("state     %s (%s starter)\r\n", motor_state_str(st.state),
               g_cfg.starter_mode == STARTER_STAR_DELTA ? "star-delta" : "DOL");
    cli_printf("relays    MAIN=%u STAR=%u DELTA=%u\r\n", (unsigned)(st.relays & 1u),
               (unsigned)((st.relays >> 1) & 1u), (unsigned)((st.relays >> 2) & 1u));
    cli_printf("last trip %s\r\n", motor_trip_str(st.cause));
    cli_printf("thermal   %u.%u %% (trip at 100, reset after overload below 50)\r\n",
               (unsigned)(st.thermal_permille / 10u), (unsigned)(st.thermal_permille % 10u));
    cli_printf("starts    %u in the last hour (max %u)\r\n", (unsigned)st.starts_last_hour,
               (unsigned)g_cfg.max_starts_per_hour);
    cli_printf("trips     %u motor-side in the last hour (lockout at %u)\r\n",
               (unsigned)st.trips_last_hour, (unsigned)MOTOR_TRIP_LIMIT);
    if (st.restart_wait_ms) {
        cli_printf("restart   in %lu s\r\n", (unsigned long)((st.restart_wait_ms + 999u) / 1000u));
    } else {
        cli_printf("restart   allowed\r\n");
    }
    if (!st.have_data) {
        cli_printf("readings  none yet\r\n");
        return;
    }
    cli_printf("V L-L     %s %s %s V\r\n", ms(st.meas.vll_mv[0], a), ms(st.meas.vll_mv[1], b), ms(st.meas.vll_mv[2], c));
    cli_printf("I         %s %s %s A\r\n", ms(st.meas.i_ma[0], a), ms(st.meas.i_ma[1], b), ms(st.meas.i_ma[2], c));
    cli_printf("freq      %s Hz\r\n", st.meas.freq_mhz ? ms((int32_t)st.meas.freq_mhz, a) : "-");
    cli_printf("log       %u events, %lu write errors, %lu dropped\r\n", mlog_count(),
               (unsigned long)motor_hal_log_errors(), (unsigned long)motor_hal_events_dropped());
}

static void show_log(unsigned n)
{
    unsigned have = mlog_count();
    if (n > have) n = have;
    if (n == 0u) {
        cli_printf("event log empty\r\n");
        return;
    }
    cli_printf("%5s %-19s %10s %-10s %-20s %-8s %4s %8s %8s\r\n", "seq", "rtc", "uptime s", "event",
               "cause", "state", "th%", "Vab", "Imax");
    /* oldest of the requested ones first */
    for (unsigned back = n; back-- > 0u;) {
        mlog_rec_t r;
        if (mlog_get(back, &r) != 0) {
            cli_printf("(record unreadable)\r\n");
            continue;
        }
        char v[12], i[12];
        int32_t imax = r.i_ma[0];
        for (int p = 1; p < 3; p++) if (r.i_ma[p] > imax) imax = r.i_ma[p];
        cli_printf("%5lu %-19s %6lu.%03lu %-10s %-20s %-8s %4u %8s %8s\r\n", (unsigned long)r.seq,
                   r.rtc[0] ? r.rtc : "-", (unsigned long)(r.uptime_ms / 1000u),
                   (unsigned long)(r.uptime_ms % 1000u), motor_event_str((motor_ev_type_t)r.type),
                   r.cause ? motor_trip_str((motor_trip_t)r.cause) : "-",
                   motor_state_str((motor_state_t)r.state), (unsigned)r.thermal_pct, ms(r.vll_mv[0], v),
                   ms(imax, i));
    }
}

int cmd_motor(int argc, char **argv)
{
    uint32_t now = HAL_GetTick();
    if (argc == 1) {
        show_status();
        return 0;
    }
    const char *c = argv[1];
    if (argc == 2 && strcmp(c, "start") == 0) {
        motor_result_t r = motor_start(now);
        motor_hal_apply();
        if (r == MR_OK) {
            cli_printf("ok\r\n");
            return 0;
        }
        if (r == MR_RESTART_DELAY) {
            motor_status_t st;
            motor_status(&st);
            cli_printf("refused: %s (%lu s left)\r\n", motor_result_str(r),
                       (unsigned long)((st.restart_wait_ms + 999u) / 1000u));
        } else {
            cli_printf("refused: %s\r\n", motor_result_str(r));
        }
        return 1;
    }
    if (argc == 2 && strcmp(c, "stop") == 0) {
        motor_stop(now);
        motor_hal_apply();
        cli_printf("ok\r\n");
        return 0;
    }
    if (argc == 2 && strcmp(c, "reset") == 0) {
        motor_result_t r = motor_reset(now);
        if (r == MR_BUSY) {
            cli_printf("nothing to reset: the motor is not tripped or locked out\r\n");
        } else {
            cli_printf(r == MR_OK ? "ok\r\n" : "refused: %s\r\n", motor_result_str(r));
        }
        return r == MR_OK ? 0 : 1;
    }
    if (strcmp(c, "log") == 0) {
        if (argc == 3 && strcmp(argv[2], "clear") == 0) {
            int st = mlog_clear();
            cli_printf(st == 0 ? "ok\r\n" : "error: EEPROM write failed\r\n");
            return st == 0 ? 0 : 1;
        }
        unsigned n = 10;
        if (argc == 3) {
            char *end;
            long v = strtol(argv[2], &end, 10);
            if (*end != '\0' || v < 1 || v > (long)MLOG_SLOTS) {
                return -1;
            }
            n = (unsigned)v;
        } else if (argc != 2) {
            return -1;
        }
        show_log(n);
        return 0;
    }
    return -1;
}
