#include "cmd_lora.h"

#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "config.h"
#include "lora_hal.h"
#include "stm32g0xx_hal.h"

int cmd_lora(int argc, char **argv)
{
    ln_t *l = lora_hal_net();
    sx_t *x = lora_hal_radio();
    if (argc == 1) {
        cli_printf("radio     %s, %lu Hz, SF%u, %lu Hz, CR 4/%u; %lu commands, %lu BUSY time-outs\r\n", lora_hal_ready() ? "SX1262 ready" : "not answering",
                   (unsigned long)g_cfg.lora_freq_hz, x->sf, (unsigned long)x->bw_hz, x->cr + 4u, (unsigned long)x->cmds, (unsigned long)x->busy_timeouts);
        cli_printf("network   %u of %u enabled nodes online, poll every %u s, engine: %s\r\n", ln_online_count(l),
                   (unsigned)__builtin_popcount(g_cfg.lora_node_mask), (unsigned)g_cfg.lora_poll_s, ln_state_str(l));
        cli_printf("cycles    %lu (last %lu ms); frames sent %lu, received %lu, bad %lu, foreign %lu\r\n", (unsigned long)l->st.cycles, (unsigned long)l->st.last_cycle_ms,
                   (unsigned long)l->st.tx_frames, (unsigned long)l->st.rx_frames, (unsigned long)l->st.bad_frames, (unsigned long)l->st.foreign);
        cli_printf("problems  %lu air-time budget waits, %lu radio errors, %lu stuck\r\n", (unsigned long)l->st.budget_waits, (unsigned long)l->st.radio_errors,
                   (unsigned long)l->st.stuck);
        return 0;
    }
    if (!strcmp(argv[1], "nodes")) {
        cli_printf("node  state    last(s)  rssi  snr  seq  polls  rx  dup  retry  miss  cmds ok/fail  data\r\n");
        uint32_t now = HAL_GetTick();
        for (int i = 1; i <= LN_NODES; i++) {
            const ln_node_t *n = &l->node[i];
            if (!(g_cfg.lora_node_mask & (1u << (i - 1)))) continue;
            cli_printf("%-5d %-8s %-8ld %-5d %-4d %-4u %-6lu %-3lu %-4lu %-6lu %-5lu %lu/%-8lu ", i, n->online ? "online" : (n->rx ? "offline" : "unseen"),
                       n->rx ? (long)((now - n->last_ms) / 1000u) : -1L, n->rssi, n->snr, n->last_seq, (unsigned long)n->polls, (unsigned long)n->rx,
                       (unsigned long)n->dup, (unsigned long)n->retries, (unsigned long)n->misses, (unsigned long)n->cmds_ok, (unsigned long)n->cmds_failed);
            for (uint8_t k = 0; k < n->len; k++) cli_printf("%02x", n->data[k]);
            cli_printf("\r\n");
        }
        return 0;
    }
    if (!strcmp(argv[1], "poll")) { lora_hal_poll_now(); cli_printf("a polling cycle starts now\r\n"); return 0; }
    if (!strcmp(argv[1], "send") && argc >= 4) {
        char text[LN_CMD_MAX + 1] = "";
        for (int i = 3; i < argc; i++) {
            if (i > 3) strncat(text, " ", sizeof text - strlen(text) - 1u);
            strncat(text, argv[i], sizeof text - strlen(text) - 1u);
        }
        int node = atoi(argv[2]);
        if (node < 1 || node > LN_NODES || !(g_cfg.lora_node_mask & (1u << (node - 1))) || lora_hal_send((uint8_t)node, text) != 0) {
            cli_printf("error: not queued (node not enabled, text empty or longer than %d, or a command is already waiting)\r\n", LN_CMD_MAX);
            return CLI_FAILED;
        }
        cli_printf("queued for node %d; it goes out in the next polling cycle\r\n", node);
        return 0;
    }
    return CLI_USAGE;
}
