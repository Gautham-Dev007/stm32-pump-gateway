#include "cmd_config.h"
#include "cli.h"
#include "config.h"
#include "eeprom.h"
#include "log.h"
#include <stdlib.h>
#include <string.h>

void ee_hal_init(void);   /* eeprom_hal.c */

/* Address used by 'eeprom wptest': the last 16 bytes of the reserved area, never used for data. */
#define WPTEST_ADDR 0x1FF0u

void config_boot(void)
{
    ee_hal_init();
    cfg_source_t src = cfg_load();
    const cfg_info_t *i = cfg_info();
    if (src == CFG_SRC_DEFAULTS)
        LOGW("cfg", "no valid settings record (slots valid mask %u): using defaults", i->valid_slots);
    else
        LOGI("cfg", "settings loaded from %s, seq %lu, layout v%u%s", cfg_source_str(src),
             (unsigned long)i->seq, i->stored_version,
             i->valid_slots == 3 ? "" : " (other slot empty or invalid)");
}

static void show_all(void)
{
    const cfg_info_t *i = cfg_info();
    char v[64];
    cli_printf("source %s, seq %lu, layout v%u%s\r\n", cfg_source_str(i->source),
               (unsigned long)i->seq, i->stored_version, i->dirty ? ", UNSAVED CHANGES" : "");
    for (int k = 0; k < cfg_key_count(); k++) {
        cfg_format(k, v, sizeof v, 1);
        cli_printf("  %-18s %s\r\n", cfg_key_name(k), v);
    }
}

int cmd_config(int argc, char **argv)
{
    char buf[64];
    if (argc == 1 || strcmp(argv[1], "show") == 0) {
        show_all();
        return 0;
    }
    if (strcmp(argv[1], "keys") == 0) {
        for (int k = 0; k < cfg_key_count(); k++)
            cli_printf("  %-18s %s\r\n", cfg_key_name(k), cfg_key_help(k));
        return 0;
    }
    if (strcmp(argv[1], "get") == 0 && argc == 3) {
        if (cfg_get(argv[2], buf, sizeof buf) != 0) {
            cli_printf("error: unknown key '%s'\r\n", argv[2]);
            return CLI_FAILED;
        }
        cli_printf("%s = %s\r\n", argv[2], buf);
        return 0;
    }
    if (strcmp(argv[1], "set") == 0 && (argc == 3 || argc == 4)) {
        if (cfg_set(argv[2], argc == 4 ? argv[3] : "", buf, sizeof buf) != 0) {
            cli_printf("error: %s\r\n", buf);
            return CLI_FAILED;
        }
        (void)cfg_get(argv[2], buf, sizeof buf);
        cli_printf("%s = %s (not saved: 'config save')\r\n", argv[2], buf);
        return 0;
    }
    if (strcmp(argv[1], "save") == 0 && argc == 2) {
        int st = cfg_save();
        if (st != 0) {
            cli_printf("error: save failed: %s\r\n", ee_status_str((ee_status_t)st));
            LOGE("cfg", "save failed: %s", ee_status_str((ee_status_t)st));
            return CLI_FAILED;
        }
        LOGI("cfg", "saved to %s, seq %lu", cfg_source_str(cfg_info()->source),
             (unsigned long)cfg_info()->seq);
        cli_printf("saved to %s, seq %lu\r\n", cfg_source_str(cfg_info()->source),
                   (unsigned long)cfg_info()->seq);
        return 0;
    }
    if (strcmp(argv[1], "reload") == 0 && argc == 2) {
        cfg_source_t src = cfg_load();
        cli_printf("reloaded from %s, seq %lu\r\n", cfg_source_str(src), (unsigned long)cfg_info()->seq);
        return 0;
    }
    if (strcmp(argv[1], "defaults") == 0 && argc == 2) {
        cfg_defaults(&g_cfg);
        cli_printf("defaults loaded into RAM (not saved: 'config save')\r\n");
        return 0;
    }
    return CLI_USAGE;
}

static int parse_u16(const char *s, uint16_t *v)
{
    char *end;
    unsigned long x = strtoul(s, &end, 0);
    if (*s == '\0' || *end != '\0' || x > 0xFFFFu)
        return -1;
    *v = (uint16_t)x;
    return 0;
}

int cmd_eeprom(int argc, char **argv)
{
    if (argc >= 3 && argc <= 4 && strcmp(argv[1], "dump") == 0) {
        uint16_t addr, len = 64;
        if (parse_u16(argv[2], &addr) != 0 || (argc == 4 && parse_u16(argv[3], &len) != 0) || len > 256)
            return CLI_USAGE;
        uint8_t row[16];
        for (uint16_t off = 0; off < len; off += 16) {
            uint16_t n = (uint16_t)(len - off < 16 ? len - off : 16);
            ee_status_t st = ee_read((uint16_t)(addr + off), row, n);
            if (st != EE_OK) {
                cli_printf("error: %s\r\n", ee_status_str(st));
                return CLI_FAILED;
            }
            cli_printf("%04X:", (unsigned)(addr + off));
            for (uint16_t j = 0; j < n; j++)
                cli_printf(" %02X", row[j]);
            cli_printf("\r\n");
        }
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "stats") == 0) {
        const ee_stats_t *s = ee_get_stats();
        cli_printf("page writes %lu, bus errors %lu, timeouts %lu, verify errors %lu\r\n",
                   (unsigned long)s->page_writes, (unsigned long)s->bus_errors,
                   (unsigned long)s->timeouts, (unsigned long)s->verify_errors);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "wptest") == 0) {
        /* Try to write a pattern with WP held high; the device must ignore it. */
        uint8_t before[16], after[16], pattern[16];
        if (ee_read(WPTEST_ADDR, before, sizeof before) != EE_OK) {
            cli_printf("error: read failed\r\n");
            return CLI_FAILED;
        }
        for (int j = 0; j < 16; j++)
            pattern[j] = (uint8_t)(before[j] ^ 0x5A);   /* guaranteed different from the contents */
        ee_status_t st = ee_write_protected_test(WPTEST_ADDR, pattern, sizeof pattern);
        (void)ee_read(WPTEST_ADDR, after, sizeof after);
        if (st == EE_ERR_VERIFY && memcmp(before, after, sizeof before) == 0) {
            cli_printf("PASS: write with WP high was ignored, contents unchanged\r\n");
            return 0;
        }
        cli_printf("FAIL: write with WP high returned '%s', contents %s\r\n", ee_status_str(st),
                   memcmp(before, after, sizeof before) == 0 ? "unchanged" : "CHANGED");
        LOGE("ee", "write-protect test failed");
        return 0;
    }
    return CLI_USAGE;
}
