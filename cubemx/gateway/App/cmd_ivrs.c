#include "cmd_ivrs.h"

#include "cli.h"
#include "config.h"
#include "ivrs_hal.h"
#include "simprof_hal.h"

int cmd_ivrs(int argc, char **argv)
{
    (void)argc; (void)argv;
    const ivrs_t *s = ivrs_hal_get();
    cli_printf("state     %s%s\r\n", ivrs_state_str(s), s->last_event[0] ? ", last: " : "");
    if (s->last_event[0]) cli_printf("last      %s\r\n", s->last_event);
    cli_printf("enabled   %s\r\n", !ivrs_pin_valid(g_cfg.sms_pin) ? "no (sms.pin must be 1 to 8 digits)" : !simprof_hal_get()->voice ? "no (SIM profile: voice off)" : "yes (needs an admin number and an online modem)");
    cli_printf("calls     %lu: %lu answered, %lu not an admin, %lu locked, %lu not connected\r\n", (unsigned long)s->st.calls, (unsigned long)s->st.answered,
               (unsigned long)s->st.rejected_caller, (unsigned long)s->st.rejected_locked, (unsigned long)s->st.answer_failed);
    cli_printf("keys      %lu received; %lu commands, %lu refused; %lu wrong PINs, %lu callers locked\r\n", (unsigned long)s->st.keys, (unsigned long)s->st.commands,
               (unsigned long)s->st.refused, (unsigned long)s->st.wrong_pin, (unsigned long)s->st.locked_out);
    cli_printf("problems  %lu keypad not supported, %lu speech failed, %lu idle hang-ups, %lu far-end hang-ups\r\n", (unsigned long)s->st.dtmf_unsupported,
               (unsigned long)s->st.speak_failed, (unsigned long)s->st.timeouts, (unsigned long)s->st.remote_hangups);
    return 0;
}
