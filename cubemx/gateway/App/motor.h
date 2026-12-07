#ifndef MOTOR_H
#define MOTOR_H

#include <stdint.h>

typedef enum {
    MS_IDLE = 0, MS_STARTING, MS_RUNNING, MS_STOPPING, MS_TRIPPED, MS_LOCKOUT
} motor_state_t;

typedef enum {
    MT_NONE = 0,
    MT_OVER_VOLTAGE,
    MT_UNDER_VOLTAGE,
    MT_PHASE_LOSS,
    MT_V_IMBALANCE,
    MT_I_IMBALANCE,
    MT_OVERLOAD,
    MT_DRY_RUN,
    MT_CONTACTOR,      /* current flows with every contactor open (welded contact) */
    MT_NO_DATA,        /* measurements stopped arriving while the motor was on */
    MT_I_PHASE_LOSS,   /* one line current near zero while the others are loaded */
    MT_COUNT
} motor_trip_t;

typedef enum {
    EV_START = 1, EV_STOP, EV_TRIP, EV_LOCKOUT, EV_RESET, EV_AUTO_START, EV_RUNNING
} motor_ev_type_t;

/* Relay output bits. */
#define MOTOR_RLY_MAIN  0x1u
#define MOTOR_RLY_STAR  0x2u
#define MOTOR_RLY_DELTA 0x4u

/* Start refusals. */
typedef enum {
    MR_OK = 0, MR_BUSY, MR_TRIPPED, MR_LOCKOUT, MR_NO_DATA, MR_SUPPLY, MR_RESTART_DELAY,
    MR_MAX_STARTS, MR_THERMAL
} motor_result_t;

/* One measurement window (the meter's 10-cycle aggregate, about every 200 ms). */
typedef struct {
    int32_t vll_mv[3];   /* line-to-line RMS L1-L2, L2-L3, L3-L1 */
    int32_t i_ma[3];     /* line currents RMS */
    uint32_t freq_mhz;
} motor_meas_t;

typedef struct {
    uint8_t type;        /* motor_ev_type_t */
    uint8_t cause;       /* motor_trip_t (trips, lockouts) */
    uint8_t state;       /* state when it happened */
    uint8_t thermal_pct; /* thermal model, % of trip level (capped at 255) */
    uint32_t t_ms;
    motor_meas_t meas;   /* readings at the time */
} motor_event_t;

typedef void (*motor_event_cb_t)(const motor_event_t *e);

typedef struct {
    motor_state_t state;
    motor_trip_t cause;          /* last trip / lockout cause */
    uint8_t relays;
    uint16_t thermal_permille;   /* thermal capacity used, 1000 = trip */
    uint8_t starts_last_hour;
    uint32_t restart_wait_ms;    /* time left before a start is allowed (0 = allowed) */
    uint8_t trips_last_hour;
    uint8_t have_data;
    motor_meas_t meas;           /* last window */
} motor_status_t;

void motor_init(uint32_t now_ms, motor_event_cb_t cb, int was_running);
/* Call often (every 10 ms). m = a new measurement window, or NULL if none since the last call. */
void motor_tick(uint32_t now_ms, const motor_meas_t *m);
motor_result_t motor_start(uint32_t now_ms);
void motor_stop(uint32_t now_ms);
motor_result_t motor_reset(uint32_t now_ms);   /* TRIPPED/LOCKOUT -> IDLE */
uint8_t motor_relays(void);

uint8_t motor_safe_relays(uint8_t r);
void motor_status(motor_status_t *out);

int motor_auto_restartable(motor_trip_t c);

const char *motor_state_str(motor_state_t s);
const char *motor_trip_str(motor_trip_t t);
const char *motor_result_str(motor_result_t r);
const char *motor_event_str(motor_ev_type_t e);

/* Timing constants (ms), exposed for tests and docs. */
#define MOTOR_OV_DELAY_MS        2000u
#define MOTOR_UV_DELAY_MS        3000u
#define MOTOR_PHASE_LOSS_MS      1000u
#define MOTOR_IMBALANCE_MS       5000u
#define MOTOR_DEAD_TIME_MS       100u   /* star off -> delta on */
#define MOTOR_DOL_START_MAX_MS   10000u
#define MOTOR_STOP_CHECK_MS      2000u
#define MOTOR_CONTACTOR_MS       2000u
#define MOTOR_NO_DATA_MS         1000u
#define MOTOR_TRIP_LIMIT         3u     /* motor-side trips within an hour -> lockout */
#define MOTOR_HOT_COLD_RATIO     0.85f  /* thermal capacity used running at FLC = 1 - 0.85 = 15 % */

#endif
