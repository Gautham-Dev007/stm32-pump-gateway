#include "esp_hal.h"

#include "board.h"
#include "config.h"
#include "log.h"
#include "remote_hal.h"
#include "uart_io.h"

static esp_t g_esp;
static esp_state_t last_state = ES_OFF;

static void en_pin(bool run) { HAL_GPIO_WritePin(ESP_EN_GPIO_Port, ESP_EN_Pin, run ? GPIO_PIN_SET : GPIO_PIN_RESET); }
static size_t uart_write(const void *d, size_t n, void *c) { (void)c; return uio_write(UIO_ESP, d, n); }

esp_t *esp_hal_get(void) { return &g_esp; }

void esp_hal_init(void)
{
    esp_ops_t ops = { en_pin, uart_write, NULL };
    rcmd_env_t env = { .exec = remote_exec, .status = remote_status, .ctx = NULL };
    esp_init(&g_esp, &ops, &env, g_cfg.sms_pin, g_cfg.ble_name);
    if (g_cfg.ble_enable) esp_hal_start(); else LOGI("esp", "disabled (ble.enable 0)");
}

void esp_hal_start(void)
{
    esp_start(&g_esp, HAL_GetTick());
    LOGI("esp", "starting ESP32 (BLE name \"%s\")", g_esp.name);
}

void esp_hal_stop(void) { esp_stop(&g_esp); LOGI("esp", "stopped"); }

void esp_hal_task(void)
{
    uint8_t b;
    uint32_t now = HAL_GetTick();
    while (uio_getc(UIO_ESP, &b)) esp_rx(&g_esp, b, now);
    esp_poll(&g_esp, now);
    if (g_esp.state != last_state) {
        if (g_esp.state == ES_BACKOFF) LOGW("esp", "%s: %s", esp_state_str(g_esp.state), g_esp.last_failure);
        else LOGI("esp", "%s", esp_state_str(g_esp.state));
        last_state = g_esp.state;
    }
}
