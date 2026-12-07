#include "motor_hal.h"
#include "sms_hal.h"
#include "mqtt_hal.h"

#include <stdio.h>

#include "board.h"
#include "config.h"
#include "leds.h"
#include "log.h"
#include "meter.h"
#include "meter_hal.h"
#include "motor.h"
#include "motor_log.h"
#include "sys.h"

#define EVQ_LEN 16u

static motor_event_t evq[EVQ_LEN];
static uint8_t evq_head, evq_tail;
static uint32_t ev_dropped, log_errors;
static uint32_t last_seq;
static uint8_t have_seq, out_relays = 0xFF;
static meter_values_t last_values;
static uint8_t have_values;

static void on_event(const motor_event_t *e)
{
    uint8_t next = (uint8_t)((evq_head + 1u) % EVQ_LEN);
    if (next == evq_tail) {
        ev_dropped++;
        return;
    }
    evq[evq_head] = *e;
    evq_head = next;
}

static void drive(uint8_t r)
{
    r = motor_safe_relays(r);   /* interlock again, right at the outputs */
    if (r == out_relays) {
        return;
    }

    if (!(r & MOTOR_RLY_STAR)) HAL_GPIO_WritePin(RLY_STAR_GPIO_Port, RLY_STAR_Pin, GPIO_PIN_RESET);
    if (!(r & MOTOR_RLY_DELTA)) HAL_GPIO_WritePin(RLY_DELTA_GPIO_Port, RLY_DELTA_Pin, GPIO_PIN_RESET);
    if (!(r & MOTOR_RLY_MAIN)) HAL_GPIO_WritePin(RLY_MAIN_GPIO_Port, RLY_MAIN_Pin, GPIO_PIN_RESET);
    if (r & MOTOR_RLY_MAIN) HAL_GPIO_WritePin(RLY_MAIN_GPIO_Port, RLY_MAIN_Pin, GPIO_PIN_SET);
    if (r & MOTOR_RLY_STAR) HAL_GPIO_WritePin(RLY_STAR_GPIO_Port, RLY_STAR_Pin, GPIO_PIN_SET);
    if (r & MOTOR_RLY_DELTA) HAL_GPIO_WritePin(RLY_DELTA_GPIO_Port, RLY_DELTA_Pin, GPIO_PIN_SET);
    out_relays = r;
    LOGI("motor", "relays MAIN=%u STAR=%u DELTA=%u", (unsigned)(r & 1u), (unsigned)((r >> 1) & 1u),
         (unsigned)((r >> 2) & 1u));
}

static void fault_led(void)
{
    motor_status_t st;
    motor_status(&st);
    leds_set(LED_ID_FAULT, st.state == MS_LOCKOUT ? LED_FAST : st.state == MS_TRIPPED ? LED_SLOW : LED_OFF);
}

static void drain_one(void)
{
    if (evq_tail == evq_head) {
        return;
    }
    const motor_event_t *e = &evq[evq_tail];
    char a[12], v[12];
    int32_t imax = e->meas.i_ma[0];
    for (int p = 1; p < 3; p++) if (e->meas.i_ma[p] > imax) imax = e->meas.i_ma[p];
    (void)meter_fmt_milli(imax, a, sizeof a);
    (void)meter_fmt_milli(e->meas.vll_mv[0], v, sizeof v);
    if (e->type == EV_TRIP || e->type == EV_LOCKOUT) {
        char alarm[96];
        snprintf(alarm, sizeof alarm, "ALARM %s: %s. %s V, %s A, th %u%%", motor_event_str((motor_ev_type_t)e->type),
                 motor_trip_str((motor_trip_t)e->cause), v, a, (unsigned)e->thermal_pct);
        sms_hal_alarm(alarm);
        LOGW("motor", "%s: %s (state %s, thermal %u%%, Vab %s V, Imax %s A)", motor_event_str((motor_ev_type_t)e->type),
             motor_trip_str((motor_trip_t)e->cause), motor_state_str((motor_state_t)e->state),
             (unsigned)e->thermal_pct, v, a);
    } else {
        LOGI("motor", "%s (state %s, thermal %u%%, Vab %s V, Imax %s A)", motor_event_str((motor_ev_type_t)e->type),
             motor_state_str((motor_state_t)e->state), (unsigned)e->thermal_pct, v, a);
    }
    mqtt_hal_motor_event(e);
    char rtc[24];
    if (!sys_rtc_get(rtc, sizeof rtc)) rtc[0] = '\0';
    int st = mlog_append(e, rtc);
    if (st != 0) {
        log_errors++;
        LOGE("motor", "event log write failed (%d)", st);
    }
    evq_tail = (uint8_t)((evq_tail + 1u) % EVQ_LEN);
    fault_led();
}

void motor_hal_init(void)
{
    drive(0);
    int n = mlog_init();
    int resume = mlog_was_running();
    motor_init(HAL_GetTick(), on_event, resume);
    LOGI("motor", "%s starter, FLC %u.%u A, class %u, %d logged events%s",
         g_cfg.starter_mode == STARTER_STAR_DELTA ? "star-delta" : "DOL",
         (unsigned)(g_cfg.overload_a10 / 10u), (unsigned)(g_cfg.overload_a10 % 10u),
         (unsigned)g_cfg.trip_class, n,
         resume ? (g_cfg.auto_restart ? ", was running: auto restart after the restart delay"
                                      : ", was running: motor.auto is off, stays stopped")
                : "");
}

void motor_hal_task(void)
{
    uint32_t now = HAL_GetTick();
    meter_window_t w;
    motor_meas_t x, *px = NULL;
    if (meter_snapshot(&w) && (!have_seq || w.seq != last_seq)) {
        have_seq = 1;
        last_seq = w.seq;
        meter_values_t v;
        meter_compute(&w, meter_hal_vrefint_cal(), g_cfg.cal, &v);
        last_values = v;
        have_values = 1;
        for (int p = 0; p < 3; p++) {
            x.vll_mv[p] = v.vll[p];
            x.i_ma[p] = v.value[MTR_IA + p];
        }
        x.freq_mhz = v.freq_mhz;
        px = &x;
    }
    motor_tick(now, px);
    drive(motor_relays());   /* outputs first ... */
    drain_one();             /* ... then the slow part */
}

void motor_hal_apply(void) { drive(motor_relays()); }

const struct meter_values_s *motor_hal_values(void) { return have_values ? &last_values : NULL; }

uint32_t motor_hal_log_errors(void) { return log_errors; }
uint32_t motor_hal_events_dropped(void) { return ev_dropped; }
