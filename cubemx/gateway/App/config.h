/* EEPROM: slot A at 0x0000, slot B at 0x0800, motor event log at 0x1000.
 * Saves alternate between the two slots so a power cut keeps the old record.
 * Only append fields to cfg_t, never reorder them. */
#ifndef APP_CONFIG_H
#define APP_CONFIG_H
#include <stddef.h>
#include <stdint.h>

#define CFG_MAGIC      0x31474643u /* "CFG1" little-endian */
#define CFG_VERSION    7u
#define CFG_SLOT_A     0x0000u
#define CFG_SLOT_B     0x0800u
#define CFG_SLOT_SIZE  0x0800u

#define CFG_ADMIN_COUNT  4
#define CFG_CAL_CHANNELS 11
#define CFG_LORA_NODES   20

typedef enum { SIM_AUTO = 0, SIM_NORMAL = 1, SIM_IOT = 2 } cfg_sim_profile_t;
typedef enum { STARTER_DOL = 0, STARTER_STAR_DELTA = 1 } cfg_starter_t;

/* Calibration channel order: va vb vc ia ib ic ai1 ai2 ai3 vbat vin. */
typedef struct {
    int32_t gain_ppm;  /* 1000000 = 1.0 */
    int32_t offset;    /* milli-units of the channel (mV or mA) */
} cfg_cal_t;

typedef struct {
    /* Cellular */
    char apn[32];
    char apn_user[24];
    char apn_pass[24];
    uint8_t sim_profile;           /* cfg_sim_profile_t */
    uint8_t _pad0[3];
    /* MQTT */
    char mqtt_host[48];
    uint16_t mqtt_port;
    uint16_t telemetry_period_s;
    /* SMS / IVRS access control */
    char admin[CFG_ADMIN_COUNT][16]; /* "+919876543210"; empty = unused */
    char sms_pin[8];                 /* empty = SMS commands disabled */
    /* Motor protection */
    uint8_t starter_mode;          /* cfg_starter_t */
    uint8_t max_starts_per_hour;
    uint16_t over_voltage_v;       /* line-to-line volts */
    uint16_t under_voltage_v;
    uint16_t imbalance_pct;
    uint16_t overload_a10;         /* full-load current, 0.1 A */
    uint16_t dry_run_a10;          /* underload threshold, 0.1 A */
    uint16_t star_delta_ms;
    uint16_t restart_delay_s;
    /* Calibration */
    cfg_cal_t cal[CFG_CAL_CHANNELS];
    /* LoRa */
    uint32_t lora_freq_hz;
    uint32_t lora_node_mask;       /* bit n-1 = node n enabled, nodes 1..20 */
    uint16_t lora_poll_s;
    /* Modbus */
    uint8_t modbus_addr;
    uint8_t modbus_parity;         /* 0 none, 1 even, 2 odd */
    uint32_t modbus_baud;
    /* Motor protection */
    uint8_t trip_class;            /* overload trip class: 5, 10, 20 or 30 (IEC 60947-4-1) */
    uint8_t auto_restart;          /* 1: restart by itself after a supply fault or dry run */
    uint16_t dry_run_delay_s;      /* underload must last this long to trip */
    uint16_t i_imbalance_pct;      /* current imbalance trip, % */
    /* Modbus */
    uint8_t modbus_role;           /* 0 slave (register map for a remote panel), 1 master (console polls) */
    uint8_t modbus_retries;        /* master: retries after a timeout or a bad frame, 0..5 */
    uint8_t modbus_stop_bits;      /* 1 or 2 (RTU wants 2 with no parity) */
    uint8_t _pad1;
    uint16_t modbus_timeout_ms;    /* master: response timeout */
    /* Modem */
    uint8_t modem_enable;          /* 1: power the EC200U and bring it online at boot */
    uint8_t _pad2[3];
    /* MQTT */
    char mqtt_user[24];
    char mqtt_pass[24];
    char mqtt_key[32];             /* HMAC-SHA-256 key for commands from the broker; empty = downlink commands off */
    uint8_t mqtt_enable;           /* 1: connect to the broker and publish (default 0: nothing leaves the device) */
    uint8_t _pad3;
    uint16_t mqtt_keepalive_s;
    uint32_t mqtt_cmd_ctr;         /* highest command counter accepted (replay protection), kept across resets */
    /* SIM profile */
    char sim_iot_match[16];        /* ICCID or IMSI prefix that marks an IoT SIM (auto profile); empty = never */
    char sim_whitelist[48];        /* IoT profile: allowed broker hosts, comma separated; empty = any */
    uint8_t sim_sms;               /* 0 per profile, 1 force on, 2 force off */
    uint8_t sim_voice;             /* 0 per profile, 1 force on, 2 force off */
    uint8_t sim_payload;           /* 0 per profile, 1 verbose, 2 compact */
    uint8_t _pad4;
    uint16_t sim_nat_s;            /* carrier NAT idle timeout, s (0 = unknown); IoT keep-alive stays 20 % below it */
    uint16_t _pad5;
    /* Wi-Fi/BT module */
    uint8_t ble_enable;            /* 1: start the ESP32 and advertise for BLE commissioning (default 0) */
    uint8_t _pad6[3];
    char ble_name[20];             /* BLE device name */
    /* Append new fields here only (see the schema rule above). */
} cfg_t;

typedef enum {
    CFG_SRC_DEFAULTS = 0, /* no valid record found */
    CFG_SRC_SLOT_A = 1,
    CFG_SRC_SLOT_B = 2,
} cfg_source_t;

typedef struct {
    cfg_source_t source;
    uint32_t seq;            /* sequence number of the loaded/saved record */
    uint16_t stored_version; /* layout version of the record that was loaded */
    uint8_t valid_slots;     /* bit0 = A valid, bit1 = B valid (at the last load) */
    uint8_t dirty;           /* RAM copy changed since load/save */
    uint32_t saves;
    int last_error;          /* ee_status_t of the last failed EEPROM access, 0 if none */
} cfg_info_t;

extern cfg_t g_cfg;

void cfg_defaults(cfg_t *c);
cfg_source_t cfg_load(void);  /* loads into g_cfg (defaults if nothing valid) */
int cfg_save(void);           /* 0 = ok, else ee_status_t */
const cfg_info_t *cfg_info(void);

/* Key table access. Return 0 on success; on failure a message is written to err. */
int cfg_set(const char *key, const char *value, char *err, size_t errlen);
int cfg_get(const char *key, char *out, size_t outlen);
int cfg_key_count(void);
const char *cfg_key_name(int index);
const char *cfg_key_help(int index);
/* Formats key i's value; secrets are shown as "***" when mask_secrets is set. */
void cfg_format(int index, char *out, size_t outlen, int mask_secrets);
const char *cfg_source_str(cfg_source_t s);

#endif
