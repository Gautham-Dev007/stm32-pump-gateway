#include <string.h>

#include "check.h"
#include "config.h"
#include "eeprom.h"
#include "fake_eeprom.h"
#include "modbus.h"
#include "modbus_map.h"
#include "motor.h"

static mb_slave_t slave = { .addr = 7, .map = &mbmap };

static size_t ask(const uint8_t *req, size_t n, uint8_t *rsp) { return mb_slave_process(&slave, req, n, rsp); }

static int rd(uint8_t fc, uint16_t a, uint16_t n, mb_resp_t *r, uint8_t *rsp)
{
    uint8_t req[16];
    size_t l = mb_build_read(req, 7, fc, a, n);
    size_t rl = ask(req, l, rsp);
    return mb_check_response(req, l, rsp, rl, r);
}

int main(void)
{
    fe_reset();
    ee_init(&fe_bus);
    cfg_defaults(&g_cfg);
    mbmap_inputs_t in;
    memset(&in, 0, sizeof in);
    in.vll_mv[0] = 415432; in.vll_mv[1] = 414999; in.vll_mv[2] = 416001;
    in.vph_mv[0] = 239912;
    in.i_ma[0] = 8004; in.i_ma[1] = 7996; in.i_ma[2] = 80000000;   /* last one saturates */
    in.freq_mhz = 49998;
    in.ain_mv[0] = 499; in.ain_mv[2] = 1499;
    in.vbat_mv = 2999; in.vin_mv = 21995;
    in.motor.state = MS_RUNNING; in.motor.cause = MT_NONE; in.motor.thermal_permille = 152;
    in.motor.starts_last_hour = 2; in.motor.restart_wait_ms = 1;
    in.motor.relays = MOTOR_RLY_MAIN | MOTOR_RLY_DELTA; in.motor.have_data = 1;
    in.uptime_s = 0x12345678u;
    mbmap_update(&in);

    uint8_t rsp[MB_MAX_ADU];
    mb_resp_t r;
    CHECK(rd(MB_FC_READ_INPUT, 0, 23, &r, rsp) == MB_OK);
    CHECK(mb_resp_reg(&r, 0) == 4154 && mb_resp_reg(&r, 1) == 4150 && mb_resp_reg(&r, 2) == 4160);   /* 0.1 V */
    CHECK(mb_resp_reg(&r, 3) == 800 && mb_resp_reg(&r, 4) == 800 && mb_resp_reg(&r, 5) == 65535);     /* 0.01 A, saturated */
    CHECK(mb_resp_reg(&r, 6) == 5000);                                                               /* 49.998 Hz */
    CHECK(mb_resp_reg(&r, 7) == 2399 && mb_resp_reg(&r, 10) == 499 && mb_resp_reg(&r, 12) == 1499);
    CHECK(mb_resp_reg(&r, 13) == 300 && mb_resp_reg(&r, 14) == 2200);                                  /* 10 mV */
    CHECK(mb_resp_reg(&r, 15) == MS_RUNNING && mb_resp_reg(&r, 17) == 152 && mb_resp_reg(&r, 18) == 2);
    CHECK(mb_resp_reg(&r, 19) == 1 && mb_resp_reg(&r, 20) == 0x1234 && mb_resp_reg(&r, 21) == 0x5678);
    CHECK(mb_resp_reg(&r, 22) == 0x0090);
    CHECK(rd(MB_FC_READ_INPUT, 22, 2, &r, rsp) == MB_E_EXCEPTION && r.exception == MB_EX_ILLEGAL_ADDRESS);

    /* discrete inputs and coils */
    CHECK(rd(MB_FC_READ_DISCRETE, 0, 7, &r, rsp) == MB_OK);
    {
        const int want[7] = { 1, 0, 1, 1, 0, 0, 1 };
        for (int i = 0; i < 7; i++) CHECK(mb_resp_bit(&r, i) == want[i]);
    }
    CHECK(rd(MB_FC_READ_DISCRETE, 0, 8, &r, rsp) == MB_E_EXCEPTION);
    CHECK(rd(MB_FC_READ_COILS, 0, 3, &r, rsp) == MB_OK && mb_resp_bit(&r, 0) == 1 && mb_resp_bit(&r, 1) == 0);

    /* holding registers = settings */
    CHECK(rd(MB_FC_READ_HOLDING, 0, 13, &r, rsp) == MB_OK);
    CHECK(mb_resp_reg(&r, 0) == g_cfg.overload_a10 && mb_resp_reg(&r, 1) == g_cfg.over_voltage_v
          && mb_resp_reg(&r, 6) == g_cfg.restart_delay_s && mb_resp_reg(&r, 7) == g_cfg.trip_class
          && mb_resp_reg(&r, 12) == g_cfg.max_starts_per_hour);
    uint8_t req[40];
    size_t n = mb_build_write_regs(req, 7, 0, 2, (const uint16_t[]){ 85, 440 });
    size_t rl = ask(req, n, rsp);
    CHECK(mb_check_response(req, n, rsp, rl, &r) == MB_OK && g_cfg.overload_a10 == 85 && g_cfg.over_voltage_v == 440);
    /* a value out of range: exception 3, and nothing in the request is applied */
    uint16_t flc = g_cfg.overload_a10;
    n = mb_build_write_regs(req, 7, 0, 2, (const uint16_t[]){ 90, 9999 });   /* motor.ov max is 600 */
    rl = ask(req, n, rsp);
    CHECK(mb_check_response(req, n, rsp, rl, &r) == MB_E_EXCEPTION && r.exception == MB_EX_ILLEGAL_VALUE);
    CHECK(g_cfg.overload_a10 == flc && g_cfg.over_voltage_v == 440);
    n = mb_build_write_single(req, 7, MB_FC_WRITE_REG, 13, 1);
    rl = ask(req, n, rsp);
    CHECK(mb_check_response(req, n, rsp, rl, &r) == MB_E_EXCEPTION && r.exception == MB_EX_ILLEGAL_ADDRESS);

    /* coil 2 saves the settings to the EEPROM */
    int before = fe_pages;
    fe_wp = 1;
    n = mb_build_write_single(req, 7, MB_FC_WRITE_COIL, 2, 1);
    rl = ask(req, n, rsp);
    CHECK(mb_check_response(req, n, rsp, rl, &r) == MB_OK && fe_pages > before);
    /* a failing EEPROM (write protect stuck) reports a slave failure */
    fe_stuck_wp = 1;
    rl = ask(req, n, rsp);
    CHECK(mb_check_response(req, n, rsp, rl, &r) == MB_E_EXCEPTION && r.exception == MB_EX_SLAVE_FAILURE);
    fe_stuck_wp = 0;

    /* motor commands: start is refused without data / during the restart delay -> exception 4 */
    motor_init(1000, NULL, 0);
    in.now_ms = 1000;
    mbmap_update(&in);
    n = mb_build_write_single(req, 7, MB_FC_WRITE_COIL, 0, 1);
    rl = ask(req, n, rsp);
    CHECK(mb_check_response(req, n, rsp, rl, &r) == MB_E_EXCEPTION && r.exception == MB_EX_SLAVE_FAILURE);
    motor_meas_t m = { .vll_mv = { 415000, 415000, 415000 }, .i_ma = { 0, 0, 0 }, .freq_mhz = 50000 };
    g_cfg.restart_delay_s = 0;
    motor_tick(1200, &m);
    in.now_ms = 1200;
    mbmap_update(&in);
    rl = ask(req, n, rsp);
    CHECK(mb_check_response(req, n, rsp, rl, &r) == MB_OK && motor_relays() == MOTOR_RLY_MAIN);
    n = mb_build_write_single(req, 7, MB_FC_WRITE_COIL, 0, 0);
    rl = ask(req, n, rsp);
    CHECK(mb_check_response(req, n, rsp, rl, &r) == MB_OK && motor_relays() == 0);
    n = mb_build_write_single(req, 7, MB_FC_WRITE_COIL, 1, 1);   /* reset while idle: refused */
    rl = ask(req, n, rsp);
    CHECK(mb_check_response(req, n, rsp, rl, &r) == MB_E_EXCEPTION);
    return CHECK_DONE();
}
