#include "modbus_map.h"

#include <stdio.h>
#include <stdlib.h>

#include "config.h"

static mbmap_inputs_t in;

void mbmap_update(const mbmap_inputs_t *v) { in = *v; }

static uint16_t sat(int64_t v)
{
    return v < 0 ? 0 : v > 65535 ? 65535 : (uint16_t)v;
}
/* milli-units -> 16-bit register with the given divisor (rounded) */
static uint16_t scaled(int32_t milli, int32_t div) { return sat(((int64_t)milli + div / 2) / div); }

static uint16_t input_reg(unsigned a)
{
    switch (a) {
    case 0: case 1: case 2: return scaled(in.vll_mv[a], 100);          /* 0.1 V */
    case 3: case 4: case 5: return scaled(in.i_ma[a - 3], 10);         /* 0.01 A */
    case 6: return scaled((int32_t)in.freq_mhz, 10);                   /* 0.01 Hz */
    case 7: case 8: case 9: return scaled(in.vph_mv[a - 7], 100);      /* 0.1 V */
    case 10: case 11: case 12: return sat(in.ain_mv[a - 10]);          /* mV */
    case 13: return scaled(in.vbat_mv, 10);                            /* 10 mV */
    case 14: return scaled(in.vin_mv, 10);                             /* 10 mV */
    case 15: return (uint16_t)in.motor.state;
    case 16: return (uint16_t)in.motor.cause;
    case 17: return in.motor.thermal_permille;
    case 18: return in.motor.starts_last_hour;
    case 19: return sat((in.motor.restart_wait_ms + 999u) / 1000u);
    case 20: return (uint16_t)(in.uptime_s >> 16);
    case 21: return (uint16_t)in.uptime_s;
    case 22: return 0x0090;   /* firmware 0.9.0 as BCD nibbles */
    default: return 0;
    }
}

static const char *const hold_keys[MBMAP_N_HOLDING] = {
    "motor.flc", "motor.ov", "motor.uv", "motor.imbalance", "motor.dryrun", "motor.sd_time", "motor.restart",
    "motor.class", "motor.auto", "motor.starter", "motor.dry_delay", "motor.iimbalance", "motor.max_starts",
};

static int bit_get(unsigned tbl_coils, unsigned a)
{
    motor_status_t *m = &in.motor;
    if (tbl_coils) {
        return a == 0 ? (m->state == MS_STARTING || m->state == MS_RUNNING) : 0;
    }
    switch (a) {
    case 0: return m->relays & MOTOR_RLY_MAIN ? 1 : 0;
    case 1: return m->relays & MOTOR_RLY_STAR ? 1 : 0;
    case 2: return m->relays & MOTOR_RLY_DELTA ? 1 : 0;
    case 3: return m->state == MS_RUNNING;
    case 4: return m->state == MS_TRIPPED;
    case 5: return m->state == MS_LOCKOUT;
    case 6: return m->have_data;
    default: return 0;
    }
}

static int read_bits(void *ctx, mb_table_t t, uint16_t addr, uint16_t n, uint8_t *bits)
{
    (void)ctx;
    unsigned max = t == MB_TBL_COILS ? MBMAP_N_COILS : MBMAP_N_DISCRETE;
    if ((unsigned)addr + n > max) return MB_EX_ILLEGAL_ADDRESS;
    for (uint16_t i = 0; i < n; i++) {
        if (bit_get(t == MB_TBL_COILS, (unsigned)addr + i)) bits[i / 8u] |= (uint8_t)(1u << (i % 8u));
    }
    return 0;
}

static int read_regs(void *ctx, mb_table_t t, uint16_t addr, uint16_t n, uint16_t *vals)
{
    (void)ctx;
    if (t == MB_TBL_INPUT) {
        if ((unsigned)addr + n > MBMAP_N_INPUT) return MB_EX_ILLEGAL_ADDRESS;
        for (uint16_t i = 0; i < n; i++) vals[i] = input_reg((unsigned)addr + i);
        return 0;
    }
    if ((unsigned)addr + n > MBMAP_N_HOLDING) return MB_EX_ILLEGAL_ADDRESS;
    for (uint16_t i = 0; i < n; i++) {
        char buf[16];
        if (cfg_get(hold_keys[addr + i], buf, sizeof buf) != 0) return MB_EX_SLAVE_FAILURE;
        vals[i] = (uint16_t)strtoul(buf, NULL, 10);
    }
    return 0;
}

static int write_bits(void *ctx, uint16_t addr, uint16_t n, const uint8_t *bits)
{
    (void)ctx;
    if ((unsigned)addr + n > MBMAP_N_COILS) return MB_EX_ILLEGAL_ADDRESS;
    int ex = 0;
    for (uint16_t i = 0; i < n; i++) {
        int v = (bits[i / 8u] >> (i % 8u)) & 1;
        switch (addr + i) {
        case 0:
            if (v) { if (motor_start(in.now_ms) != MR_OK) ex = MB_EX_SLAVE_FAILURE; }
            else motor_stop(in.now_ms);
            break;
        case 1:
            if (v && motor_reset(in.now_ms) != MR_OK) ex = MB_EX_SLAVE_FAILURE;
            break;
        case 2:
            if (v && cfg_save() != 0) ex = MB_EX_SLAVE_FAILURE;
            break;
        default:
            break;
        }
    }
    return ex;
}

static int write_regs(void *ctx, uint16_t addr, uint16_t n, const uint16_t *vals)
{
    (void)ctx;
    if ((unsigned)addr + n > MBMAP_N_HOLDING) return MB_EX_ILLEGAL_ADDRESS;

    cfg_t saved = g_cfg;
    for (uint16_t i = 0; i < n; i++) {
        char v[8], err[48];
        snprintf(v, sizeof v, "%u", (unsigned)vals[i]);
        if (cfg_set(hold_keys[addr + i], v, err, sizeof err) != 0) {
            g_cfg = saved;
            return MB_EX_ILLEGAL_VALUE;
        }
    }
    return 0;
}

const mb_map_t mbmap = { read_bits, read_regs, write_bits, write_regs };
