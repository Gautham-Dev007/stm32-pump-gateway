#ifndef METER_H
#define METER_H

#include <stdint.h>

#include "config.h"

/* DMA buffer order (ascending ADC channel number). */
enum {
    MTR_IDX_VA = 0,    /* IN0  PA0  V_L1 */
    MTR_IDX_VB,        /* IN1  PA1  V_L2 */
    MTR_IDX_VC,        /* IN4  PA4  V_L3 */
    MTR_IDX_IA,        /* IN5  PA5  I_L1 */
    MTR_IDX_IB,        /* IN6  PA6  I_L2 */
    MTR_IDX_IC,        /* IN7  PA7  I_L3 */
    MTR_IDX_AI1,       /* IN8  PB0  AIN1 */
    MTR_IDX_AI2,       /* IN9  PB1  AIN2 */
    MTR_IDX_AI3,       /* IN10 PB2  AIN3 */
    MTR_IDX_VBAT,      /* IN11 PB10 VBATT_SENSE */
    MTR_IDX_VREF,      /* IN13 internal VREFINT */
    MTR_IDX_VIN,       /* IN15 PB11 VIN_SENSE */
    MTR_SCAN_LEN       /* 12 conversions per trigger */
};

/* Measurement channels, in the calibration order of cfg_t.cal[] (config.h). */
typedef enum {
    MTR_VA = 0, MTR_VB, MTR_VC, MTR_IA, MTR_IB, MTR_IC,
    MTR_AI1, MTR_AI2, MTR_AI3, MTR_VBAT, MTR_VIN,
    MTR_CHANNELS
} meter_ch_t;

#define MTR_FS_HZ        2000u   /* scans per second (TIM6 update rate) */
#define MTR_AGG_CYCLES   10u     /* cycles per aggregate window */
#define MTR_ADC_FULL     4095u   /* 12-bit */
#define MTR_VREFINT_CAL_MV 3000u /* VREFINT_CAL is measured with VDDA = 3.0 V (RM0444) */

extern const uint8_t meter_scan_index[MTR_CHANNELS];
extern const char *const meter_ch_name[MTR_CHANNELS];   /* "va", ..., same as the cal.* keys */
extern const char *const meter_ch_unit[MTR_CHANNELS];   /* "V" or "A" */

/* Raw sums over a window, straight from the ADC codes. */
typedef struct {
    uint32_t sum[MTR_SCAN_LEN];
    uint64_t sumsq[MTR_SCAN_LEN];
    int32_t dsum[3];     /* line-to-line: sums of (L1-L2), (L2-L3), (L3-L1) codes */
    uint64_t dsumsq[3];
    uint16_t n;          /* scans */
    uint8_t cycles;      /* cycles in the window (1 for a cycle window) */
    uint8_t synced;      /* how many of them ended on a zero crossing */
    int8_t sync_src;     /* phase used for the last crossing: 0..2 = L1..L3, -1 = none */
    uint32_t period_q8;  /* crossing-to-crossing time in scans, Q24.8 (0 if not all synced) */
    uint32_t seq;        /* window number since meter_init */
} meter_window_t;

/* Engineering values computed from a window. */
typedef struct meter_values_s {
    int32_t value[MTR_CHANNELS];   /* calibrated, milli-units (mV, mA): RMS for V/I, mean else */
    int32_t raw[MTR_CHANNELS];     /* same without calibration (gain 1, offset 0) */
    uint32_t pin_uv[MTR_CHANNELS]; /* at the ADC pin, uV (AC RMS for V/I, mean else) */
    int32_t vll[3];
    uint32_t vdda_mv;              /* from VREFINT; 0 if VREFINT reads 0 */
    uint32_t freq_mhz;             /* line frequency, milli-Hz; 0 if not every cycle synced */
    uint16_t n;
    uint8_t cycles;
    int8_t sync_src;
} meter_values_t;

/* ---- interrupt side ---- */
void meter_init(void);
/* Feeds `count` scans of MTR_SCAN_LEN codes each (one DMA half buffer). */
void meter_feed(const uint16_t *scans, unsigned count);

/* ---- main-loop side ---- */

int meter_snapshot(meter_window_t *out);
int meter_snapshot_cycle(meter_window_t *out);
uint32_t meter_scans_total(void);

void meter_compute(const meter_window_t *w, uint16_t vrefint_cal, const cfg_cal_t cal[MTR_CHANNELS],
                   meter_values_t *out);

/* Calibration maths (values in milli-units; r = uncalibrated reading, t = true value). */
#define MTR_CAL_OK         0
#define MTR_CAL_TOO_CLOSE  1   /* the two readings are too close to give a gain */
#define MTR_CAL_RANGE      2   /* result outside the cal.* key limits */
int meter_cal_two_point(int32_t r1, int32_t t1, int32_t r2, int32_t t2, cfg_cal_t *out);
int meter_cal_one_point(int32_t r, int32_t t, cfg_cal_t *out);   /* gain only, offset 0 */
int32_t meter_apply_cal(int32_t raw, const cfg_cal_t *cal, int clamp_zero);

int meter_parse_milli(const char *s, int32_t *out);
/* Formats milli-units as "-12.345". Returns buf. */
char *meter_fmt_milli(int64_t v, char *buf, unsigned len);

/* Helpers, exposed for tests. */
uint32_t meter_isqrt64(uint64_t x);
int64_t meter_div_round(int64_t num, int64_t den);

#endif
