#include "modbus_hal.h"

#include <stdio.h>
#include <string.h>

#include "board.h"
#include "cli.h"
#include "config.h"
#include "log.h"
#include "meter.h"
#include "modbus.h"
#include "modbus_map.h"
#include "motor.h"
#include "motor_hal.h"
#include "sys.h"
#include "uart_io.h"

#define Q_LEN 256u   /* power of two */

static struct { uint8_t b; uint32_t t; } q[Q_LEN];
static volatile uint16_t q_head, q_tail;
static volatile uint8_t tx_active;
static uint32_t overruns;

static mb_rx_t rx;
static mb_slave_t slave;
static mb_master_t master;
static uint8_t role;
static uint32_t baud;
static uint8_t tx_wait_tc;

static void rx_hook(uint8_t b)
{
    if (tx_active) {
        return;   /* our own transmission echoed back */
    }
    uint16_t next = (uint16_t)((q_head + 1u) & (Q_LEN - 1u));
    if (next == q_tail) {
        overruns++;
        return;
    }
    q[q_head].b = b;
    q[q_head].t = sys_micros();
    q_head = next;
}

void modbus_hal_init(void)
{
    baud = g_cfg.modbus_baud;
    role = g_cfg.modbus_role;
    if (uio_reconfigure(UIO_RS485, baud, g_cfg.modbus_parity, g_cfg.modbus_stop_bits) != 0) {
        LOGE("modbus", "USART3 configuration failed");
        return;
    }
    mb_rx_init(&rx, baud);
    memset(&slave, 0, sizeof slave);
    slave.addr = g_cfg.modbus_addr;
    slave.map = &mbmap;
    mbm_init(&master, g_cfg.modbus_timeout_ms, g_cfg.modbus_retries);
    uio_set_rx_hook(UIO_RS485, rx_hook);
    LOGI("modbus", "RTU %s on RS-485, %lu baud, %s parity, %u stop, address %u, t3.5 %lu us",
         role ? "master" : "slave", (unsigned long)baud,
         g_cfg.modbus_parity == 1 ? "even" : g_cfg.modbus_parity == 2 ? "odd" : "no",
         (unsigned)g_cfg.modbus_stop_bits, (unsigned)slave.addr, (unsigned long)mb_t35_us(baud));
}

static void refresh_map(void)
{
    mbmap_inputs_t in;
    memset(&in, 0, sizeof in);
    const meter_values_t *v = motor_hal_values();
    if (v) {
        for (int p = 0; p < 3; p++) {
            in.vll_mv[p] = v->vll[p];
            in.vph_mv[p] = v->value[MTR_VA + p];
            in.i_ma[p] = v->value[MTR_IA + p];
            in.ain_mv[p] = v->value[MTR_AI1 + p];
        }
        in.freq_mhz = v->freq_mhz;
        in.vbat_mv = v->value[MTR_VBAT];
        in.vin_mv = v->value[MTR_VIN];
    }
    motor_status(&in.motor);
    in.now_ms = HAL_GetTick();
    in.uptime_s = in.now_ms / 1000u;
    mbmap_update(&in);
}

static void send(const uint8_t *f, uint16_t len)
{
    tx_active = 1;
    (void)uio_write(UIO_RS485, f, len);
    tx_wait_tc = 1;
}

static void handle_frame(const uint8_t *f, uint16_t len, uint32_t now_us)
{
    if (role == 0u) {
        uint8_t rsp[MB_MAX_ADU];
        refresh_map();
        size_t n = mb_slave_process(&slave, f, len, rsp);
        if (n) {
            send(rsp, (uint16_t)n);
        }
    } else {
        mbm_on_frame(&master, f, len, now_us);
    }
}

int modbus_hal_request(const uint8_t *frame, uint16_t len)
{
    if (role != 1u) {
        return MB_E_ARG;
    }
    return mbm_submit(&master, frame, len);
}

static void print_result(void)
{
    int result;
    mb_resp_t r;
    if (!mbm_take_result(&master, &result, &r)) {
        return;
    }
    if (result == MB_OK) {
        char line[160];
        int n = snprintf(line, sizeof line, "fc%u station %u @%u:", (unsigned)master.req[1], (unsigned)master.req[0],
                         (unsigned)((master.req[2] << 8) | master.req[3]));
        unsigned count = master.req[1] <= MB_FC_READ_INPUT ? r.qty : 0;
        for (unsigned i = 0; i < count && i < 16u && n < (int)sizeof line - 12; i++) {
            int v = master.req[1] <= MB_FC_READ_DISCRETE ? mb_resp_bit(&r, i) : mb_resp_reg(&r, i);
            n += snprintf(line + n, sizeof line - (size_t)n, " %d", v);
        }
        if (count > 16u) {
            (void)snprintf(line + n, sizeof line - (size_t)n, " ... (%u values)", count);
        } else if (count == 0u) {
            (void)snprintf(line + n, sizeof line - (size_t)n, " written");
        }
        LOGI("modbus", "ok %s", line);
    } else if (result == MB_E_EXCEPTION) {
        LOGW("modbus", "exception %u (%s) fc%u station %u", (unsigned)r.exception, mb_exception_str(r.exception),
             (unsigned)master.req[1], (unsigned)master.req[0]);
    } else {
        LOGW("modbus", "%s fc%u station %u", mb_result_str(result), (unsigned)master.req[1], (unsigned)master.req[0]);
    }
}

void modbus_hal_task(void)
{
    /* 1. bytes -> frames (each frame is judged at the time stamps of the bytes around it) */
    while (q_tail != q_head) {
        uint8_t b = q[q_tail].b;
        uint32_t t = q[q_tail].t;
        q_tail = (uint16_t)((q_tail + 1u) & (Q_LEN - 1u));
        const uint8_t *f;
        uint16_t len;
        if (mb_rx_poll(&rx, t, &f, &len)) {
            handle_frame(f, len, t);
            mb_rx_release(&rx);
        }
        mb_rx_byte(&rx, b, t);
    }
    uint32_t now = sys_micros();
    const uint8_t *f;
    uint16_t len;
    if (!tx_active && mb_rx_poll(&rx, now, &f, &len)) {
        handle_frame(f, len, now);
        mb_rx_release(&rx);
    }

    /* 2. master: transmit, and wait for the end of the transmission */
    if (role == 1u && mbm_pending_tx(&master, &f, &len) && !tx_active) {
        rx.len = 0;
        send(f, len);
    }
    if (tx_wait_tc && uio_tx_pending(UIO_RS485) == 0u && __HAL_UART_GET_FLAG(&huart3, UART_FLAG_TC)) {
        tx_wait_tc = 0;
        tx_active = 0;
        if (role == 1u) {
            mbm_tx_done(&master, sys_micros());
        }
    }
    if (role == 1u) {
        mbm_poll(&master, sys_micros());
        print_result();
    }
}

void modbus_hal_print_status(void)
{
    cli_printf("role      %s, %lu baud, address %u, t1.5 %lu us, t3.5 %lu us\r\n", role ? "master" : "slave",
               (unsigned long)baud, (unsigned)slave.addr, (unsigned long)mb_t15_us(baud), (unsigned long)mb_t35_us(baud));
    cli_printf("rx        %lu frames, %lu damaged (gap/short), queue overruns %lu\r\n", (unsigned long)rx.frames,
               (unsigned long)rx.bad_frames, (unsigned long)overruns);
    if (role == 0u) {
        cli_printf("slave     %lu frames, %lu CRC errors, %lu other station, %lu broadcasts, %lu responses, %lu exceptions\r\n",
                   (unsigned long)slave.frames, (unsigned long)slave.crc_errors, (unsigned long)slave.other_address,
                   (unsigned long)slave.broadcasts, (unsigned long)slave.responses, (unsigned long)slave.exceptions);
    } else {
        cli_printf("master    %lu requests, %lu ok, %lu timeouts, %lu CRC errors, %lu exceptions, %lu retries\r\n",
                   (unsigned long)master.requests, (unsigned long)master.ok, (unsigned long)master.timeouts,
                   (unsigned long)master.crc_errors, (unsigned long)master.exceptions, (unsigned long)master.retried);
    }
}
