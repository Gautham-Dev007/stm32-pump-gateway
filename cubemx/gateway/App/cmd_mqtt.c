#include "cmd_mqtt.h"

#include <string.h>

#include "cli.h"
#include "config.h"
#include "mqtt_hal.h"
#include "simprof_hal.h"

int cmd_mqtt(int argc, char **argv)
{
    mqtt_t *m = mqtt_hal_get();
    if (argc == 1) {
        cli_printf("enabled   %s\r\n", g_cfg.mqtt_enable ? "yes" : "no (mqtt.enable 0)");
        if (g_cfg.mqtt_enable && !simprof_host_allowed(simprof_hal_get(), &g_cfg, g_cfg.mqtt_host))
            cli_printf("blocked   broker %s is not in sim.whitelist (IoT profile)\r\n", g_cfg.mqtt_host);
        cli_printf("state     %s%s%s\r\n", mqtt_state_str(m->state), m->last_error[0] ? ", last problem: " : "", m->last_error);
        cli_printf("broker    %s:%u, topics ctx/<IMEI>/..., downlink %s\r\n", g_cfg.mqtt_host, (unsigned)g_cfg.mqtt_port,
                   g_cfg.mqtt_key[0] ? "on (mqtt.key set)" : "off (no mqtt.key)");
        cli_printf("queue     %u of %u waiting; %lu published, %lu failed, %lu dropped\r\n", (unsigned)m->n, (unsigned)MQTT_QUEUE,
                   (unsigned long)m->st.published, (unsigned long)m->st.publish_failed, (unsigned long)m->st.dropped);
        cli_printf("link      %lu connects, %lu failed, %lu lost\r\n", (unsigned long)m->st.connects, (unsigned long)m->st.connect_fail,
                   (unsigned long)m->st.link_lost);
        cli_printf("commands  %lu ok, %lu refused, %lu bad signature, %lu replay, %lu bad format, %lu while off; counter %lu\r\n",
                   (unsigned long)m->st.cmd_ok, (unsigned long)m->st.cmd_refused, (unsigned long)m->st.cmd_bad_auth, (unsigned long)m->st.cmd_replay,
                   (unsigned long)m->st.cmd_bad_format, (unsigned long)m->st.cmd_disabled, (unsigned long)g_cfg.mqtt_cmd_ctr);
        return 0;
    }
    if (!strcmp(argv[1], "telemetry")) {
        int r = mqtt_hal_send_telemetry();
        cli_printf(r == 0 ? "queued\r\n" : r == -2 ? "error: MQTT is disabled (mqtt.enable 0)\r\n" : "error: not queued\r\n");
        return r == 0 ? 0 : CLI_FAILED;
    }
    return CLI_USAGE;
}
