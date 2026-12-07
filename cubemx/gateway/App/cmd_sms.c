#include "cmd_sms.h"

#include <string.h>

#include "cli.h"
#include "config.h"
#include "sms_hal.h"
#include "stm32g0xx_hal.h"

int cmd_sms(int argc, char **argv)
{
    sms_t *s = sms_hal_get();
    if (argc == 1) {
        cli_printf("state     %s, outbox %u, waiting to read %u\r\n", sms_ready(s) ? "ready" : "not ready (modem offline or SMS setup running)",
                   (unsigned)s->o_count, (unsigned)s->p_count);
        cli_printf("commands  %s; admins %u\r\n", g_cfg.sms_pin[0] ? "enabled (PIN set)" : "disabled (no PIN)",
                   (unsigned)((g_cfg.admin[0][0] != 0) + (g_cfg.admin[1][0] != 0) + (g_cfg.admin[2][0] != 0) + (g_cfg.admin[3][0] != 0)));
        cli_printf("received  %lu: %lu executed, %lu refused, %lu bad command, %lu from strangers, %lu wrong PIN, %lu locked, %lu disabled\r\n",
                   (unsigned long)s->st.received, (unsigned long)s->st.executed, (unsigned long)s->st.refused, (unsigned long)s->st.bad_command,
                   (unsigned long)s->st.ignored_sender, (unsigned long)s->st.wrong_pin, (unsigned long)s->st.locked_rx,
                   (unsigned long)s->st.ignored_disabled);
        cli_printf("sent      %lu, %lu failed; alarms %lu (%lu dropped); deleted %lu, read errors %lu\r\n", (unsigned long)s->st.sent,
                   (unsigned long)s->st.send_failed, (unsigned long)s->st.alarms, (unsigned long)s->st.alarms_dropped,
                   (unsigned long)s->st.deleted, (unsigned long)s->st.read_errors);
        return 0;
    }
    if (!strcmp(argv[1], "send") && argc >= 4) {
        char text[SMS_TEXT_MAX + 1] = "";
        for (int i = 3; i < argc; i++) {
            if (i > 3) strncat(text, " ", sizeof text - strlen(text) - 1u);
            strncat(text, argv[i], sizeof text - strlen(text) - 1u);
        }
        if (sms_send(s, argv[2], text, HAL_GetTick()) != 0) {
            cli_printf("error: not queued (bad number or outbox full)\r\n");
            return CLI_FAILED;
        }
        cli_printf("queued\r\n");
        return 0;
    }
    return CLI_USAGE;
}
