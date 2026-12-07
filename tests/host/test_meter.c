#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "meter.h"

#define FS 2000.0
#define VREFINT_V 1.212
static const uint16_t VREFINT_CAL = 1654;   /* round(1.212 / 3.0 * 4095) */

typedef struct {
    double freq, vdda;
    double v_rms[3], i_rms[3];          /* line values (V, A) */
    double h3, h5;                      /* harmonic amplitudes, fraction of the fundamental */
    double noise_v;                     /* RMS noise at the pin, volts, every channel */
    double i_lag_deg;
    double phase0_deg;                  /* start phase of L1 */
    double dc_pin[5];                   /* ai1 ai2 ai3 vbat vin, volts at the pin */
} scenario_t;

static uint64_t rng = 88172645463325252ull;
static double urand(void)
{
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return ((rng >> 11) + 0.5) / 9007199254740992.0;
}
static double gauss(void)
{
    return sqrt(-2.0 * log(urand())) * cos(2 * M_PI * urand());
}

static uint16_t code(double v, double vdda)
{
    double c = floor(v / vdda * 4095.0 + 0.5);
    return (uint16_t)(c < 0 ? 0 : c > 4095 ? 4095 : c);
}

static double wave(double t, double f, double rms_pin, double phase_rad, double h3, double h5)
{
    double a = rms_pin * sqrt(2.0);
    double w = 2 * M_PI * f * t + phase_rad;
    return a * (sin(w) + h3 * sin(3 * w) + h5 * sin(5 * w));
}

static void make_scan(const scenario_t *s, uint32_t k, uint16_t *scan)
{
    double t = k / FS, bias = s->vdda / 2;
    double ph0 = s->phase0_deg * M_PI / 180;
    for (int p = 0; p < 3; p++) {
        double ph = ph0 - p * 2 * M_PI / 3;
        double v = bias + wave(t, s->freq, s->v_rms[p] / 300.0, ph, s->h3, s->h5) + s->noise_v * gauss();
        double i = bias + wave(t, s->freq, s->i_rms[p] / 50.0, ph - s->i_lag_deg * M_PI / 180, s->h3, s->h5)
                   + s->noise_v * gauss();
        scan[MTR_IDX_VA + p] = code(v, s->vdda);
        scan[MTR_IDX_IA + p] = code(i, s->vdda);
    }
    static const int dc_idx[5] = { MTR_IDX_AI1, MTR_IDX_AI2, MTR_IDX_AI3, MTR_IDX_VBAT, MTR_IDX_VIN };
    for (int d = 0; d < 5; d++) {
        scan[dc_idx[d]] = code(s->dc_pin[d] + s->noise_v * gauss(), s->vdda);
    }
    scan[MTR_IDX_VREF] = code(VREFINT_V + s->noise_v * gauss(), s->vdda);
}

static double true_rms(double rms, const scenario_t *s, double scale)
{
    /* fundamental + harmonics + noise (referred to the line through the scale) */
    double n = s->noise_v * scale;
    return sqrt(rms * rms * (1 + s->h3 * s->h3 + s->h5 * s->h5) + n * n);
}

static cfg_cal_t unity[MTR_CHANNELS];

typedef struct {
    double max_agg_err, max_cyc_err, max_freq_err;
    int aggs, cycles;
    meter_values_t last;
} result_t;

static double rel_err(double got, double want)
{
    return want == 0 ? fabs(got) : fabs(got - want) / want;
}

/* Runs a scenario for `seconds`; skips the first `settle` aggregates (sync acquisition). */
static result_t run(const scenario_t *s, double seconds, int settle)
{
    result_t r = { 0 };
    meter_init();
    uint16_t half[20 * MTR_SCAN_LEN];
    uint32_t k = 0, last_agg = 0, last_cyc = 0;
    uint32_t total = (uint32_t)(seconds * FS);
    while (k < total) {
        for (int j = 0; j < 20; j++, k++) {
            make_scan(s, k, half + j * MTR_SCAN_LEN);
        }
        meter_feed(half, 20);
        meter_window_t w;
        meter_values_t v;
        if (meter_snapshot_cycle(&w) && w.seq != last_cyc) {
            last_cyc = w.seq;
            if ((int)last_agg > settle && w.synced) {
                meter_compute(&w, VREFINT_CAL, unity, &v);
                for (int p = 0; p < 3; p++) {
                    double e1 = rel_err(v.value[MTR_VA + p] / 1000.0, true_rms(s->v_rms[p], s, 300));
                    double e2 = rel_err(v.value[MTR_IA + p] / 1000.0, true_rms(s->i_rms[p], s, 50));
                    if (s->v_rms[p] > 0 && e1 > r.max_cyc_err) r.max_cyc_err = e1;
                    if (s->i_rms[p] > 0 && e2 > r.max_cyc_err) r.max_cyc_err = e2;
                }
                r.cycles++;
            }
        }
        if (meter_snapshot(&w) && w.seq != last_agg) {
            last_agg = w.seq;
            meter_compute(&w, VREFINT_CAL, unity, &v);
            if ((int)w.seq > settle) {
                for (int p = 0; p < 3; p++) {
                    double e1 = rel_err(v.value[MTR_VA + p] / 1000.0, true_rms(s->v_rms[p], s, 300));
                    double e2 = rel_err(v.value[MTR_IA + p] / 1000.0, true_rms(s->i_rms[p], s, 50));
                    if (s->v_rms[p] > 0 && e1 > r.max_agg_err) r.max_agg_err = e1;
                    if (s->i_rms[p] > 0 && e2 > r.max_agg_err) r.max_agg_err = e2;
                }
                if (v.freq_mhz) {
                    double fe = fabs(v.freq_mhz / 1000.0 - s->freq);
                    if (fe > r.max_freq_err) r.max_freq_err = fe;
                } else {
                    r.max_freq_err = 999;   /* must stay synced */
                }
                r.aggs++;
            }
            r.last = v;
        }
    }
    return r;
}

static scenario_t nominal(void)
{
    scenario_t s = {
        .freq = 50.0, .vdda = 3.3,
        .v_rms = { 230, 228, 232 }, .i_rms = { 10, 9.5, 10.5 },
        .h3 = 0.10, .h5 = 0.05, .noise_v = 0.003, .i_lag_deg = 30, .phase0_deg = 17,
        .dc_pin = { 0.5, 1.0, 1.5, 1.5, 2.0 },
    };
    return s;
}

static void test_helpers(void)
{
    CHECK(meter_isqrt64(0) == 0);
    CHECK(meter_isqrt64(1) == 1);
    CHECK(meter_isqrt64(15) == 3);
    CHECK(meter_isqrt64(16) == 4);
    CHECK(meter_isqrt64(4000000000000000000ull) == 2000000000u);
    CHECK(meter_isqrt64(UINT64_MAX) == 4294967295u);
    CHECK(meter_div_round(5, 2) == 3);
    CHECK(meter_div_round(-5, 2) == -3);
    CHECK(meter_div_round(4, 3) == 1);
    CHECK(meter_div_round(-4, 3) == -1);
    CHECK(meter_div_round(7, -2) == -4);
    CHECK(meter_div_round(1, 0) == 0);
    /* scan map: measurement channel -> DMA buffer index (ascending ADC channel, VREFINT = IN13) */
    CHECK(meter_scan_index[MTR_VBAT] == 9 && meter_scan_index[MTR_VIN] == 11);
    CHECK(MTR_IDX_VREF == 10 && MTR_SCAN_LEN == 12);
}

static void test_nominal(void)
{
    scenario_t s = nominal();
    result_t r = run(&s, 3.0, 1);
    printf("nominal 50 Hz: agg err %.3f %%, cycle err %.3f %%, freq err %.4f Hz, %d aggs\n",
           r.max_agg_err * 100, r.max_cyc_err * 100, r.max_freq_err, r.aggs);
    CHECK(r.aggs >= 12);
    CHECK(r.max_agg_err < 0.01);
    CHECK(r.max_cyc_err < 0.01);
    CHECK(r.max_freq_err < 0.02);
    CHECK(r.last.cycles == 10 && r.last.n >= 398 && r.last.n <= 402);
    CHECK(r.last.sync_src == 0);
    CHECK(abs((int)r.last.vdda_mv - 3300) <= 5);

    for (int p = 0; p < 3; p++) {
        double a = s.v_rms[p], b = s.v_rms[(p + 1) % 3], nz = s.noise_v * 300 * sqrt(2.0);
        double want = sqrt((a * a + b * b + a * b) * (1 + s.h5 * s.h5) + nz * nz);
        double got = r.last.vll[p] / 1000.0;
        printf("V L%d-L%d: %.3f V, expected %.3f V\n", p + 1, (p + 1) % 3 + 1, got, want);
        CHECK(fabs(got - want) / want < 0.01);
    }
    /* DC channels: AIN at the pin (1:1), VBATT x2, VIN x11 */
    CHECK(abs(r.last.value[MTR_AI1] - 500) <= 5);
    CHECK(abs(r.last.value[MTR_AI2] - 1000) <= 10);
    CHECK(abs(r.last.value[MTR_AI3] - 1500) <= 15);
    CHECK(abs(r.last.value[MTR_VBAT] - 3000) <= 30);
    CHECK(abs(r.last.value[MTR_VIN] - 22000) <= 220);
}

static void test_frequency_sweep(void)
{
    static const double freqs[] = { 45.0, 47.5, 49.5, 49.9, 50.3, 51.0, 52.5, 55.0 };
    double worst_cyc = 0;
    for (unsigned i = 0; i < sizeof freqs / sizeof freqs[0]; i++) {
        for (int ph = 0; ph < 360; ph += 45) {
            scenario_t s = nominal();
            s.freq = freqs[i];
            s.phase0_deg = ph;
            result_t r = run(&s, 2.0, 1);
            if (r.max_agg_err >= 0.01 || r.max_freq_err >= 0.05) {
                printf("  FAIL f=%.1f ph=%d: agg %.3f %% freq err %.4f\n", s.freq, ph,
                       r.max_agg_err * 100, r.max_freq_err);
            }
            CHECK(r.aggs >= 6);
            CHECK(r.max_agg_err < 0.01);
            CHECK(r.max_freq_err < 0.05);
            if (r.max_cyc_err > worst_cyc) worst_cyc = r.max_cyc_err;
        }
    }
    printf("45-55 Hz sweep: worst per-cycle error %.3f %%\n", worst_cyc * 100);

    CHECK(worst_cyc < 0.02);
}

static void test_vdda(void)
{
    static const double vdda[] = { 3.0, 3.3, 3.6 };
    for (int i = 0; i < 3; i++) {
        scenario_t s = nominal();
        s.vdda = vdda[i];
        result_t r = run(&s, 2.0, 1);
        printf("VDDA %.1f V: measured %lu mV, agg err %.3f %%, vin %ld mV\n", vdda[i],
               (unsigned long)r.last.vdda_mv, r.max_agg_err * 100, (long)r.last.value[MTR_VIN]);
        CHECK(abs((int)r.last.vdda_mv - (int)(vdda[i] * 1000)) <= 5);
        CHECK(r.max_agg_err < 0.01);
        CHECK(abs(r.last.value[MTR_VIN] - 22000) <= 220);
    }
}

static void test_phase_loss(void)
{
    scenario_t s = nominal();
    s.v_rms[0] = 0;   /* L1 lost: flat at the bias */
    s.i_rms[0] = 0;
    result_t r = run(&s, 2.0, 1);
    printf("L1 lost: va %ld mV, sync L%d, agg err %.3f %%, freq err %.4f\n",
           (long)r.last.value[MTR_VA], r.last.sync_src + 1, r.max_agg_err * 100, r.max_freq_err);
    CHECK(r.last.sync_src == 1);              /* moved to L2 */
    CHECK(r.last.value[MTR_VA] < 2000);       /* noise floor: 3 mV * 300 = 0.9 V */
    CHECK(r.max_agg_err < 0.01);
    CHECK(r.max_freq_err < 0.02);

    /* L1 drops while running: the meter must keep publishing and move to L2. */
    meter_init();
    scenario_t a = nominal(), b = nominal();
    b.v_rms[0] = 0;
    uint16_t half[20 * MTR_SCAN_LEN];
    for (uint32_t k = 0; k < 4000;) {
        for (int j = 0; j < 20; j++, k++) {
            make_scan(k < 2000 ? &a : &b, k, half + j * MTR_SCAN_LEN);
        }
        meter_feed(half, 20);
    }
    meter_window_t w;
    meter_values_t v;
    CHECK(meter_snapshot(&w));
    meter_compute(&w, VREFINT_CAL, unity, &v);
    CHECK(w.seq >= 9);                         /* 200 ms aggregates: 10 in 2 s, at most one cycle lost */
    CHECK(v.sync_src == 1 && v.freq_mhz > 49980 && v.freq_mhz < 50020);
}

static void test_distorted(void)
{
    for (int ph = 0; ph < 360; ph += 90) {
        scenario_t s = nominal();
        for (int p = 0; p < 3; p++) s.v_rms[p] = 150;
        s.h3 = 1.0;
        s.h5 = 0;
        s.phase0_deg = ph;
        result_t r = run(&s, 2.0, 1);
        printf("3rd harmonic 100 %%, phase %d: agg err %.3f %%, freq err %.4f Hz, n %u\n", ph,
               r.max_agg_err * 100, r.max_freq_err, r.last.n);
        CHECK(r.max_agg_err < 0.01);
        CHECK(r.max_freq_err < 0.05);
        CHECK(r.last.n >= 398 && r.last.n <= 402);
    }
}

static void test_no_mains(void)
{
    scenario_t s = nominal();
    for (int p = 0; p < 3; p++) s.v_rms[p] = s.i_rms[p] = 0;
    result_t r = run(&s, 1.0, 0);
    printf("no mains: n %u, cycles %u, sync %d, freq %lu\n", r.last.n, r.last.cycles,
           r.last.sync_src, (unsigned long)r.last.freq_mhz);
    CHECK(r.last.n == 400 && r.last.cycles == 10);   /* fixed 40-scan windows */
    CHECK(r.last.sync_src == -1 && r.last.freq_mhz == 0);
    CHECK(abs(r.last.value[MTR_VIN] - 22000) <= 220);
}

static void test_full_scale(void)
{
    meter_init();
    uint16_t half[20 * MTR_SCAN_LEN];
    for (uint32_t k = 0; k < 2000;) {
        for (int j = 0; j < 20; j++, k++) {
            for (int i = 0; i < MTR_SCAN_LEN; i++) half[j * MTR_SCAN_LEN + i] = (k & 1) ? 4095 : 0;
            half[j * MTR_SCAN_LEN + MTR_IDX_VREF] = 1504;
        }
        meter_feed(half, 20);
    }
    meter_window_t w;
    meter_values_t v;
    CHECK(meter_snapshot(&w));
    meter_compute(&w, VREFINT_CAL, unity, &v);
    /* 2047.5 codes at VDDA 3.0*1654/1504 = 3.2992 V -> 1.64959 V -> x300 = 494.88 V */
    printf("full-scale square: va %ld mV, pin %lu uV\n", (long)v.value[MTR_VA], (unsigned long)v.pin_uv[MTR_VA]);
    CHECK(labs(v.value[MTR_VA] - 494877) < 500);
    /* synthetic max: 500 scans of 4095 */
    meter_window_t m = { 0 };
    m.n = 500;
    m.cycles = 10;
    for (int i = 0; i < MTR_SCAN_LEN; i++) {
        m.sum[i] = 500u * 4095u / 2u;
        m.sumsq[i] = 500ull * 4095u * 4095u / 2u;
    }
    m.sum[MTR_IDX_VREF] = 500u * 1654u;
    meter_compute(&m, VREFINT_CAL, unity, &v);
    CHECK(v.vdda_mv == 3000);
    CHECK(labs((long)v.pin_uv[MTR_VA] - 1500000) < 1000);   /* 2047.5 codes at 3.0 V */
}

static void test_calibration(void)
{
    cfg_cal_t c = { 0 };

    CHECK(meter_cal_two_point(100000, 101000, 250000, 251500, &c) == MTR_CAL_OK);
    CHECK(c.gain_ppm == 1003333 && c.offset == 667);
    /* 200.000 V read -> 200000 * 1.003333 + 667 = 200666.6 + 667 -> 201334 */
    CHECK(meter_apply_cal(200000, &c, 1) == 201334);
    /* points may be given in either order */
    cfg_cal_t c2 = { 0 };
    CHECK(meter_cal_two_point(250000, 251500, 100000, 101000, &c2) == MTR_CAL_OK);
    CHECK(c2.gain_ppm == c.gain_ppm && c2.offset == 667);

    CHECK(meter_cal_two_point(2000, 1950, 20000, 19800, &c) == MTR_CAL_OK);
    CHECK(c.gain_ppm == 991667 && c.offset == -33);
    /* RMS readings clamp at zero, DC readings do not */
    CHECK(meter_apply_cal(10, &c, 1) == 0);
    CHECK(meter_apply_cal(10, &c, 0) == -23);
    /* errors leave the output unchanged */
    cfg_cal_t keep = c;
    CHECK(meter_cal_two_point(100000, 100000, 100050, 200000, &c) == MTR_CAL_TOO_CLOSE);
    CHECK(meter_cal_two_point(100000, 100000, 200000, 400000, &c) == MTR_CAL_RANGE);  /* gain 3 */
    CHECK(meter_cal_two_point(100000, 250000, 200000, 350000, &c) == MTR_CAL_RANGE);  /* offset 150 V */
    CHECK(memcmp(&c, &keep, sizeof c) == 0);
    /* one point: 230.000 read, 232.300 true -> gain 1.01 */
    CHECK(meter_cal_one_point(230000, 232300, &c) == MTR_CAL_OK);
    CHECK(c.gain_ppm == 1010000 && c.offset == 0);
    CHECK(meter_cal_one_point(50, 100, &c) == MTR_CAL_TOO_CLOSE);
    CHECK(meter_cal_one_point(100000, 300000, &c) == MTR_CAL_RANGE);

    /* full chain: a 2 % gain on ia */
    scenario_t s = nominal();
    s.h3 = s.h5 = 0;
    cfg_cal_t cal[MTR_CHANNELS];
    memcpy(cal, unity, sizeof cal);
    cal[MTR_IA].gain_ppm = 1020000;
    meter_init();
    uint16_t half[20 * MTR_SCAN_LEN];
    for (uint32_t k = 0; k < 2000;) {
        for (int j = 0; j < 20; j++, k++) make_scan(&s, k, half + j * MTR_SCAN_LEN);
        meter_feed(half, 20);
    }
    meter_window_t w;
    meter_values_t v;
    CHECK(meter_snapshot(&w));
    meter_compute(&w, VREFINT_CAL, cal, &v);
    CHECK(abs(v.value[MTR_IA] - (int32_t)meter_div_round((int64_t)v.raw[MTR_IA] * 102, 100)) <= 1);
    CHECK(v.value[MTR_VA] == v.raw[MTR_VA]);
}

static void test_parse_format(void)
{
    int32_t v;
    char b[24];
    CHECK(meter_parse_milli("230", &v) == 0 && v == 230000);
    CHECK(meter_parse_milli("230.5", &v) == 0 && v == 230500);
    CHECK(meter_parse_milli("-0.25", &v) == 0 && v == -250);
    CHECK(meter_parse_milli("19.805", &v) == 0 && v == 19805);
    CHECK(meter_parse_milli(".5", &v) == 0 && v == 500);
    CHECK(meter_parse_milli("1.2345", &v) != 0);   /* more than 3 decimals */
    CHECK(meter_parse_milli("", &v) != 0);
    CHECK(meter_parse_milli("-", &v) != 0);
    CHECK(meter_parse_milli("12a", &v) != 0);
    CHECK(meter_parse_milli("99999999", &v) != 0);
    CHECK(strcmp(meter_fmt_milli(230012, b, sizeof b), "230.012") == 0);
    CHECK(strcmp(meter_fmt_milli(-33, b, sizeof b), "-0.033") == 0);
    CHECK(strcmp(meter_fmt_milli(0, b, sizeof b), "0.000") == 0);
}

static void test_snapshot_empty(void)
{
    meter_init();
    meter_window_t w;
    CHECK(meter_snapshot(&w) == 0);
    CHECK(meter_snapshot_cycle(&w) == 0);
    CHECK(meter_scans_total() == 0);
}

int main(void)
{
    for (int i = 0; i < MTR_CHANNELS; i++) unity[i].gain_ppm = 1000000;
    test_helpers();
    test_parse_format();
    test_snapshot_empty();
    test_nominal();
    test_frequency_sweep();
    test_vdda();
    test_phase_loss();
    test_distorted();
    test_no_mains();
    test_full_scale();
    test_calibration();
    return CHECK_DONE();
}
