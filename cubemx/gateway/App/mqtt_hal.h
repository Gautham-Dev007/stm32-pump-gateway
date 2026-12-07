#ifndef MQTT_HAL_H
#define MQTT_HAL_H

#include "mqtt.h"
#include "motor.h"

void mqtt_hal_init(void);                 /* after modem_hal_init() */
void mqtt_hal_task(void);                 /* every main-loop pass */
void mqtt_hal_motor_event(const motor_event_t *e);   /* start, stop, trip, ... -> ctx/<IMEI>/events */
int mqtt_hal_send_telemetry(void);        /* one telemetry message now (also used by the schedule); 0 = queued */
mqtt_t *mqtt_hal_get(void);

#endif
