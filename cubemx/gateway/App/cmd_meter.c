#include "cmd_meter.h"

#include <stdio.h>
#include <string.h>

#include "cli.h"
#include "config.h"
#include "log.h"
#include "meter.h"
#include "meter_hal.h"

static int32_t p1_raw[MTR_CHANNELS], p1_true[MTR_CHANNELS];
static uint16_t p1_set;   /* bit per channel */

static int find_ch(const char *name)
{
    for (int i = 0; i < MTR_CHANNELS; i++) {
        if (strcmp(name, meter_ch_name[i]) == 0) {
            return i;
        }
    }
    return -1;
}

static int read_values(int cycle, meter_values_t *v, meter_window_t *w)
{
    if (!(cycle ? meter_snapshot_cycle(w) : meter_snapshot(w))) {
        cli_printf("error: no readings yet\r\n");
        return 0;
    }
    meter_compute(w, meter_hal_vrefint_cal(), g_cfg.cal, v);
    return 1;
}

int cmd_meter(int argc, char **argv)
{
    int cycle = argc == 2 && strcmp(argv[1], "cycle") == 0;
    if (argc > 2 || (argc == 2 && !cycle)) {
        return CLI_USAGE;
    }
    meter_values_t v;
    meter_window_t w;
    if (!read_values(cycle, &v, &w)) {
        return CLI_FAILED;
    }
    char a[16], b[16], c[16];
    cli_printf("window  #%lu: %u cycles, %u scans, %u synced, sync %s%c, freq %s Hz\r\n",
               (unsigned long)w.seq, v.cycles, v.n, w.synced, v.sync_src >= 0 ? "L" : "none",
               v.sync_src >= 0 ? (char)('1' + v.sync_src) : ' ',
               v.freq_mhz ? meter_fmt_milli(v.freq_mhz, a, sizeof a) : "-");
    cli_printf("adc     rate %lu Hz, vdda %lu mV, dma irqs %lu, errors %lu\r\n",
               (unsigned long)meter_hal_rate_hz(), (unsigned long)v.vdda_mv,
               (unsigned long)meter_hal_dma_halves(), (unsigned long)meter_hal_errors());
    cli_printf("%-6s %12s %12s %12s\r\n", "ch", "value", "uncal", "pin mV");
    for (int i = 0; i < MTR_CHANNELS; i++) {
        cli_printf("%-6s %10s %s %10s %s %12s%s\r\n", meter_ch_name[i],
                   meter_fmt_milli(v.value[i], a, sizeof a), meter_ch_unit[i],
                   meter_fmt_milli(v.raw[i], b, sizeof b), meter_ch_unit[i],
                   meter_fmt_milli(v.pin_uv[i], c, sizeof c), i <= MTR_IC ? " rms" : "");
    }
    return 0;
}

static int set_cal(int ch, const cfg_cal_t *c)
{
    char key[24], val[16], err[48];
    snprintf(key, sizeof key, "cal.%s.gain", meter_ch_name[ch]);
    snprintf(val, sizeof val, "%ld", (long)c->gain_ppm);
    if (cfg_set(key, val, err, sizeof err) != 0) {
        cli_printf("error: %s\r\n", err);
        return CLI_FAILED;
    }
    snprintf(key, sizeof key, "cal.%s.offset", meter_ch_name[ch]);
    snprintf(val, sizeof val, "%ld", (long)c->offset);
    if (cfg_set(key, val, err, sizeof err) != 0) {
        cli_printf("error: %s\r\n", err);
        return CLI_FAILED;
    }
    char o[16];
    cli_printf("ok: %s gain %ld ppm, offset %s %s; 'config save' to keep\r\n", meter_ch_name[ch],
               (long)c->gain_ppm, meter_fmt_milli(c->offset, o, sizeof o), meter_ch_unit[ch]);
    LOGI("cal", "%s gain %ld ppm offset %ld", meter_ch_name[ch], (long)c->gain_ppm, (long)c->offset);
    return 0;
}

static const char *cal_error(int rc)
{
    return rc == MTR_CAL_TOO_CLOSE ? "the two readings are less than 0.1 apart"
                                   : "result outside the limits (gain 0.5..2, offset +-100)";
}

int cmd_cal(int argc, char **argv)
{
    char a[16], b[16];
    if (argc == 1) {
        cli_printf("%-6s %12s %12s\r\n", "ch", "gain ppm", "offset");
        for (int i = 0; i < MTR_CHANNELS; i++) {
            cli_printf("%-6s %12ld %10s %s%s\r\n", meter_ch_name[i], (long)g_cfg.cal[i].gain_ppm,
                       meter_fmt_milli(g_cfg.cal[i].offset, a, sizeof a), meter_ch_unit[i],
                       (p1_set >> i) & 1u ? "  (point 1 taken)" : "");
        }
        return 0;
    }
    int ch = find_ch(argv[1]);
    if (ch < 0 || argc < 3) {
        return CLI_USAGE;
    }
    if (argc == 3 && strcmp(argv[2], "reset") == 0) {
        cfg_cal_t c = { 1000000, 0 };
        p1_set &= (uint16_t)~(1u << ch);
        return set_cal(ch, &c);
    }
    int32_t t;
    if (argc != 4 || meter_parse_milli(argv[3], &t) != 0) {
        return CLI_USAGE;
    }
    meter_values_t v;
    meter_window_t w;
    if (!read_values(0, &v, &w)) {
        return CLI_FAILED;
    }
    int32_t r = v.raw[ch];
    cfg_cal_t c;
    if (strcmp(argv[2], "1") == 0) {
        p1_raw[ch] = r;
        p1_true[ch] = t;
        p1_set |= (uint16_t)(1u << ch);
        cli_printf("point 1: %s reads %s %s uncalibrated, true %s; now apply point 2\r\n",
                   meter_ch_name[ch], meter_fmt_milli(r, a, sizeof a), meter_ch_unit[ch],
                   meter_fmt_milli(t, b, sizeof b));
        return 0;
    }
    int rc;
    if (strcmp(argv[2], "2") == 0) {
        if (!((p1_set >> ch) & 1u)) {
            cli_printf("error: take point 1 first\r\n");
            return CLI_FAILED;
        }
        cli_printf("point 2: %s reads %s %s uncalibrated, true %s\r\n", meter_ch_name[ch],
                   meter_fmt_milli(r, a, sizeof a), meter_ch_unit[ch], meter_fmt_milli(t, b, sizeof b));
        rc = meter_cal_two_point(p1_raw[ch], p1_true[ch], r, t, &c);
    } else if (strcmp(argv[2], "gain") == 0) {
        rc = meter_cal_one_point(r, t, &c);
    } else {
        return CLI_USAGE;
    }
    if (rc != MTR_CAL_OK) {
        cli_printf("error: %s\r\n", cal_error(rc));
        return CLI_FAILED;
    }
    p1_set &= (uint16_t)~(1u << ch);
    return set_cal(ch, &c);
}
