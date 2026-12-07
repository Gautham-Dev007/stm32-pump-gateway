#include "sms_hal.h"

#include <stdio.h>
#include <string.h>

#include "cli.h"
#include "config.h"
#include "log.h"
#include "meter.h"
#include "modem_hal.h"
#include "remote_hal.h"
#include "simprof_hal.h"
#include "motor.h"
#include "stm32g0xx_hal.h"

static sms_t g_sms;
static uint32_t seen_event, seen_sent, seen_failed;

sms_t *sms_hal_get(void) { return &g_sms; }

static bool online_cb(void *ctx) { (void)ctx; return modem_online(modem_hal_get()) && simprof_hal_get()->sms; }

static void cmti_urc(const char *line, void *ctx) { sms_on_cmti(ctx, line); }

void sms_hal_init(void)
{
    modem_t *m = modem_hal_get();
    sms_init(&g_sms, &m->at, (const char (*)[16])g_cfg.admin, g_cfg.sms_pin, online_cb, remote_exec, remote_status, NULL);
    at_add_urc(&m->at, "+CMTI:", cmti_urc, &g_sms);
    LOGI("sms", "%s", g_cfg.sms_pin[0] ? "commands enabled for the admin numbers" : "commands disabled (sms.pin is empty)");
}

void sms_hal_alarm(const char *text) { if (simprof_hal_get()->sms) (void)sms_alarm(&g_sms, text, HAL_GetTick()); }

void sms_hal_task(void)
{
    sms_poll(&g_sms, HAL_GetTick());
    if (g_sms.event_seq != seen_event) {
        seen_event = g_sms.event_seq;
        LOGI("sms", "%s", g_sms.last_event);
    }
    if (g_sms.st.sent != seen_sent) {
        seen_sent = g_sms.st.sent;
        LOGI("sms", "message sent (%lu so far)", (unsigned long)g_sms.st.sent);
    }
    if (g_sms.st.send_failed != seen_failed) {
        seen_failed = g_sms.st.send_failed;
        LOGW("sms", "message could not be sent (%lu failed)", (unsigned long)g_sms.st.send_failed);
    }
}
