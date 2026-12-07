#include "modem_hal.h"

#include "board.h"
#include "config.h"
#include "log.h"
#include "sys.h"
#include "uart_io.h"

static modem_t g_modem;
static mdm_state_t last_state = MDM_OFF;
static uint8_t last_online;

static void pwr_en(bool on) { HAL_GPIO_WritePin(MDM_PWR_EN_GPIO_Port, MDM_PWR_EN_Pin, on ? GPIO_PIN_SET : GPIO_PIN_RESET); }
static void pwrkey(bool pressed) { HAL_GPIO_WritePin(MDM_PWRKEY_GPIO_Port, MDM_PWRKEY_Pin, pressed ? GPIO_PIN_SET : GPIO_PIN_RESET); }
static void reset_n(bool asserted) { HAL_GPIO_WritePin(MDM_RESET_GPIO_Port, MDM_RESET_Pin, asserted ? GPIO_PIN_SET : GPIO_PIN_RESET); }
static bool status_on(void) { return HAL_GPIO_ReadPin(MDM_STATUS_GPIO_Port, MDM_STATUS_Pin) == GPIO_PIN_RESET; }
static size_t uart_write(const void *d, size_t n, void *c) { (void)c; return uio_write(UIO_MODEM, d, n); }

modem_t *modem_hal_get(void) { return &g_modem; }

void modem_hal_init(void)
{
    mdm_ops_t ops = { pwr_en, pwrkey, reset_n, status_on, uart_write, NULL };
    modem_init(&g_modem, &ops, NULL);
    modem_set_apn(&g_modem, g_cfg.apn, g_cfg.apn_user, g_cfg.apn_pass);
    if (g_cfg.modem_enable) {
        modem_start(&g_modem);
        LOGI("modem", "starting EC200U (APN \"%s\")", g_cfg.apn);
    } else {
        LOGI("modem", "disabled (modem.enable 0)");
    }
}

void modem_hal_task(void)
{
    uint8_t b;
    uint32_t now = HAL_GetTick();
    while (uio_getc(UIO_MODEM, &b)) {
        modem_rx(&g_modem, b, now);
    }
    modem_poll(&g_modem, now);

    const mdm_status_t *s = &g_modem.st;
    if (s->state != last_state) {
        if (s->state == MDM_ONLINE) {
            LOGI("modem", "online: %s, CSQ %d, IP %s", s->oper, s->csq, s->ip);
        } else if (s->state == MDM_BACKOFF || s->state == MDM_RESETTING || s->state == MDM_POWER_CYCLE) {
            LOGW("modem", "%s: %s", modem_state_str(s->state), s->last_failure ? s->last_failure : "");
        } else {
            LOGI("modem", "%s", modem_state_str(s->state));
        }
        last_state = s->state;
    }
    last_online = s->state == MDM_ONLINE;
    (void)last_online;
}
