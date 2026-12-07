#ifndef MODEM_H
#define MODEM_H

#include <stdbool.h>
#include <stdint.h>

#include "at.h"

typedef enum {
    MDM_OFF = 0,
    MDM_POWER_ON,
    MDM_BOOTING,
    MDM_PROBE,
    MDM_INIT,
    MDM_SIM,
    MDM_REG,
    MDM_PDP,
    MDM_ONLINE,
    MDM_RESETTING,    /* recovery level 2: AT+CFUN=1,1 or RESET_N */
    MDM_POWER_CYCLE,  /* recovery level 3: power off, wait, power on */
    MDM_BACKOFF,      /* everything failed: wait, then start over */
    MDM_STOPPED,      /* disabled by the user (modem stop) */
} mdm_state_t;

typedef struct {
    void (*pwr_en)(bool on);            /* VBAT supply / load switch */
    void (*pwrkey)(bool pressed);       /* true = PWRKEY pulled low */
    void (*reset_n)(bool asserted);     /* true = RESET_N pulled low */
    bool (*status_on)(void);            /* STATUS pin: true = module is on */
    size_t (*write)(const void *data, size_t len, void *ctx);   /* UART TX */
    void *ctx;
} mdm_ops_t;

/* Timing (ms). The defaults follow the Quectel EC200U hardware design; tests may shorten them. */
typedef struct {
    uint32_t vbat_settle;       /* VBAT stable before PWRKEY: 500 (manual: >= 30 ms) */
    uint32_t pwrkey_on;         /* PWRKEY low to power on: 2500 (hardware design: at least 2 s) */
    uint32_t status_wait;       /* wait for STATUS after the pulse: 10000 */
    uint32_t boot_wait;         /* after STATUS: time for the AT port (UART active about 4 s after PWRKEY) */
    uint32_t pwrkey_off;        /* PWRKEY low to power off: 3500 (hardware design: at least 3 s) */
    uint32_t off_wait;          /* wait for STATUS after a power-off: 65000 (AT manual: force VBAT off after 65 s) */
    uint32_t vbat_off;          /* VBAT off before the next power on: 2000 */
    uint32_t reset_pulse;       /* RESET_N low: 300 (hardware design: at least 100 ms) */
    uint32_t reg_timeout;       /* give up waiting for registration: 120000 */
    uint32_t pdp_timeout;       /* QIACT may take up to 150 s per the manual: 160000 */
    uint32_t sim_wait;          /* SIM not ready yet: retry for 20000 */
    uint32_t health_period;     /* ONLINE: CSQ and registration check: 30000 */
    uint32_t backoff_min, backoff_max;   /* 30000 .. 600000 */
} mdm_timing_t;

typedef struct {
    mdm_state_t state;
    uint32_t state_since;
    char imei[20], imsi[20], iccid[24], oper[24], ip[20], fw[32];
    int csq;                    /* 0..31, 99 unknown */
    int creg, cereg;            /* last registration status of each domain, -1 unknown */
    int act;                    /* access technology from COPS (7 = LTE) or -1 */
    bool sim_ready;
    bool registered;
    bool pdp_active;
    uint8_t retry_level;        /* 0 none, 1 step retried, 2 reset, 3 power cycle */
    uint32_t power_ons, resets, power_cycles, failures, ladder_resets;
    uint32_t online_since;      /* ms, 0 = not online */
    int last_error;             /* +CME ERROR code of the last failing command, 0 if none */
    const char *last_failure;   /* short text, NULL if none */
} mdm_status_t;

typedef struct modem modem_t;
struct modem {
    mdm_ops_t ops;
    mdm_timing_t t;
    at_t at;
    mdm_status_t st;
    char apn[32], user[24], pass[24];
    uint32_t now;
    /* step machine */
    uint8_t step, tries, attempts;      /* tries: this step; attempts: this ladder level */
    bool cmd_out, cmd_done;
    at_result_t res;
    int res_code;
    char rsp[AT_RSP_MAX];
    uint32_t next_at;                   /* earliest time for the next action */
    uint32_t phase_start;
    uint32_t backoff;
    bool rdy_seen, enabled;
    bool at_alive;                      /* the last command was answered: AT+CFUN=1,1 is possible */
    uint8_t pending_reg_urc;
    bool deact_pending;                 /* a +QIURC pdpdeact arrived: AT+QIDEACT first */
};

void modem_init(modem_t *m, const mdm_ops_t *ops, const mdm_timing_t *timing);   /* timing NULL = defaults */
void modem_default_timing(mdm_timing_t *t);
void modem_set_apn(modem_t *m, const char *apn, const char *user, const char *pass);
void modem_start(modem_t *m);         /* power on and bring up (idempotent) */
void modem_stop(modem_t *m);          /* power the modem off cleanly and stay off */
void modem_rx(modem_t *m, uint8_t byte, uint32_t now_ms);
void modem_poll(modem_t *m, uint32_t now_ms);
bool modem_online(const modem_t *m);
const char *modem_state_str(mdm_state_t s);
/* Queue an application command (SMS, MQTT) on the engine: only while ONLINE or later. */
int modem_at_submit(modem_t *m, const at_cmd_t *c);
/* The data link is bad although the modem thinks it is up (MQTT: +QMTSTAT 2): deactivate and activate the context again. */
void modem_data_reset(modem_t *m);

#endif
