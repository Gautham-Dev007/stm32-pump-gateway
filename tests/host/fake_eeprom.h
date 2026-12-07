#ifndef FAKE_EEPROM_H
#define FAKE_EEPROM_H
#include "eeprom.h"
#include <string.h>

static uint8_t fe_mem[EE_SIZE];
static int fe_wp = 1;
static int fe_power_fail_after = -1; /* -1 = off */
static int fe_pages, fe_lost, fe_rejected, fe_wp_low_events;
static int fe_stuck_wp;               /* simulates a WP line stuck high (hardware fault) */
static int fe_partial;                /* the interrupted page gets only its first half written */

static int fe_page_write(uint16_t addr, const uint8_t *d, uint16_t n)
{
    if (fe_wp || fe_stuck_wp) { fe_rejected++; return 0; }      /* chip ACKs but ignores */
    if (fe_power_fail_after == 0) {
        if (fe_partial) {                 /* power dies while this page is being programmed */
            uint16_t base = (uint16_t)(addr & ~(EE_PAGE_SIZE - 1));
            for (uint16_t i = 0; i < n / 2; i++)
                fe_mem[base + ((addr + i) & (EE_PAGE_SIZE - 1))] = d[i];
            fe_partial = 0;
        }
        fe_lost++;
        return 0;
    }
    if (fe_power_fail_after > 0) fe_power_fail_after--;
    uint16_t base = (uint16_t)(addr & ~(EE_PAGE_SIZE - 1));
    uint16_t off = (uint16_t)(addr & (EE_PAGE_SIZE - 1));
    for (uint16_t i = 0; i < n; i++) {
        fe_mem[base + off] = d[i];
        off = (uint16_t)((off + 1) & (EE_PAGE_SIZE - 1));          /* page wrap, as the real chip */
    }
    fe_pages++;
    return 0;
}

static int fe_read(uint16_t addr, uint8_t *d, uint16_t n)
{
    for (uint16_t i = 0; i < n; i++) d[i] = fe_mem[(addr + i) % EE_SIZE];
    return 0;
}

static void fe_set_wp(int protect)
{
    if (!protect) fe_wp_low_events++;
    fe_wp = protect;
}

static int fe_wait_ready(void) { return 0; }

static const ee_bus_t fe_bus = { fe_page_write, fe_read, fe_set_wp, fe_wait_ready };

static void fe_reset(void)
{
    memset(fe_mem, 0xFF, sizeof fe_mem);
    fe_wp = 1; fe_power_fail_after = -1; fe_pages = fe_lost = fe_rejected = fe_wp_low_events = 0;
    fe_stuck_wp = 0; fe_partial = 0;
    ee_init(&fe_bus);
}
#endif
