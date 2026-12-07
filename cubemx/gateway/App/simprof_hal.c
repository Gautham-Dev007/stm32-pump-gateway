#include "simprof_hal.h"

#include <string.h>

#include "config.h"
#include "log.h"
#include "modem_hal.h"

static simprof_t g_p;
static bool have;

/* Resolved on every call (cheap): a user of the profile never sees a stale one, e.g. SMS before the SIM was read. */
const simprof_t *simprof_hal_get(void)
{
    static simprof_t cur;
    const mdm_status_t *s = &modem_hal_get()->st;
    simprof_resolve(&g_cfg, s->iccid, s->imsi, &cur);
    return &cur;
}

void simprof_hal_task(void)
{
    const mdm_status_t *s = &modem_hal_get()->st;
    simprof_t n;
    simprof_resolve(&g_cfg, s->iccid, s->imsi, &n);   /* the same as simprof_hal_get(); kept here to log changes */
    if (!have || n.iot != g_p.iot || n.sms != g_p.sms || n.voice != g_p.voice || n.compact != g_p.compact || n.keepalive != g_p.keepalive ||
        n.known != g_p.known) {
        g_p = n;
        have = true;
        if (n.known)
            LOGI("sim", "profile %s (%s): SMS %s, voice %s, telemetry %s, keep-alive %u s", n.iot ? "IoT" : "normal", n.why, n.sms ? "on" : "off",
                 n.voice ? "on" : "off", n.compact ? "compact" : "verbose", (unsigned)n.keepalive);
    }
}
