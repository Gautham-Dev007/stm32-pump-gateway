#include "lora_hal.h"

#include <stdio.h>
#include <string.h>

#include "board.h"
#include "config.h"
#include "log.h"
#include "mqtt_hal.h"
#include "stm32g0xx_hal.h"
#include "sys.h"

#define LORA_SF        7
#define LORA_BW_HZ     125000u
#define LORA_CR        1
#define LORA_PREAMBLE  8
#define LORA_POWER_DBM 14

static sx_t g_sx;
static ln_t g_ln;
static bool ready;
static uint32_t retry_at;
static uint32_t first_cycle_ms = 5000;
static volatile uint32_t dio1_edges;     /* rising edges of DIO1 seen by the EXTI interrupt */

/* EXTI4_15 handler (stm32g0xx_it.c) -> HAL -> here. Only the flag is set: the SPI traffic runs in the main loop. */
void HAL_GPIO_EXTI_Rising_Callback(uint16_t pin)
{
    if (pin == LORA_DIO1_Pin) dio1_edges++;
}

/* ---- sx_io_t ---- */
static void io_nss(void *c, int v) { (void)c; HAL_GPIO_WritePin(LORA_NSS_GPIO_Port, LORA_NSS_Pin, v ? GPIO_PIN_SET : GPIO_PIN_RESET); }
static int io_busy(void *c) { (void)c; return HAL_GPIO_ReadPin(LORA_BUSY_GPIO_Port, LORA_BUSY_Pin) == GPIO_PIN_SET; }
static void io_nreset(void *c, int v) { (void)c; HAL_GPIO_WritePin(LORA_NRESET_GPIO_Port, LORA_NRESET_Pin, v ? GPIO_PIN_SET : GPIO_PIN_RESET); }
static void io_spi(void *c, const uint8_t *tx, uint8_t *rx, size_t n) { (void)c; (void)HAL_SPI_TransmitReceive(&hspi1, (uint8_t *)tx, rx, (uint16_t)n, 20); }
static uint32_t io_ms(void *c) { (void)c; return HAL_GetTick(); }
static void io_delay(void *c, uint32_t ms) { (void)c; HAL_Delay(ms); }

/* ---- ln_radio_t ---- */
static int r_tx(void *c, const uint8_t *d, size_t n) { (void)c; return sx_tx(&g_sx, d, (uint8_t)n); }
static int r_rx(void *c, uint32_t ms) { (void)c; return sx_rx(&g_sx, ms); }
static uint32_t r_events(void *c)
{
    (void)c;
    static uint32_t seen_edges;
    uint32_t edges = dio1_edges;
    bool edge = edges != seen_edges;
    seen_edges = edges;
    /* the interrupt flag, or the pin still high (an edge before the IRQ mask was set, or one that was cleared late) */
    if (!ready || (!edge && HAL_GPIO_ReadPin(LORA_DIO1_GPIO_Port, LORA_DIO1_Pin) != GPIO_PIN_SET)) return 0;
    uint16_t irq = sx_irq(&g_sx);
    (void)sx_irq_clear(&g_sx, irq);
    uint32_t ev = 0;
    if (irq & SX_IRQ_TX_DONE) ev |= LN_EV_TXDONE;
    if (irq & SX_IRQ_CRC_ERR) ev |= LN_EV_CRCERR;
    else if (irq & SX_IRQ_RX_DONE) ev |= LN_EV_RXDONE;
    if (irq & SX_IRQ_TIMEOUT) ev |= LN_EV_TIMEOUT;
    return ev;
}
static int r_read(void *c, uint8_t *b, size_t max, int *rssi, int *snr) { (void)c; return sx_read_packet(&g_sx, b, (uint8_t)max, rssi, snr); }
static uint32_t r_air(void *c, size_t n) { (void)c; return sx_airtime_ms(&g_sx, (uint8_t)n); }

/* ---- results to MQTT ---- */
static void ts_text(char *out, size_t n) { if (!sys_rtc_get(out, (unsigned)n)) snprintf(out, n, "unknown"); }

static void on_sample(void *c, uint8_t node, const ln_node_t *n, bool dup)
{
    (void)c;
    if (dup) return;                                    /* a retransmission of a sample already published */
    char ts[24], suffix[12], json[200], hex[2 * LN_MAX_PAYLOAD + 1];
    ts_text(ts, sizeof ts);
    for (uint8_t i = 0; i < n->len; i++) snprintf(hex + 2u * i, 3, "%02x", n->data[i]);
    hex[2u * n->len] = '\0';
    int k = snprintf(json, sizeof json, "{\"ts\":\"%s\",\"n\":%u,\"seq\":%u,\"rssi\":%d,\"snr\":%d,\"hex\":\"%s\"", ts, node, n->last_seq, n->rssi, n->snr, hex);
    if (n->len >= 7)       /* sample layout: t*100 s16, h*100 u16, battery mV u16, flags u8; big endian */
        k += snprintf(json + k, sizeof json - (size_t)k, ",\"t\":%d,\"h\":%u,\"b\":%u,\"f\":%u", (int)(int16_t)((n->data[0] << 8) | n->data[1]),
                      (unsigned)((n->data[2] << 8) | n->data[3]), (unsigned)((n->data[4] << 8) | n->data[5]), n->data[6]);
    k += snprintf(json + k, sizeof json - (size_t)k, "}");
    snprintf(suffix, sizeof suffix, "lora/%u", node);
    if (g_cfg.mqtt_enable && k > 0 && (size_t)k < sizeof json) (void)mqtt_publish(mqtt_hal_get(), suffix, json, false, 0, HAL_GetTick());
}

static void event_json(const char *what, uint8_t node, bool ok)
{
    char ts[24], json[120];
    ts_text(ts, sizeof ts);
    int k = snprintf(json, sizeof json, "{\"ts\":\"%s\",\"event\":\"%s\",\"node\":%u,\"ok\":%u}", ts, what, node, ok);
    LOGI("lora", "node %u: %s%s", node, what, ok ? "" : " (failed)");
    if (g_cfg.mqtt_enable && k > 0 && (size_t)k < sizeof json) (void)mqtt_publish(mqtt_hal_get(), "events", json, false, 1, HAL_GetTick());
}
static void on_state(void *c, uint8_t node, bool online) { (void)c; event_json(online ? "lora_node_online" : "lora_node_offline", node, true); }
static void on_cmd(void *c, uint8_t node, bool ok) { (void)c; event_json("lora_cmd", node, ok); }

ln_t *lora_hal_net(void) { return &g_ln; }
sx_t *lora_hal_radio(void) { return &g_sx; }
bool lora_hal_ready(void) { return ready; }

static bool radio_up(void)
{
    sx_io_t io = { NULL, io_nss, io_busy, io_nreset, io_spi, io_ms, io_delay };
    sx_setup(&g_sx, &io);
    g_sx.sf = LORA_SF; g_sx.bw_hz = LORA_BW_HZ; g_sx.cr = LORA_CR; g_sx.preamble = LORA_PREAMBLE;
    ready = sx_init(&g_sx, g_cfg.lora_freq_hz, LORA_POWER_DBM) == 0;
    if (ready) LOGI("lora", "SX1262 ready: %lu Hz, SF%u, %lu Hz bandwidth, %d dBm", (unsigned long)g_cfg.lora_freq_hz, LORA_SF, (unsigned long)LORA_BW_HZ, LORA_POWER_DBM);
    else LOGW("lora", "SX1262 did not answer (BUSY stuck); will retry");
    return ready;
}

void lora_hal_init(void)
{
    ln_radio_t r = { NULL, r_tx, r_rx, r_events, r_read, r_air };
    ln_cb_t cb = { NULL, on_sample, on_state, on_cmd };
    ln_init(&g_ln, &r, &cb);
    ln_configure(&g_ln, g_cfg.lora_node_mask, g_cfg.lora_poll_s);
    g_ln.next_cycle = HAL_GetTick() + first_cycle_ms;
    (void)radio_up();
    retry_at = HAL_GetTick() + 10000u;
}

void lora_hal_task(void)
{
    uint32_t now = HAL_GetTick();
    if (!ready) {
        if ((int32_t)(now - retry_at) >= 0) { retry_at = now + 10000u; (void)radio_up(); }
        return;
    }
    ln_configure(&g_ln, g_cfg.lora_node_mask, g_cfg.lora_poll_s);
    ln_poll(&g_ln, now);
}

int lora_hal_send(uint8_t node, const char *text) { return ln_send_cmd(&g_ln, node, text); }
void lora_hal_poll_now(void) { g_ln.next_cycle = 0; }
