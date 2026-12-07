#ifndef ESP_H
#define ESP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "at.h"
#include "rcmd.h"

#define ESP_NAME_MAX   20
#define ESP_WRITE_MAX  120     /* longest accepted write: "<PIN> <command>" */
#define ESP_REPLY_MAX  200

typedef enum {
    ES_OFF = 0,
    ES_RESET,       /* EN low */
    ES_BOOT,        /* EN high, waiting for "ready" */
    ES_PROBE,       /* AT until the module answers (it did not print ready) */
    ES_INIT,        /* ATE0, BLEINIT, BLENAME, service, advertising */
    ES_ADVERTISING,
    ES_CONNECTED,
    ES_BACKOFF,
} esp_state_t;

typedef struct {
    uint32_t resets, init_failures, connects, disconnects;
    uint32_t writes, executed, refused, bad, denied, locked, ignored;   /* ignored: not our characteristic, a descriptor, bad format */
    uint32_t replies, reply_failures;
    uint32_t health_failures;
} esp_stats_t;

typedef struct {
    void (*en)(bool run);                             /* EN pin: true = module runs */
    size_t (*write)(const void *data, size_t n, void *ctx);
    void *ctx;
} esp_ops_t;

typedef struct {
    esp_ops_t ops;
    at_t at;
    rcmd_env_t env;
    const char *pin;                                  /* SMS PIN; empty = commands off */
    char name[ESP_NAME_MAX + 1];
    esp_state_t state;
    uint32_t state_since, next_health, backoff_ms;
    uint8_t step, probes, health_miss;
    bool ready_seen, enabled, restarted, adv_failed, readvertise;
    uint8_t cmd;                                      /* progress of the command of the current step */
    int conn;
    char pending[ESP_WRITE_MAX + 1];                  /* a write waiting for the main loop */
    bool have_pending;
    uint8_t wrong_pins;
    uint32_t locked_until;
    bool locked;
    char last_failure[40];
    esp_stats_t st;
} esp_t;

void esp_init(esp_t *e, const esp_ops_t *ops, const rcmd_env_t *env, const char *pin, const char *name);
void esp_start(esp_t *e, uint32_t now);
void esp_stop(esp_t *e);
void esp_rx(esp_t *e, uint8_t b, uint32_t now);
void esp_poll(esp_t *e, uint32_t now);
const char *esp_state_str(esp_state_t s);

/* Parses "+WRITE:<conn>,<srv>,<char>,[<desc>],<len>,<value>". 0 = ok (value copied, NUL terminated), -1 = bad. */
typedef struct { int conn, srv, chr; bool has_desc; int len; char value[ESP_WRITE_MAX + 1]; } esp_write_t;
int esp_parse_write(const char *line, esp_write_t *w);

#endif
