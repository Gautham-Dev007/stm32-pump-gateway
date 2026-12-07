#include "config.h"
#include "crc.h"
#include "eeprom.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(cfg_t) == 528, "cfg_t layout changed: append only, then update the size");

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t length;
    uint32_t seq;
    uint32_t crc;
} cfg_hdr_t;
_Static_assert(sizeof(cfg_hdr_t) == 16, "header layout");
_Static_assert(sizeof(cfg_hdr_t) + sizeof(cfg_t) <= CFG_SLOT_SIZE, "record must fit a slot");

cfg_t g_cfg;
static cfg_info_t info;

void cfg_defaults(cfg_t *c)
{
    memset(c, 0, sizeof *c);
    strcpy(c->apn, "internet");
    c->sim_profile = SIM_AUTO;
    strcpy(c->mqtt_host, "broker.hivemq.com");
    c->mqtt_port = 1883;
    c->telemetry_period_s = 300;          /* one packet every 5 minutes */
    /* admin numbers and SMS PIN empty: remote commands disabled until commissioned */
    c->starter_mode = STARTER_DOL;
    c->max_starts_per_hour = 6;
    c->over_voltage_v = 457;              /* 415 V + 10 % */
    c->under_voltage_v = 353;             /* 415 V - 15 % */
    c->imbalance_pct = 10;
    c->overload_a10 = 100;                /* 10.0 A full-load current: set per motor */
    c->dry_run_a10 = 30;                  /* 3.0 A */
    c->star_delta_ms = 7000;
    c->restart_delay_s = 180;
    c->trip_class = 10;
    c->auto_restart = 0;
    c->dry_run_delay_s = 10;
    c->i_imbalance_pct = 25;
    c->modbus_role = 0;
    c->modbus_retries = 2;
    c->modbus_stop_bits = 1;
    c->modbus_timeout_ms = 500;
    c->modem_enable = 1;
    c->mqtt_enable = 0;                   /* telemetry leaves the device only when it is switched on */
    c->mqtt_keepalive_s = 120;
    /* SIM profile: all zero / empty = auto, no carrier data built in */
    for (int i = 0; i < CFG_CAL_CHANNELS; i++) {
        c->cal[i].gain_ppm = 1000000;
        c->cal[i].offset = 0;
    }
    c->lora_freq_hz = 865062500u;         /* IN865 band, first default channel */
    c->lora_node_mask = (1u << CFG_LORA_NODES) - 1u;
    c->lora_poll_s = 60;
    strcpy(c->ble_name, "CTX-GW");
    c->modbus_addr = 1;
    c->modbus_parity = 0;
    c->modbus_baud = 9600;
}

static uint32_t record_crc(const cfg_hdr_t *h, const void *payload, uint16_t len)
{
    uint32_t crc = crc32_update(0, h, offsetof(cfg_hdr_t, crc));
    return crc32_update(crc, payload, len);
}

static int read_slot(uint16_t base, cfg_hdr_t *h, cfg_t *c)
{
    static uint8_t buf[CFG_SLOT_SIZE - sizeof(cfg_hdr_t)];
    int st = ee_read(base, h, sizeof *h);
    if (st != EE_OK) {
        info.last_error = st;
        return 0;
    }
    if (h->magic != CFG_MAGIC || h->length == 0 || h->length > sizeof buf)
        return 0;
    st = ee_read((uint16_t)(base + sizeof *h), buf, h->length);
    if (st != EE_OK) {
        info.last_error = st;
        return 0;
    }
    if (record_crc(h, buf, h->length) != h->crc)
        return 0;
    cfg_defaults(c);
    memcpy(c, buf, h->length < sizeof *c ? h->length : sizeof *c);
    return 1;
}

/* Sequence comparison that survives wrap-around. */
static int seq_newer(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}

cfg_source_t cfg_load(void)
{
    static cfg_t a, b;
    cfg_hdr_t ha, hb;
    int va = read_slot(CFG_SLOT_A, &ha, &a);
    int vb = read_slot(CFG_SLOT_B, &hb, &b);
    info.valid_slots = (uint8_t)((va ? 1 : 0) | (vb ? 2 : 0));
    info.dirty = 0;
    if (va && (!vb || seq_newer(ha.seq, hb.seq))) {
        g_cfg = a;
        info.source = CFG_SRC_SLOT_A;
        info.seq = ha.seq;
        info.stored_version = ha.version;
    } else if (vb) {
        g_cfg = b;
        info.source = CFG_SRC_SLOT_B;
        info.seq = hb.seq;
        info.stored_version = hb.version;
    } else {
        cfg_defaults(&g_cfg);
        info.source = CFG_SRC_DEFAULTS;
        info.seq = 0;
        info.stored_version = 0;
    }
    return info.source;
}

int cfg_save(void)
{
    cfg_hdr_t h = {
        .magic = CFG_MAGIC,
        .version = CFG_VERSION,
        .length = sizeof(cfg_t),
        .seq = info.seq + 1,
    };
    h.crc = record_crc(&h, &g_cfg, sizeof g_cfg);
    /* Write to the slot that does not hold the current record. */
    cfg_source_t target = info.source == CFG_SRC_SLOT_A ? CFG_SRC_SLOT_B : CFG_SRC_SLOT_A;
    uint16_t base = target == CFG_SRC_SLOT_A ? CFG_SLOT_A : CFG_SLOT_B;
    /* Payload first, header last: an interrupted save leaves the old header's CRC mismatching. */
    int st = ee_write((uint16_t)(base + sizeof h), &g_cfg, sizeof g_cfg);
    if (st == EE_OK)
        st = ee_write(base, &h, sizeof h);
    if (st != EE_OK) {
        info.last_error = st;
        return st;
    }
    info.source = target;
    info.seq = h.seq;
    info.stored_version = CFG_VERSION;
    info.valid_slots |= (uint8_t)(target == CFG_SRC_SLOT_A ? 1 : 2);
    info.dirty = 0;
    info.saves++;
    return 0;
}

const cfg_info_t *cfg_info(void)
{
    return &info;
}

const char *cfg_source_str(cfg_source_t s)
{
    switch (s) {
    case CFG_SRC_SLOT_A: return "slot A";
    case CFG_SRC_SLOT_B: return "slot B";
    default: return "defaults (no valid record)";
    }
}

/* ---------------------------------- key table ---------------------------------------------- */

typedef enum { T_STR, T_SECRET, T_PHONE, T_U8, T_U16, T_U32, T_I32 } ktype_t;

typedef struct {
    const char *name;
    ktype_t type;
    uint16_t offset;
    uint16_t size;   /* bytes for strings */
    int32_t min, max;
    const char *help;
} key_t_;

#define F(field) offsetof(cfg_t, field), sizeof(((cfg_t *)0)->field)
#define CAL(i, ch)                                                                              \
    {"cal." ch ".gain", T_I32, offsetof(cfg_t, cal[i].gain_ppm), 4, 500000, 2000000,          \
     "gain, ppm (1000000 = 1.0)"},                                                             \
    {"cal." ch ".offset", T_I32, offsetof(cfg_t, cal[i].offset), 4, -100000, 100000,         \
     "offset, mV or mA"}

static const key_t_ keys[] = {
    {"apn", T_STR, F(apn), 0, 0, "access point name"},
    {"apn.user", T_STR, F(apn_user), 0, 0, "APN user name"},
    {"apn.pass", T_SECRET, F(apn_pass), 0, 0, "APN password"},
    {"sim.profile", T_U8, F(sim_profile), 0, 2, "0 auto, 1 normal SIM, 2 IoT SIM"},
    {"mqtt.host", T_STR, F(mqtt_host), 0, 0, "MQTT broker host"},
    {"mqtt.port", T_U16, F(mqtt_port), 1, 65535, "MQTT broker port"},
    {"mqtt.enable", T_U8, F(mqtt_enable), 0, 1, "1 connect to the broker and publish telemetry"},
    {"mqtt.user", T_STR, F(mqtt_user), 0, 0, "MQTT user name (empty = none)"},
    {"mqtt.pass", T_SECRET, F(mqtt_pass), 0, 0, "MQTT password"},
    {"mqtt.key", T_SECRET, F(mqtt_key), 0, 0, "key for commands over MQTT (HMAC-SHA-256; empty = off)"},
    {"sim.iot_match", T_STR, F(sim_iot_match), 0, 0, "ICCID/IMSI prefix of an IoT SIM (auto profile)"},
    {"sim.whitelist", T_STR, F(sim_whitelist), 0, 0, "IoT profile: allowed broker hosts, comma separated"},
    {"sim.sms", T_U8, F(sim_sms), 0, 2, "0 per profile, 1 force SMS on, 2 off"},
    {"sim.voice", T_U8, F(sim_voice), 0, 2, "0 per profile, 1 force voice on, 2 off"},
    {"sim.payload", T_U8, F(sim_payload), 0, 2, "0 per profile, 1 verbose, 2 compact telemetry"},
    {"sim.nat", T_U16, F(sim_nat_s), 0, 3600, "carrier NAT idle timeout, s (0 unknown)"},
    {"mqtt.keepalive", T_U16, F(mqtt_keepalive_s), 10, 3600, "MQTT keep-alive, s"},
    {"telemetry.period", T_U16, F(telemetry_period_s), 10, 43200, "seconds between telemetry packets"},
    {"admin1", T_PHONE, offsetof(cfg_t, admin[0]), 16, 0, 0, "admin phone number"},
    {"admin2", T_PHONE, offsetof(cfg_t, admin[1]), 16, 0, 0, "admin phone number"},
    {"admin3", T_PHONE, offsetof(cfg_t, admin[2]), 16, 0, 0, "admin phone number"},
    {"admin4", T_PHONE, offsetof(cfg_t, admin[3]), 16, 0, 0, "admin phone number"},
    {"sms.pin", T_SECRET, F(sms_pin), 0, 0, "PIN required in SMS commands (empty = off)"},
    {"motor.starter", T_U8, F(starter_mode), 0, 1, "0 DOL, 1 star-delta"},
    {"motor.max_starts", T_U8, F(max_starts_per_hour), 1, 30, "starts per hour"},
    {"motor.ov", T_U16, F(over_voltage_v), 300, 600, "over-voltage trip, V"},
    {"motor.uv", T_U16, F(under_voltage_v), 200, 450, "under-voltage trip, V"},
    {"motor.imbalance", T_U16, F(imbalance_pct), 2, 50, "imbalance trip, %"},
    {"motor.flc", T_U16, F(overload_a10), 5, 2000, "full-load current, 0.1 A"},
    {"motor.dryrun", T_U16, F(dry_run_a10), 0, 2000, "dry-run current, 0.1 A (0 = off)"},
    {"motor.sd_time", T_U16, F(star_delta_ms), 1000, 30000, "star-delta change-over, ms"},
    {"motor.restart", T_U16, F(restart_delay_s), 0, 3600, "restart delay, s"},
    {"motor.class", T_U8, F(trip_class), 5, 30, "overload trip class (5, 10, 20, 30)"},
    {"motor.auto", T_U8, F(auto_restart), 0, 1, "1 = auto restart after supply fault / dry run"},
    {"motor.dry_delay", T_U16, F(dry_run_delay_s), 1, 600, "dry-run trip delay, s"},
    {"motor.iimbalance", T_U16, F(i_imbalance_pct), 5, 100, "current imbalance trip, %"},
    CAL(0, "va"), CAL(1, "vb"), CAL(2, "vc"), CAL(3, "ia"), CAL(4, "ib"), CAL(5, "ic"),
    CAL(6, "ai1"), CAL(7, "ai2"), CAL(8, "ai3"), CAL(9, "vbat"), CAL(10, "vin"),
    {"lora.freq", T_U32, F(lora_freq_hz), 865000000, 867000000, "LoRa frequency, Hz (IN865)"},
    {"lora.nodes", T_U32, F(lora_node_mask), 0, (1 << CFG_LORA_NODES) - 1,
     "enabled nodes, bit n-1 = node n"},
    {"lora.poll", T_U16, F(lora_poll_s), 5, 3600, "node poll period, s"},
    {"ble.enable", T_U8, F(ble_enable), 0, 1, "1 = start the ESP32 and advertise for BLE commissioning"},
    {"ble.name", T_STR, F(ble_name), 0, 0, "BLE device name (letters, digits, space, - _)"},
    {"modbus.addr", T_U8, F(modbus_addr), 1, 247, "Modbus slave address"},
    {"modbus.parity", T_U8, F(modbus_parity), 0, 2, "0 none, 1 even, 2 odd"},
    {"modbus.baud", T_U32, F(modbus_baud), 1200, 115200, "Modbus baud rate"},
    {"modbus.role", T_U8, F(modbus_role), 0, 1, "0 slave (register map), 1 master (modbus command)"},
    {"modbus.retries", T_U8, F(modbus_retries), 0, 5, "master retries"},
    {"modbus.stop", T_U8, F(modbus_stop_bits), 1, 2, "stop bits (use 2 with no parity)"},
    {"modbus.timeout", T_U16, F(modbus_timeout_ms), 50, 5000, "master response timeout, ms"},
    {"modem.enable", T_U8, F(modem_enable), 0, 1, "1 power the EC200U modem at boot, 0 keep it off"},
};

#define KEY_COUNT ((int)(sizeof keys / sizeof keys[0]))

int cfg_key_count(void) { return KEY_COUNT; }
const char *cfg_key_name(int i) { return i >= 0 && i < KEY_COUNT ? keys[i].name : NULL; }
const char *cfg_key_help(int i) { return i >= 0 && i < KEY_COUNT ? keys[i].help : NULL; }

static int find_key(const char *name)
{
    for (int i = 0; i < KEY_COUNT; i++)
        if (strcmp(keys[i].name, name) == 0)
            return i;
    return -1;
}

void cfg_format(int i, char *out, size_t n, int mask_secrets)
{
    const key_t_ *k = &keys[i];
    const uint8_t *p = (const uint8_t *)&g_cfg + k->offset;
    switch (k->type) {
    case T_SECRET:
        if (mask_secrets) {
            snprintf(out, n, "%s", p[0] ? "***" : "");
            break;
        }
        /* fall through */
    case T_STR:
    case T_PHONE:
        snprintf(out, n, "%.*s", (int)k->size, (const char *)p);
        break;
    case T_U8: snprintf(out, n, "%u", (unsigned)*p); break;
    case T_U16: { uint16_t v; memcpy(&v, p, 2); snprintf(out, n, "%u", (unsigned)v); break; }
    case T_U32: { uint32_t v; memcpy(&v, p, 4); snprintf(out, n, "%lu", (unsigned long)v); break; }
    case T_I32: { int32_t v; memcpy(&v, p, 4); snprintf(out, n, "%ld", (long)v); break; }
    }
}

int cfg_get(const char *key, char *out, size_t n)
{
    int i = find_key(key);
    if (i < 0)
        return -1;
    cfg_format(i, out, n, 1);
    return 0;
}

static int parse_int(const char *s, long long *v)
{
    char *end;
    if (*s == '\0')
        return -1;
    *v = strtoll(s, &end, 0);
    return *end == '\0' ? 0 : -1;
}

int cfg_set(const char *key, const char *value, char *err, size_t errlen)
{
    int i = find_key(key);
    if (i < 0) {
        snprintf(err, errlen, "unknown key '%s'", key);
        return -1;
    }
    const key_t_ *k = &keys[i];
    uint8_t *p = (uint8_t *)&g_cfg + k->offset;
    if (k->type == T_STR || k->type == T_SECRET || k->type == T_PHONE) {
        size_t len = strlen(value);
        if (len >= k->size) {
            snprintf(err, errlen, "too long (max %u characters)", (unsigned)(k->size - 1));
            return -1;
        }
        if (k->type == T_PHONE)
            for (size_t j = 0; j < len; j++)
                if (!((value[j] >= '0' && value[j] <= '9') || (j == 0 && value[j] == '+'))) {
                    snprintf(err, errlen, "phone number: digits with optional leading +");
                    return -1;
                }
        memset(p, 0, k->size);
        memcpy(p, value, len);
    } else {
        long long v;
        if (parse_int(value, &v) != 0) {
            snprintf(err, errlen, "not a number");
            return -1;
        }
        if (v < k->min || v > k->max) {
            snprintf(err, errlen, "out of range %ld..%ld", (long)k->min, (long)k->max);
            return -1;
        }
        if (k->type == T_U8) {
            *p = (uint8_t)v;
        } else if (k->type == T_U16) {
            uint16_t x = (uint16_t)v;
            memcpy(p, &x, 2);
        } else if (k->type == T_U32) {
            uint32_t x = (uint32_t)v;
            memcpy(p, &x, 4);
        } else {
            int32_t x = (int32_t)v;
            memcpy(p, &x, 4);
        }
    }
    info.dirty = 1;
    return 0;
}
