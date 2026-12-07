#include "ivrs_hal.h"

#include "config.h"
#include "log.h"
#include "modem_hal.h"
#include "remote_hal.h"
#include "simprof_hal.h"
#include "stm32g0xx_hal.h"

static ivrs_t g_ivrs;
static uint32_t seen_event;

ivrs_t *ivrs_hal_get(void) { return &g_ivrs; }

static bool enabled_cb(void *ctx)
{
    (void)ctx;
    bool any = false;
    for (int i = 0; i < CFG_ADMIN_COUNT; i++) any = any || g_cfg.admin[i][0];
    return any && modem_online(modem_hal_get()) && simprof_hal_get()->voice;
}

static void ring_urc(const char *l, void *c) { (void)l; ivrs_on_ring(c); }
static void clip_urc(const char *l, void *c) { ivrs_on_clip(c, l); }
static void nc_urc(const char *l, void *c) { (void)l; ivrs_on_no_carrier(c); }
static void dtmf_urc(const char *l, void *c) { ivrs_on_dtmf(c, l); }
static void tts_urc(const char *l, void *c) { ivrs_on_qwtts(c, l); }

void ivrs_hal_init(void)
{
    modem_t *m = modem_hal_get();
    ivrs_init(&g_ivrs, &m->at, (const char (*)[16])g_cfg.admin, g_cfg.sms_pin, enabled_cb, remote_exec, remote_status, NULL);
    at_add_urc(&m->at, "RING", ring_urc, &g_ivrs);
    at_add_urc(&m->at, "+CLIP:", clip_urc, &g_ivrs);
    at_add_urc(&m->at, "NO CARRIER", nc_urc, &g_ivrs);
    at_add_urc(&m->at, "+QTONEDET:", dtmf_urc, &g_ivrs);
    at_add_urc(&m->at, "+QWTTS:", tts_urc, &g_ivrs);
    LOGI("ivrs", "%s", ivrs_pin_valid(g_cfg.sms_pin) ? "voice menu enabled for the admin numbers" : "voice menu disabled (sms.pin must be 1 to 8 digits)");
}

void ivrs_hal_task(void)
{
    ivrs_poll(&g_ivrs, HAL_GetTick());
    if (g_ivrs.event_seq != seen_event) {
        seen_event = g_ivrs.event_seq;
        LOGI("ivrs", "%s", g_ivrs.last_event);
    }
}
