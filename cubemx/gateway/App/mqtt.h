/* Downlink on ctx/<IMEI>/cmd: "<counter> <hmac-sha256 hex> <command>" */
#ifndef MQTT_H
#define MQTT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "at.h"
#include "rcmd.h"

#define MQTT_QUEUE        24
#define MQTT_PAYLOAD_MAX  240
#define MQTT_SUFFIX_MAX   24
#define MQTT_ROOT_MAX     32     /* "ctx/" + 15-digit IMEI + NUL, with room */
#define MQTT_RECV_MAX     200

typedef struct {
    bool enable;
    const char *host;
    uint16_t port;
    const char *user, *pass;          /* empty = none */
    const char *key;                  /* HMAC key for downlink commands; empty = downlink off */
    uint16_t keepalive;
    uint32_t cmd_ctr;                 /* highest command counter accepted so far (from the settings) */
} mqtt_cfg_t;

typedef struct {
    char suffix[MQTT_SUFFIX_MAX];
    char payload[MQTT_PAYLOAD_MAX + 1];
    uint16_t len;
    uint8_t retain, prio, fails;
    uint32_t queued_ms;
} mqtt_msg_t;

typedef struct {
    uint32_t connects, connect_fail, link_lost, published, publish_failed, queued, dropped, bad_config;
    uint32_t bytes_published;   /* payload bytes of the messages the module confirmed (result 0) */
    uint32_t cmd_ok, cmd_refused, cmd_bad_auth, cmd_replay, cmd_bad_format, cmd_disabled, recv_dropped, recv_other;
} mqtt_stats_t;

typedef enum {
    MQ_IDLE = 0,    /* modem not online, or MQTT disabled */
    MQ_CFG,
    MQ_OPEN, MQ_OPEN_WAIT,
    MQ_CONN, MQ_CONN_WAIT,
    MQ_SUB, MQ_SUB_WAIT,
    MQ_READY,
    MQ_CLOSE, MQ_CLOSE_WAIT,
    MQ_BACKOFF,
} mqtt_state_t;

typedef struct mqtt mqtt_t;
struct mqtt {
    /* inputs, set once */
    at_t *at;
    const mqtt_cfg_t *cfg;
    const char *imei;
    bool (*online)(void *ctx);
    size_t (*status_json)(char *out, size_t n, void *ctx);    /* retained "online" status published after each connect */
    bool (*store_ctr)(uint32_t ctr, void *ctx);               /* make the counter permanent (EEPROM); false = could not */
    void (*data_reset)(void *ctx);                            /* the data context must be activated again */
    rcmd_env_t env;
    void *ctx;
    /* state */
    mqtt_state_t state;
    uint8_t step, phase, tries;
    bool cmd_out, cmd_done, was_online;
    at_result_t res;
    int res_code;
    uint32_t now, next_at, deadline, backoff_ms, ready_since;
    char root[MQTT_ROOT_MAX];
    char last_error[48];
    /* async results (set by the URC handler) */
    bool f_open, f_conn, f_sub, f_pub, f_close, f_stat;
    int open_res, conn_res, conn_ret, sub_res, sub_val, pub_res, pub_id, stat_err;
    uint16_t msgid, sub_id;
    bool want_data_reset;
    /* queue */
    mqtt_msg_t q[MQTT_QUEUE];
    uint8_t n;
    /* downlink */
    char recv[MQTT_RECV_MAX + 1];
    bool recv_pending;
    uint32_t last_ctr;
    mqtt_stats_t st;
    uint32_t event_seq;
    char last_event[64];
};

void mqtt_init(mqtt_t *s, at_t *at, const mqtt_cfg_t *cfg, const char *imei, bool (*online)(void *),
               size_t (*status_json)(char *, size_t, void *), const rcmd_env_t *env,
               bool (*store_ctr)(uint32_t, void *), void (*data_reset)(void *), void *ctx);
void mqtt_poll(mqtt_t *s, uint32_t now_ms);
/* The URC handler for every line that starts with "+QMT". */
void mqtt_on_urc(mqtt_t *s, const char *line);

int mqtt_publish(mqtt_t *s, const char *suffix, const char *payload, bool retain, uint8_t prio, uint32_t now_ms);
bool mqtt_connected(const mqtt_t *s);

int32_t mqtt_slot(const char *rtc, uint32_t period_s);
const char *mqtt_state_str(mqtt_state_t s);

#endif
