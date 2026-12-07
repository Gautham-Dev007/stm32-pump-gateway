#include "mqtt_hal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "config.h"
#include "log.h"
#include "meter.h"
#include "modem_hal.h"
#include "remote_hal.h"
#include "simprof_hal.h"
#include "stm32g0xx_hal.h"
#include "sys.h"

static mqtt_t g_mqtt;
static mqtt_cfg_t g_mcfg;
static uint32_t seen_event, seen_connects, seen_published;
static int32_t last_slot = -1;
static uint32_t last_check;

mqtt_t *mqtt_hal_get(void) { return &g_mqtt; }

static bool online_cb(void *ctx) { (void)ctx; return modem_online(modem_hal_get()); }

static void rtc_text(char *out, size_t n)
{
    if (!sys_rtc_get(out, (unsigned)n)) snprintf(out, n, "unknown");
}

static size_t status_json(char *out, size_t n, void *ctx)
{
    (void)ctx;
    const mdm_status_t *m = &modem_hal_get()->st;
    char ts[24];
    rtc_text(ts, sizeof ts);
    return (size_t)snprintf(out, n, "{\"state\":\"online\",\"ts\":\"%s\",\"fw\":\"%s\",\"oper\":\"%s\",\"csq\":%d,\"ip\":\"%s\"}", ts, APP_VERSION,
                            m->oper, m->csq, m->ip);
}

static bool store_ctr(uint32_t ctr, void *ctx)
{
    (void)ctx;
    g_cfg.mqtt_cmd_ctr = ctr;
    return cfg_save() == 0;   /* an unsaved 'config set' made on the console is saved with it */
}

static void data_reset(void *ctx) { (void)ctx; modem_data_reset(modem_hal_get()); }

static void qmt_urc(const char *line, void *ctx) { mqtt_on_urc(ctx, line); }

static void refresh_cfg(void)
{
    const simprof_t *sp = simprof_hal_get();
    g_mcfg.enable = g_cfg.mqtt_enable != 0 && simprof_host_allowed(sp, &g_cfg, g_cfg.mqtt_host);
    g_mcfg.host = g_cfg.mqtt_host;
    g_mcfg.port = g_cfg.mqtt_port;
    g_mcfg.user = g_cfg.mqtt_user;
    g_mcfg.pass = g_cfg.mqtt_pass;
    g_mcfg.key = g_cfg.mqtt_key;
    g_mcfg.keepalive = sp->keepalive;
    g_mcfg.cmd_ctr = g_cfg.mqtt_cmd_ctr;
}

void mqtt_hal_init(void)
{
    modem_t *m = modem_hal_get();
    refresh_cfg();
    rcmd_env_t env = { .exec = remote_exec, .status = remote_status, .ctx = NULL };
    mqtt_init(&g_mqtt, &m->at, &g_mcfg, m->st.imei, online_cb, status_json, &env, store_ctr, data_reset, NULL);
    at_add_urc(&m->at, "+QMT", qmt_urc, &g_mqtt);
    LOGI("mqtt", "%s", g_cfg.mqtt_enable ? "enabled" : "disabled (mqtt.enable 0): nothing is sent to a broker");
}

/* "415.700" -> milli volts to text with the meter's formatter */
static char *fm(int64_t v, char *b) { return meter_fmt_milli(v, b, 14); }

int mqtt_hal_send_telemetry(void)
{
    motor_status_t st;
    motor_status(&st);
    char ts[24], v[3][14], i[3][14], f[14];
    rtc_text(ts, sizeof ts);
    for (int p = 0; p < 3; p++) { fm(st.meas.vll_mv[p], v[p]); fm(st.meas.i_ma[p], i[p]); }
    fm((int64_t)st.meas.freq_mhz, f);
    char json[MQTT_PAYLOAD_MAX + 1];
    int n;
    if (simprof_hal_get()->compact) {
        /* compact (IoT SIM, data cap): short keys, whole volts, one decimal for amps and hertz, motor state as a number */
        long vv[3], ii[3];
        for (int p = 0; p < 3; p++) { vv[p] = (long)((st.meas.vll_mv[p] + 500) / 1000); ii[p] = (long)((st.meas.i_ma[p] + 50) / 100); }
        long ff = (long)(((int64_t)st.meas.freq_mhz + 50) / 100);
        n = snprintf(json, sizeof json, "{\"t\":\"%s\",\"s\":%u,\"h\":%u,\"v\":[%ld,%ld,%ld],\"i\":[%ld.%ld,%ld.%ld,%ld.%ld],\"f\":%ld.%ld,\"r\":%u}", ts, (unsigned)st.state,
                     (unsigned)(st.thermal_permille / 10u), vv[0], vv[1], vv[2], ii[0] / 10, ii[0] % 10, ii[1] / 10, ii[1] % 10, ii[2] / 10, ii[2] % 10, ff / 10, ff % 10,
                     (unsigned)st.relays);
    } else
    n = snprintf(json, sizeof json,
                     "{\"ts\":\"%s\",\"up\":%lu,\"st\":\"%s\",\"th\":%u,\"v\":[%s,%s,%s],\"i\":[%s,%s,%s],\"f\":%s,\"rly\":%u,\"csq\":%d,\"qd\":%u}",
                     ts, (unsigned long)(HAL_GetTick() / 1000u), motor_state_str(st.state), (unsigned)(st.thermal_permille / 10u), v[0], v[1], v[2], i[0], i[1], i[2], f,
                     (unsigned)st.relays, modem_hal_get()->st.csq, (unsigned)g_mqtt.n);
    if (n <= 0 || (size_t)n >= sizeof json) return -1;
    return mqtt_publish(&g_mqtt, "telemetry", json, false, 0, HAL_GetTick());
}

void mqtt_hal_motor_event(const motor_event_t *e)
{
    if (!g_cfg.mqtt_enable) return;
    char ts[24], v[14], a[14];
    rtc_text(ts, sizeof ts);
    int32_t imax = e->meas.i_ma[0];
    for (int p = 1; p < 3; p++) if (e->meas.i_ma[p] > imax) imax = e->meas.i_ma[p];
    char json[MQTT_PAYLOAD_MAX + 1];
    int n = snprintf(json, sizeof json, "{\"ts\":\"%s\",\"event\":\"%s\",\"cause\":\"%s\",\"state\":\"%s\",\"th\":%u,\"v\":%s,\"i\":%s}", ts,
                     motor_event_str((motor_ev_type_t)e->type), motor_trip_str((motor_trip_t)e->cause), motor_state_str((motor_state_t)e->state),
                     (unsigned)e->thermal_pct, fm(e->meas.vll_mv[0], v), fm(imax, a));
    if (n > 0 && (size_t)n < sizeof json) (void)mqtt_publish(&g_mqtt, "events", json, false, 1, HAL_GetTick());
}

/* One telemetry message per period, at the RTC time that is a multiple of the period (00:00, 00:05, ... for 300 s). */
static void schedule(uint32_t now)
{
    if ((uint32_t)(now - last_check) < 500u) return;
    last_check = now;
    char ts[24];
    uint32_t period = g_cfg.telemetry_period_s ? g_cfg.telemetry_period_s : 300u;
    int32_t slot = sys_rtc_get(ts, sizeof ts) ? mqtt_slot(ts, period) : -1;
    if (slot < 0) slot = (int32_t)((now / 1000u) / period);   /* RTC unreadable: uptime */
    if (last_slot < 0) { last_slot = slot; return; }   /* the first slot after boot is not a boundary */
    if (slot != last_slot) {
        last_slot = slot;
        if (g_cfg.mqtt_enable) (void)mqtt_hal_send_telemetry();
    }
}

void mqtt_hal_task(void)
{
    uint32_t now = HAL_GetTick();
    refresh_cfg();
    mqtt_poll(&g_mqtt, now);
    schedule(now);
    if (g_mqtt.event_seq != seen_event) {
        seen_event = g_mqtt.event_seq;
        LOGI("mqtt", "%s", g_mqtt.last_event);
    }
    if (g_mqtt.st.connects != seen_connects) {
        seen_connects = g_mqtt.st.connects;
        LOGI("mqtt", "connected to %s:%u as ctx-%s (connect %lu)", g_cfg.mqtt_host, (unsigned)g_cfg.mqtt_port, modem_hal_get()->st.imei,
             (unsigned long)seen_connects);
    }
    seen_published = g_mqtt.st.published;
    (void)seen_published;
}
