#include "meter.h"

#include <stdio.h>
#include <string.h>

/* Compiler barrier for the publish/snapshot sequence counter (single core: no CPU barrier). */
#define BARRIER() __asm volatile("" ::: "memory")

const uint8_t meter_scan_index[MTR_CHANNELS] = {
    MTR_IDX_VA, MTR_IDX_VB, MTR_IDX_VC, MTR_IDX_IA, MTR_IDX_IB, MTR_IDX_IC,
    MTR_IDX_AI1, MTR_IDX_AI2, MTR_IDX_AI3, MTR_IDX_VBAT, MTR_IDX_VIN,
};
const char *const meter_ch_name[MTR_CHANNELS] = {
    "va", "vb", "vc", "ia", "ib", "ic", "ai1", "ai2", "ai3", "vbat", "vin",
};
const char *const meter_ch_unit[MTR_CHANNELS] = {
    "V", "V", "V", "A", "A", "A", "V", "V", "V", "V", "V",
};

static const uint16_t scale_per_volt[MTR_CHANNELS] = { 300, 300, 300, 50, 50, 50, 1, 1, 1, 2, 11 };

/* Cycle window limits, in scans at 2 kHz. */
#define N_MIN  (MTR_FS_HZ / 70u)  /* 28: crossings closer than this (> 70 Hz) are ignored */
#define N_MAX  (MTR_FS_HZ / 40u)  /* 50: no crossing for this long (< 40 Hz): end, unsynced */
#define N_NOM  (MTR_FS_HZ / 50u)  /* 40: fixed window when no phase can be used for sync */

#define AMP_MIN 200u
#define HYST_MIN 8u

#define FILT_LEN 16u

static struct {
    meter_window_t cyc, agg;
    uint16_t vmin[3], vmax[3];     /* raw codes this cycle (swing -> sync source choice) */
    uint32_t fmin[3], fmax[3];     /* filtered (x FILT_LEN) this cycle (swing -> hysteresis) */
    uint16_t amp[3];
    uint32_t mid[3];               /* mid level x FILT_LEN */
    uint16_t ring[3][FILT_LEN];
    uint32_t fsum[3];              /* moving sum = filtered value x FILT_LEN */
    uint8_t ri, fill;
    int8_t src;
    uint8_t armed;
    uint32_t hyst;                 /* x FILT_LEN */
    uint32_t yprev;
    uint32_t k;            /* scans fed so far: index of the current scan */
    uint32_t cross_k;      /* last crossing: between scans cross_k and cross_k + 1 ... */
    uint16_t cross_f;      /* ... at fraction cross_f / 256 */
    uint8_t cross_valid;   /* the current cycle started at a crossing of the current source */
    uint32_t agg_k;
    uint16_t agg_f;
    uint8_t agg_period_ok;
    uint32_t cyc_seq, agg_seq;
} st;

static volatile uint32_t pub_seq;
static meter_window_t pub_cyc, pub_agg;
static volatile uint8_t have_cyc, have_agg;
static volatile uint32_t scans_total;

uint32_t meter_isqrt64(uint64_t x)
{
    uint64_t r = 0, bit = (uint64_t)1 << 62;
    while (bit > x) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)r;
}

int64_t meter_div_round(int64_t num, int64_t den)
{
    if (den == 0) {
        return 0;
    }
    if (den < 0) {
        num = -num;
        den = -den;
    }
    return num >= 0 ? (num + den / 2) / den : -((-num + den / 2) / den);
}

static void reset_minmax(void)
{
    for (int p = 0; p < 3; p++) {
        st.vmin[p] = 0xFFFF;
        st.vmax[p] = 0;
        st.fmin[p] = UINT32_MAX;
        st.fmax[p] = 0;
    }
}

void meter_init(void)
{
    memset(&st, 0, sizeof st);
    st.src = -1;
    reset_minmax();
    pub_seq = 0;
    have_cyc = have_agg = 0;
    scans_total = 0;
}

static void publish(int with_agg)
{
    pub_seq++;            /* odd: update in progress */
    BARRIER();
    pub_cyc = st.cyc;
    have_cyc = 1;
    if (with_agg) {
        pub_agg = st.agg;
        have_agg = 1;
    }
    BARRIER();
    pub_seq++;
}

static uint32_t span_q8(uint32_t k0, uint16_t f0, uint32_t k1, uint16_t f1)
{
    return ((k1 - k0) << 8) + f1 - f0;   /* modular in k; f1 - f0 in [-256, 256] */
}

static void close_cycle(int synced, uint16_t f)
{
    meter_window_t *c = &st.cyc;
    c->cycles = 1;
    c->synced = synced ? 1 : 0;
    c->sync_src = synced ? st.src : -1;
    c->period_q8 = (synced && st.cross_valid) ? span_q8(st.cross_k, st.cross_f, st.k - 1u, f) : 0;
    c->seq = ++st.cyc_seq;

    meter_window_t *a = &st.agg;
    if (a->cycles == 0) {
        st.agg_period_ok = st.cross_valid;
        st.agg_k = st.cross_k;
        st.agg_f = st.cross_f;
    }
    for (int i = 0; i < MTR_SCAN_LEN; i++) {
        a->sum[i] += c->sum[i];
        a->sumsq[i] += c->sumsq[i];
    }
    for (int p = 0; p < 3; p++) {
        a->dsum[p] += c->dsum[p];
        a->dsumsq[p] += c->dsumsq[p];
    }
    a->n = (uint16_t)(a->n + c->n);
    a->cycles++;
    a->synced = (uint8_t)(a->synced + c->synced);
    a->sync_src = c->sync_src;
    if (!synced) {
        st.agg_period_ok = 0;
    }
    if (a->cycles >= MTR_AGG_CYCLES) {
        a->period_q8 = st.agg_period_ok ? span_q8(st.agg_k, st.agg_f, st.k - 1u, f) : 0;
        a->seq = ++st.agg_seq;
        publish(1);
        memset(a, 0, sizeof *a);
    } else {
        publish(0);
    }

    /* The next cycle starts at this crossing. */
    st.cross_valid = synced ? 1 : 0;
    st.cross_k = st.k - 1u;
    st.cross_f = f;

    /* Sync parameters for the next cycle, from this one: mid level (bias) and swing. */
    uint32_t fpp[3];
    for (int p = 0; p < 3; p++) {
        st.mid[p] = c->n ? (uint32_t)(((uint64_t)c->sum[p] * FILT_LEN) / c->n) : 0;
        st.amp[p] = st.vmax[p] >= st.vmin[p] ? (uint16_t)(st.vmax[p] - st.vmin[p]) : 0;
        fpp[p] = st.fmax[p] >= st.fmin[p] ? st.fmax[p] - st.fmin[p] : (uint32_t)st.amp[p] * FILT_LEN;
    }
    reset_minmax();
    int8_t src = st.src;
    if (src < 0 || st.amp[src] < AMP_MIN) {
        src = -1;
        for (int p = 0; p < 3; p++) {
            if (st.amp[p] >= AMP_MIN) {
                src = (int8_t)p;
                break;
            }
        }
    }
    if (src != st.src) {
        st.src = src;
        st.armed = 0;
        st.cross_valid = 0;   /* a period across two different phases means nothing */
    }
    if (src >= 0) {
        uint32_t h = fpp[src] / 8u;
        st.hyst = h > HYST_MIN * FILT_LEN ? h : HYST_MIN * FILT_LEN;
    }
    memset(c, 0, sizeof *c);
}

static void feed_scan(const uint16_t *s)
{
    int end = 0, synced = 0;
    uint16_t f = 0;
    /* Moving average of the three line voltages (MTR_IDX_VA..VC are buffer positions 0..2). */
    for (int p = 0; p < 3; p++) {
        st.fsum[p] = st.fsum[p] + s[p] - st.ring[p][st.ri];
        st.ring[p][st.ri] = s[p];
    }
    st.ri = (uint8_t)((st.ri + 1u) % FILT_LEN);
    if (st.fill < FILT_LEN) {
        st.fill++;
    }
    if (st.src >= 0 && st.fill == FILT_LEN) {
        uint32_t x = st.fsum[st.src];
        uint32_t mid = st.mid[st.src];
        if (x + st.hyst < mid) {
            st.armed = 1;
        } else if (st.armed && x >= mid) {
            st.armed = 0;
            if (st.cyc.n >= N_MIN) {
                end = synced = 1;
                /* Linear interpolation between the previous scan (below mid) and this one. */
                int32_t num = (int32_t)mid - (int32_t)st.yprev;
                int32_t den = (int32_t)x - (int32_t)st.yprev;
                int32_t q = den > 0 ? (int32_t)(((int64_t)num * 256) / den) : 256;
                f = (uint16_t)(q < 0 ? 0 : q > 256 ? 256 : q);
            }
        }
    }
    if (!end && st.cyc.n >= (st.src >= 0 ? N_MAX : N_NOM)) {
        end = 1;
        f = 256;   /* window boundary falls exactly on this scan */
    }
    if (end) {
        close_cycle(synced, f);
    }
    meter_window_t *c = &st.cyc;
    for (int i = 0; i < MTR_SCAN_LEN; i++) {
        uint32_t x = s[i];
        c->sum[i] += x;
        c->sumsq[i] += x * x;
    }

    for (int p = 0; p < 3; p++) {
        int32_t d = (int32_t)s[p] - (int32_t)s[(p + 1) % 3];
        c->dsum[p] += d;
        c->dsumsq[p] += (uint32_t)(d * d);
    }
    for (int p = 0; p < 3; p++) {
        if (s[p] < st.vmin[p]) st.vmin[p] = s[p];
        if (s[p] > st.vmax[p]) st.vmax[p] = s[p];
        if (st.fill == FILT_LEN) {
            if (st.fsum[p] < st.fmin[p]) st.fmin[p] = st.fsum[p];
            if (st.fsum[p] > st.fmax[p]) st.fmax[p] = st.fsum[p];
        }
    }
    c->n++;
    if (st.src >= 0) {
        st.yprev = st.fsum[st.src];
    }
    st.k++;
}

void meter_feed(const uint16_t *scans, unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        feed_scan(scans + i * MTR_SCAN_LEN);
    }
    scans_total += count;
}

static int snapshot(meter_window_t *out, const meter_window_t *src, const volatile uint8_t *have)
{
    for (;;) {
        uint32_t s1 = pub_seq;
        BARRIER();
        if ((s1 & 1u) == 0) {
            int ok = *have;
            *out = *src;
            BARRIER();
            if (pub_seq == s1) {
                return ok;
            }
        }
    }
}

int meter_snapshot(meter_window_t *out) { return snapshot(out, &pub_agg, &have_agg); }
int meter_snapshot_cycle(meter_window_t *out) { return snapshot(out, &pub_cyc, &have_cyc); }
uint32_t meter_scans_total(void) { return scans_total; }

int32_t meter_apply_cal(int32_t raw, const cfg_cal_t *cal, int clamp_zero)
{
    int64_t v = meter_div_round((int64_t)raw * cal->gain_ppm, 1000000) + cal->offset;
    if (clamp_zero && v < 0) v = 0;
    if (v > INT32_MAX) v = INT32_MAX;
    if (v < INT32_MIN) v = INT32_MIN;
    return (int32_t)v;
}

void meter_compute(const meter_window_t *w, uint16_t vrefint_cal, const cfg_cal_t cal[MTR_CHANNELS],
                   meter_values_t *out)
{
    memset(out, 0, sizeof *out);
    out->n = w->n;
    out->cycles = w->cycles;
    out->sync_src = w->sync_src;
    if (w->n == 0) {
        return;
    }
    const int64_t n = w->n;

    int64_t vref_mcodes = meter_div_round((int64_t)w->sum[MTR_IDX_VREF] * 1000, n);
    out->vdda_mv = vref_mcodes > 0
        ? (uint32_t)meter_div_round((int64_t)MTR_VREFINT_CAL_MV * vrefint_cal * 1000, vref_mcodes) : 0;
    const int64_t vdda = out->vdda_mv ? out->vdda_mv : 3300;

    for (int ch = 0; ch < MTR_CHANNELS; ch++) {
        int idx = meter_scan_index[ch];
        int ac = ch <= MTR_IC;
        int64_t mcodes;
        if (ac) {
            uint64_t s = w->sum[idx];
            uint64_t q = (uint64_t)n * w->sumsq[idx];
            uint64_t var = q > s * s ? q - s * s : 0;
            mcodes = meter_div_round(meter_isqrt64(var * 1000000u), n);
        } else {
            mcodes = meter_div_round((int64_t)w->sum[idx] * 1000, n);
        }
        int64_t uv = meter_div_round(mcodes * vdda, MTR_ADC_FULL);
        out->pin_uv[ch] = (uint32_t)uv;
        out->raw[ch] = (int32_t)meter_div_round(uv * scale_per_volt[ch], 1000);
        out->value[ch] = meter_apply_cal(out->raw[ch], &cal[ch], ac);
    }
    for (int p = 0; p < 3; p++) {
        int q2 = (p + 1) % 3;
        uint64_t s = (uint64_t)(w->dsum[p] < 0 ? -(int64_t)w->dsum[p] : w->dsum[p]);
        uint64_t q = (uint64_t)n * w->dsumsq[p];
        uint64_t var = q > s * s ? q - s * s : 0;
        int64_t mcodes = meter_div_round(meter_isqrt64(var * 1000000u), n);
        int64_t uv = meter_div_round(mcodes * vdda, MTR_ADC_FULL);
        int32_t raw = (int32_t)meter_div_round(uv * scale_per_volt[MTR_VA], 1000);
        cfg_cal_t c = { (cal[p].gain_ppm + cal[q2].gain_ppm) / 2, (cal[p].offset + cal[q2].offset) / 2 };
        out->vll[p] = meter_apply_cal(raw, &c, 1);
    }
    out->freq_mhz = w->period_q8
        ? (uint32_t)meter_div_round((int64_t)MTR_FS_HZ * 1000 * 256 * w->cycles, w->period_q8) : 0;
}

#define GAIN_MIN 500000
#define GAIN_MAX 2000000
#define OFFSET_LIM 100000
#define MIN_SPAN 100   /* milli-units: readings closer than 0.1 V / 0.1 A give no usable gain */

static int check_range(const cfg_cal_t *c)
{
    return (c->gain_ppm < GAIN_MIN || c->gain_ppm > GAIN_MAX || c->offset < -OFFSET_LIM ||
            c->offset > OFFSET_LIM) ? MTR_CAL_RANGE : MTR_CAL_OK;
}

int meter_cal_two_point(int32_t r1, int32_t t1, int32_t r2, int32_t t2, cfg_cal_t *out)
{
    int64_t dr = (int64_t)r2 - r1, dt = (int64_t)t2 - t1;
    if (dr < MIN_SPAN && dr > -MIN_SPAN) {
        return MTR_CAL_TOO_CLOSE;
    }
    int64_t g = meter_div_round(dt * 1000000, dr);
    if (g < GAIN_MIN || g > GAIN_MAX) {
        return MTR_CAL_RANGE;
    }
    cfg_cal_t c = { .gain_ppm = (int32_t)g,
                    .offset = (int32_t)(t1 - meter_div_round((int64_t)r1 * g, 1000000)) };
    int rc = check_range(&c);
    if (rc == MTR_CAL_OK) {
        *out = c;
    }
    return rc;
}

int meter_cal_one_point(int32_t r, int32_t t, cfg_cal_t *out)
{
    if (r < MIN_SPAN && r > -MIN_SPAN) {
        return MTR_CAL_TOO_CLOSE;
    }
    int64_t g = meter_div_round((int64_t)t * 1000000, r);
    if (g < GAIN_MIN || g > GAIN_MAX) {
        return MTR_CAL_RANGE;
    }
    out->gain_ppm = (int32_t)g;
    out->offset = 0;
    return MTR_CAL_OK;
}

int meter_parse_milli(const char *s, int32_t *out)
{
    int neg = 0, digits = 0, decimals = 0;
    int64_t v = 0;
    if (*s == '-' || *s == '+') {
        neg = *s == '-';
        s++;
    }
    for (; *s >= '0' && *s <= '9'; s++, digits++) {
        v = v * 10 + (*s - '0');
        if (v > 2000000) return -1;
    }
    v *= 1000;
    if (*s == '.') {
        s++;
        int scale = 100;
        for (; *s >= '0' && *s <= '9'; s++, decimals++) {
            if (decimals == 3) return -1;
            v += (*s - '0') * scale;
            scale /= 10;
        }
    }
    if (*s != '\0' || digits + decimals == 0) return -1;
    *out = (int32_t)(neg ? -v : v);
    return 0;
}

char *meter_fmt_milli(int64_t v, char *buf, unsigned len)
{
    uint64_t a = v < 0 ? (uint64_t)(-v) : (uint64_t)v;
    snprintf(buf, len, "%s%lu.%03u", v < 0 ? "-" : "", (unsigned long)(a / 1000u), (unsigned)(a % 1000u));
    return buf;
}
