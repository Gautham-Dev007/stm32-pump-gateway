#include "cmd_sim.h"

#include "cli.h"
#include "config.h"
#include "modem_hal.h"
#include "mqtt_hal.h"
#include "simprof_hal.h"

int cmd_sim(int argc, char **argv)
{
    (void)argc; (void)argv;
    const simprof_t *p = simprof_hal_get();
    const mdm_status_t *s = &modem_hal_get()->st;
    cli_printf("ICCID     %s\r\nIMSI      %s\r\n", s->iccid[0] ? s->iccid : "-", s->imsi[0] ? s->imsi : "-");
    cli_printf("profile   %s (%s)\r\n", !p->known ? "not known yet" : p->iot ? "IoT" : "normal", p->why);
    cli_printf("SMS       %s\r\nvoice     %s\r\n", p->sms ? "on" : "off (commands and alarms go by MQTT)", p->voice ? "on" : "off");
    cli_printf("telemetry %s, every %u s\r\n", p->compact ? "compact" : "verbose", (unsigned)(g_cfg.telemetry_period_s ? g_cfg.telemetry_period_s : 300u));
    cli_printf("keep-alive %u s%s\r\n", (unsigned)p->keepalive, p->keepalive != g_cfg.mqtt_keepalive_s ? " (shortened for the NAT timeout)" : "");
    cli_printf("endpoints %s\r\n", !p->iot || !g_cfg.sim_whitelist[0] ? "any" : g_cfg.sim_whitelist);
    cli_printf("broker    %s%s\r\n", g_cfg.mqtt_host, simprof_host_allowed(p, &g_cfg, g_cfg.mqtt_host) ? "" : "  <- NOT in the whitelist: no connection");
    cli_printf("data      %lu bytes published, %lu messages (since boot)\r\n", (unsigned long)mqtt_hal_get()->st.bytes_published,
               (unsigned long)mqtt_hal_get()->st.published);
    return 0;
}
