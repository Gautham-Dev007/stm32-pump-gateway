#include "remote_hal.h"

#include <stdio.h>
#include <string.h>

#include "cli.h"
#include "meter.h"
#include "modem_hal.h"
#include "motor.h"

int remote_exec(const char *line, char *out, size_t n, void *ctx)
{
    (void)ctx;
    char buf[CLI_LINE_MAX + 1];
    snprintf(buf, sizeof buf, "%s", line);
    cli_capture_begin(out, n);
    int rc = cli_exec_line(buf);
    (void)cli_capture_end();
    return rc;   /* 0 = done; a refusal or a usage error is reported to the sender */
}

size_t remote_status(char *out, size_t n, void *ctx)
{
    (void)ctx;
    motor_status_t st;
    motor_status(&st);
    char v1[12], v2[12], v3[12], i1[12], i2[12], i3[12];
    int len = snprintf(out, n, "%s", motor_state_str(st.state));
    if (st.state == MS_TRIPPED || st.state == MS_LOCKOUT) {
        len += snprintf(out + len, n - (size_t)len, " (%s)", motor_trip_str(st.cause));
    }
    if (st.have_data) {
        len += snprintf(out + len, n - (size_t)len, "; V %s/%s/%s; I %s/%s/%s A; th %u%%",
                        meter_fmt_milli(st.meas.vll_mv[0] / 1000 * 1000, v1, sizeof v1),
                        meter_fmt_milli(st.meas.vll_mv[1] / 1000 * 1000, v2, sizeof v2),
                        meter_fmt_milli(st.meas.vll_mv[2] / 1000 * 1000, v3, sizeof v3),
                        meter_fmt_milli(st.meas.i_ma[0], i1, sizeof i1), meter_fmt_milli(st.meas.i_ma[1], i2, sizeof i2),
                        meter_fmt_milli(st.meas.i_ma[2], i3, sizeof i3), (unsigned)(st.thermal_permille / 10u));
    }
    len += snprintf(out + len, n - (size_t)len, "; relays %u%u%u; CSQ %d", (unsigned)(st.relays & 1u),
                    (unsigned)((st.relays >> 1) & 1u), (unsigned)((st.relays >> 2) & 1u), modem_hal_get()->st.csq);
    return (size_t)len;
}
