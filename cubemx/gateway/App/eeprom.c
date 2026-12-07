#include "eeprom.h"
#include <string.h>

static const ee_bus_t *bus;
static ee_stats_t stats;

void ee_init(const ee_bus_t *b)
{
    bus = b;
    memset(&stats, 0, sizeof stats);
    bus->set_wp(1);
}

static int in_range(uint16_t addr, uint16_t len)
{
    return (uint32_t)addr + len <= EE_SIZE;
}

ee_status_t ee_read(uint16_t addr, void *buf, uint16_t len)
{
    if (!in_range(addr, len))
        return EE_ERR_RANGE;
    if (len == 0)
        return EE_OK;
    if (bus->read(addr, buf, len) != 0) {
        stats.bus_errors++;
        return EE_ERR_BUS;
    }
    return EE_OK;
}

static ee_status_t write_pages(uint16_t addr, const uint8_t *p, uint16_t len)
{
    uint8_t check[EE_PAGE_SIZE];
    while (len > 0) {
        uint16_t room = (uint16_t)(EE_PAGE_SIZE - (addr % EE_PAGE_SIZE));
        uint16_t n = len < room ? len : room;
        if (bus->page_write(addr, p, n) != 0) {
            stats.bus_errors++;
            return EE_ERR_BUS;
        }
        stats.page_writes++;
        if (bus->wait_ready() != 0) {
            stats.timeouts++;
            return EE_ERR_TIMEOUT;
        }
        if (bus->read(addr, check, n) != 0) {
            stats.bus_errors++;
            return EE_ERR_BUS;
        }
        if (memcmp(check, p, n) != 0) {
            stats.verify_errors++;
            return EE_ERR_VERIFY;
        }
        addr = (uint16_t)(addr + n);
        p += n;
        len = (uint16_t)(len - n);
    }
    return EE_OK;
}

ee_status_t ee_write(uint16_t addr, const void *buf, uint16_t len)
{
    if (!in_range(addr, len))
        return EE_ERR_RANGE;
    bus->set_wp(0);
    ee_status_t st = write_pages(addr, buf, len);
    bus->set_wp(1);
    return st;
}

ee_status_t ee_write_protected_test(uint16_t addr, const void *buf, uint16_t len)
{
    if (!in_range(addr, len))
        return EE_ERR_RANGE;
    bus->set_wp(1);
    return write_pages(addr, buf, len);
}

const ee_stats_t *ee_get_stats(void)
{
    return &stats;
}

const char *ee_status_str(ee_status_t s)
{
    switch (s) {
    case EE_OK: return "ok";
    case EE_ERR_BUS: return "bus error";
    case EE_ERR_TIMEOUT: return "write timeout";
    case EE_ERR_VERIFY: return "verify failed";
    case EE_ERR_RANGE: return "address out of range";
    }
    return "?";
}
