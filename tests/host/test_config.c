#include "check.h"
#include "config.h"
#include "crc.h"
#include "fake_eeprom.h"
#include <stddef.h>

static char err[80];

static int load_is(cfg_source_t src, uint32_t seq)
{
    return cfg_load() == src && cfg_info()->seq == seq;
}

/* Writes a record by hand (as older/newer firmware would have) into a slot. */
static void put_record(uint16_t base, uint16_t version, uint16_t len, uint32_t seq, const void *payload)
{
    struct { uint32_t magic; uint16_t version, length; uint32_t seq, crc; } h =
        { CFG_MAGIC, version, len, seq, 0 };
    uint32_t c = crc32_update(0, &h, 12);
    h.crc = crc32_update(c, payload, len);
    memcpy(&fe_mem[base], &h, sizeof h);
    memcpy(&fe_mem[base + sizeof h], payload, len);
}

int main(void)
{
    cfg_t d;
    cfg_defaults(&d);

    /* Blank EEPROM -> defaults. */
    fe_reset();
    CHECK(load_is(CFG_SRC_DEFAULTS, 0));
    CHECK(memcmp(&g_cfg, &d, sizeof d) == 0);
    CHECK(g_cfg.telemetry_period_s == 300 && cfg_info()->valid_slots == 0);

    /* Save/load round trip; slots alternate A, B, A with increasing sequence numbers. */
    CHECK(cfg_set("apn", "jionet", err, sizeof err) == 0 && cfg_info()->dirty);
    CHECK(cfg_save() == 0 && cfg_info()->source == CFG_SRC_SLOT_A && cfg_info()->seq == 1);
    CHECK(!cfg_info()->dirty);
    CHECK(cfg_set("apn", "airtelgprs.com", err, sizeof err) == 0);
    CHECK(cfg_save() == 0 && cfg_info()->source == CFG_SRC_SLOT_B && cfg_info()->seq == 2);
    CHECK(cfg_save() == 0 && cfg_info()->source == CFG_SRC_SLOT_A && cfg_info()->seq == 3);
    memset(&g_cfg, 0, sizeof g_cfg);
    CHECK(load_is(CFG_SRC_SLOT_A, 3) && strcmp(g_cfg.apn, "airtelgprs.com") == 0);
    CHECK(cfg_info()->valid_slots == 3 && fe_wp == 1);

    int pages_per_save;
    {
        int before = fe_pages;
        CHECK(cfg_load() == CFG_SRC_SLOT_A);
        CHECK(cfg_save() == 0);                       /* seq 4 -> slot B */
        pages_per_save = fe_pages - before;
    }
    CHECK(pages_per_save == 18);                       /* 504-byte record + 16-byte header from 0x0800, 32-byte pages: measured 18 */
    for (int partial = 0; partial <= 1; partial++) {
        for (int k = 0; k < pages_per_save; k++) {
            cfg_load();
            uint32_t seq_before = cfg_info()->seq;
            char old_apn[32];
            strcpy(old_apn, g_cfg.apn);
            cfg_set("apn", k % 2 ? "x-new-apn-odd" : "x-new-apn-even", err, sizeof err);
            fe_power_fail_after = k;
            fe_partial = partial;
            CHECK(cfg_save() != 0);                    /* interrupted */
            fe_power_fail_after = -1;                  /* "reboot": power is back */
            cfg_source_t src = cfg_load();
            CHECK(src != CFG_SRC_DEFAULTS);
            CHECK(cfg_info()->seq == seq_before);
            CHECK(strcmp(g_cfg.apn, old_apn) == 0);
        }
    }
    /* After all that, a normal save still works and wins. */
    cfg_set("apn", "final", err, sizeof err);
    uint32_t s0 = cfg_info()->seq;
    CHECK(cfg_save() == 0);
    CHECK(cfg_load() != CFG_SRC_DEFAULTS && cfg_info()->seq == s0 + 1 && strcmp(g_cfg.apn, "final") == 0);

    /* A corrupted newest record falls back to the other slot. */
    cfg_source_t newest = cfg_load();
    uint32_t newest_seq = cfg_info()->seq;
    fe_mem[(newest == CFG_SRC_SLOT_A ? CFG_SLOT_A : CFG_SLOT_B) + 40] ^= 0x01;
    CHECK(cfg_load() != newest && cfg_info()->seq == newest_seq - 1);
    CHECK(cfg_info()->valid_slots == (newest == CFG_SRC_SLOT_A ? 2 : 1));

    /* Sequence wrap-around: 0 is newer than 0xFFFFFFFF. */
    fe_reset();
    put_record(CFG_SLOT_A, 1, sizeof d, 0xFFFFFFFFu, &d);
    put_record(CFG_SLOT_B, 1, sizeof d, 0u, &d);
    CHECK(load_is(CFG_SRC_SLOT_B, 0));

    fe_reset();
    {
        cfg_t other = d;
        for (int i = 0; i < CFG_CAL_CHANNELS; i++) other.cal[i].gain_ppm = 1234567;
        other.modbus_baud = 19200;
        put_record(CFG_SLOT_A, 1, sizeof other, 6, &other);
        CHECK(load_is(CFG_SRC_SLOT_A, 6) && g_cfg.cal[0].gain_ppm == 1234567);
    }
    cfg_t old = d;
    strcpy(old.apn, "old-apn");
    old.overload_a10 = 123;
    memset(old.cal, 0, sizeof old.cal);                /* not part of the old record */
    put_record(CFG_SLOT_A, 0, (uint16_t)offsetof(cfg_t, cal), 7, &old);
    CHECK(load_is(CFG_SRC_SLOT_A, 7) && cfg_info()->stored_version == 0);
    CHECK(strcmp(g_cfg.apn, "old-apn") == 0 && g_cfg.overload_a10 == 123);
    CHECK(g_cfg.cal[0].gain_ppm == 1000000 && g_cfg.modbus_baud == 9600 && g_cfg.lora_poll_s == 60);
    CHECK(cfg_save() == 0 && cfg_info()->source == CFG_SRC_SLOT_B && cfg_info()->seq == 8);
    CHECK(load_is(CFG_SRC_SLOT_B, 8) && cfg_info()->stored_version == CFG_VERSION);
    CHECK(g_cfg.cal[0].gain_ppm == 1000000 && strcmp(g_cfg.apn, "old-apn") == 0);

    fe_reset();
    {
        cfg_t full = d;
        full.trip_class = 30; full.auto_restart = 1; full.dry_run_delay_s = 99; full.i_imbalance_pct = 77;
        put_record(CFG_SLOT_A, 2, sizeof full, 3, &full);      /* stale non-default values first */
        CHECK(load_is(CFG_SRC_SLOT_A, 3) && g_cfg.trip_class == 30);
        cfg_t v1 = d;
        v1.modbus_baud = 38400;
        put_record(CFG_SLOT_A, 1, 328, 4, &v1);
        CHECK(load_is(CFG_SRC_SLOT_A, 4) && cfg_info()->stored_version == 1);
        CHECK(g_cfg.modbus_baud == 38400);
        CHECK(g_cfg.trip_class == 10 && g_cfg.auto_restart == 0 && g_cfg.dry_run_delay_s == 10
              && g_cfg.i_imbalance_pct == 25);
    }

    fe_reset();
    {
        cfg_t full = d;
        full.modbus_role = 1; full.modbus_retries = 5; full.modbus_stop_bits = 2; full.modbus_timeout_ms = 4000;
        put_record(CFG_SLOT_A, 3, sizeof full, 5, &full);
        CHECK(load_is(CFG_SRC_SLOT_A, 5) && g_cfg.modbus_role == 1 && g_cfg.modbus_timeout_ms == 4000);
        cfg_t v2 = d;
        v2.trip_class = 20;
        put_record(CFG_SLOT_A, 2, 336, 6, &v2);
        CHECK(load_is(CFG_SRC_SLOT_A, 6) && cfg_info()->stored_version == 2 && g_cfg.trip_class == 20);
        CHECK(g_cfg.modbus_role == 0 && g_cfg.modbus_retries == 2 && g_cfg.modbus_stop_bits == 1
              && g_cfg.modbus_timeout_ms == 500);        CHECK(g_cfg.modem_enable == 1);
        cfg_t v3 = d;
        v3.modem_enable = 0;
        put_record(CFG_SLOT_A, 3, 340, 7, &v3);   /* a v3 record has no modem_enable: default, not the 0 in our struct */
        CHECK(load_is(CFG_SRC_SLOT_A, 7) && cfg_info()->stored_version == 3 && g_cfg.modem_enable == 1);
        cfg_t v4 = d;
        v4.mqtt_enable = 1; v4.mqtt_keepalive_s = 5; v4.mqtt_cmd_ctr = 99; strcpy(v4.mqtt_key, "stale");
        put_record(CFG_SLOT_A, 4, 344, 8, &v4);   /* a v4 record (344 bytes) has no MQTT fields: defaults, not the values in our struct */
        CHECK(load_is(CFG_SRC_SLOT_A, 8) && cfg_info()->stored_version == 4 && g_cfg.mqtt_enable == 0 && g_cfg.mqtt_keepalive_s == 120
              && g_cfg.mqtt_cmd_ctr == 0 && g_cfg.mqtt_key[0] == 0 && g_cfg.modem_enable == v4.modem_enable);
        cfg_t v6 = d;
        v6.ble_enable = 1; strcpy(v6.ble_name, "stale");
        put_record(CFG_SLOT_A, 5, 504, 9, &v6);   /* a v6 record (504 bytes) has no BLE fields: BLE off, the default name */
        CHECK(load_is(CFG_SRC_SLOT_A, 9) && cfg_info()->stored_version == 5 && g_cfg.ble_enable == 0 && !strcmp(g_cfg.ble_name, "CTX-GW"));
    }

    /* A longer record from newer firmware: our part is used, the rest ignored. */
    fe_reset();
    uint8_t bigger[sizeof(cfg_t) + 24];
    memset(bigger, 0xAB, sizeof bigger);
    memcpy(bigger, &d, sizeof d);
    put_record(CFG_SLOT_A, 2, sizeof bigger, 1, bigger);
    CHECK(load_is(CFG_SRC_SLOT_A, 1) && memcmp(&g_cfg, &d, sizeof d) == 0);

    /* Bad length in a header (larger than a slot) is rejected, not read past the slot. */
    fe_reset();
    put_record(CFG_SLOT_A, 1, sizeof d, 1, &d);
    fe_mem[CFG_SLOT_A + 6] = 0x00; fe_mem[CFG_SLOT_A + 7] = 0x09;   /* 0x0900: inside the chip, larger than a slot */
    CHECK(load_is(CFG_SRC_DEFAULTS, 0));

    /* Key table. */
    fe_reset();
    cfg_load();
    char out[64];
    CHECK(cfg_set("mqtt.port", "8883", err, sizeof err) == 0 && g_cfg.mqtt_port == 8883);
    CHECK(cfg_get("mqtt.port", out, sizeof out) == 0 && strcmp(out, "8883") == 0);
    CHECK(cfg_set("mqtt.port", "0", err, sizeof err) != 0 && strstr(err, "range"));
    CHECK(cfg_set("mqtt.port", "70000", err, sizeof err) != 0);
    CHECK(cfg_set("mqtt.port", "12x", err, sizeof err) != 0 && strstr(err, "number"));
    CHECK(cfg_set("nosuch", "1", err, sizeof err) != 0 && strstr(err, "unknown"));
    CHECK(cfg_set("apn", "0123456789012345678901234567890", err, sizeof err) == 0);  /* 31 = max */
    CHECK(cfg_set("apn", "01234567890123456789012345678901", err, sizeof err) != 0 && strstr(err, "long"));
    CHECK(cfg_set("admin1", "+919876543210", err, sizeof err) == 0 && strcmp(g_cfg.admin[0], "+919876543210") == 0);
    CHECK(cfg_set("admin2", "98765-43210", err, sizeof err) != 0);
    CHECK(cfg_set("admin2", "9+8", err, sizeof err) != 0);
    CHECK(cfg_set("admin1", "", err, sizeof err) == 0 && g_cfg.admin[0][0] == 0);   /* clear */
    CHECK(cfg_set("sms.pin", "4321", err, sizeof err) == 0);
    CHECK(cfg_get("sms.pin", out, sizeof out) == 0 && strcmp(out, "***") == 0);      /* masked */
    CHECK(cfg_set("cal.ib.gain", "1002500", err, sizeof err) == 0 && g_cfg.cal[4].gain_ppm == 1002500);
    CHECK(cfg_set("cal.ib.offset", "-150", err, sizeof err) == 0 && g_cfg.cal[4].offset == -150);
    CHECK(cfg_set("cal.ib.gain", "100", err, sizeof err) != 0);
    CHECK(cfg_set("lora.nodes", "0xFFFFF", err, sizeof err) == 0 && g_cfg.lora_node_mask == 0xFFFFF);
    CHECK(cfg_set("lora.nodes", "0x100000", err, sizeof err) != 0);
    CHECK(cfg_set("sim.profile", "2", err, sizeof err) == 0 && g_cfg.sim_profile == SIM_IOT);
    /* every key formats without crashing and the names are unique */
    for (int i = 0; i < cfg_key_count(); i++) {
        cfg_format(i, out, sizeof out, 1);
        for (int j = i + 1; j < cfg_key_count(); j++)
            CHECK(strcmp(cfg_key_name(i), cfg_key_name(j)) != 0);
    }
    CHECK(cfg_key_count() == 71);   /* 6 SIM profile + 21 + 11 channels x 2 + 6 + 4 motor + 4 Modbus + 1 modem + 5 MQTT */
    return CHECK_DONE();
}
