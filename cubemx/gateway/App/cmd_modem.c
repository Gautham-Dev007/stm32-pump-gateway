#include "cmd_modem.h"

#include <string.h>

#include "cli.h"
#include "config.h"
#include "log.h"
#include "modem_hal.h"

static void raw_done(const at_done_t *d, void *ctx)
{
    (void)ctx;
    if (d->result == AT_OK) {
        LOGI("modem", "AT ok (%lu ms): %s", (unsigned long)d->elapsed_ms, d->rsp_len ? d->rsp : "-");
    } else {
        LOGW("modem", "AT %s %d: %s", at_result_str(d->result), d->code, d->rsp_len ? d->rsp : "-");
    }
}

static void show(modem_t *m)
{
    const mdm_status_t *s = &m->st;
    cli_printf("state     %s (%lu s)%s%s\r\n", modem_state_str(s->state), (unsigned long)((m->now - s->state_since) / 1000u),
               s->last_failure ? ", last failure: " : "", s->last_failure ? s->last_failure : "");
    cli_printf("module    STATUS %s, firmware %s\r\n", m->ops.status_on() ? "on" : "off", s->fw[0] ? s->fw : "-");
    cli_printf("identity  IMEI %s, ICCID %s, IMSI %s\r\n", s->imei[0] ? s->imei : "-", s->iccid[0] ? s->iccid : "-", s->imsi[0] ? s->imsi : "-");
    cli_printf("network   %s, CREG %d CEREG %d, CSQ %d (%d dBm), tech %d\r\n", s->oper[0] ? s->oper : "-", s->creg, s->cereg,
               s->csq, s->csq >= 0 && s->csq <= 31 ? -113 + 2 * s->csq : 0, s->act);
    cli_printf("data      %s, IP %s, APN \"%s\"\r\n", s->pdp_active ? "active" : "no context", s->ip[0] ? s->ip : "-", m->apn);
    cli_printf("recovery  level %u; %lu power-ons, %lu resets, %lu power cycles, %lu failures\r\n", (unsigned)s->retry_level,
               (unsigned long)s->power_ons, (unsigned long)s->resets, (unsigned long)s->power_cycles, (unsigned long)s->failures);
    cli_printf("at        %lu commands, %lu ok, %lu errors, %lu timeouts, %lu URCs, %lu unknown lines\r\n",
               (unsigned long)m->at.stats.cmds, (unsigned long)m->at.stats.ok, (unsigned long)m->at.stats.errors,
               (unsigned long)m->at.stats.timeouts, (unsigned long)m->at.stats.urcs, (unsigned long)m->at.stats.unknown_lines);
}

int cmd_modem(int argc, char **argv)
{
    modem_t *m = modem_hal_get();
    if (argc == 1) {
        show(m);
        return 0;
    }
    if (!strcmp(argv[1], "start") && argc == 2) {
        modem_set_apn(m, g_cfg.apn, g_cfg.apn_user, g_cfg.apn_pass);
        modem_start(m);
        cli_printf("starting\r\n");
        return 0;
    }
    if (!strcmp(argv[1], "stop") && argc == 2) {
        modem_stop(m);
        cli_printf("powering the modem down\r\n");
        return 0;
    }
    if (!strcmp(argv[1], "at") && argc >= 3) {
        /* modem at AT+CSQ : one raw command, the answer is logged (only while online) */
        char line[AT_CMD_MAX] = "";
        for (int i = 2; i < argc; i++) {
            if (i > 2) strncat(line, " ", sizeof line - strlen(line) - 1u);
            strncat(line, argv[i], sizeof line - strlen(line) - 1u);
        }
        at_cmd_t c = { .cmd = line, .timeout_ms = 5000, .done = raw_done };
        if (modem_at_submit(m, &c) != 0) {
            cli_printf("error: the modem is not online (or the command queue is full)\r\n");
            return 1;
        }
        cli_printf("sent; the answer is logged\r\n");
        return 0;
    }
    return -1;
}
