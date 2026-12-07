#include "cmd_esp.h"

#include <string.h>

#include "cli.h"
#include "config.h"
#include "esp_hal.h"

int cmd_esp(int argc, char **argv)
{
    esp_t *e = esp_hal_get();
    if (argc == 1) {
        const esp_stats_t *s = &e->st;
        cli_printf("state     %s%s%s\r\n", esp_state_str(e->state), e->last_failure[0] ? ", last failure: " : "", e->last_failure);
        cli_printf("ble       name \"%s\", %s; commands %s%s\r\n", e->name, e->conn >= 0 ? "a client is connected" : "no client",
                   g_cfg.sms_pin[0] ? "need the PIN" : "off (no PIN set)", e->locked ? ", LOCKED after wrong PINs" : "");
        cli_printf("writes    %lu: %lu executed, %lu refused, %lu bad command, %lu wrong PIN, %lu while locked, %lu ignored\r\n",
                   (unsigned long)s->writes, (unsigned long)s->executed, (unsigned long)s->refused, (unsigned long)s->bad,
                   (unsigned long)s->denied, (unsigned long)s->locked, (unsigned long)s->ignored);
        cli_printf("module    %lu starts, %lu failures, %lu connections, %lu replies (%lu failed), %lu AT time-outs\r\n",
                   (unsigned long)s->resets, (unsigned long)s->init_failures, (unsigned long)s->connects, (unsigned long)s->replies,
                   (unsigned long)s->reply_failures, (unsigned long)e->at.stats.timeouts);
        return 0;
    }
    if (!strcmp(argv[1], "start")) { esp_hal_start(); cli_printf("starting\r\n"); return 0; }
    if (!strcmp(argv[1], "stop")) { esp_hal_stop(); cli_printf("stopped\r\n"); return 0; }
    return CLI_USAGE;
}
