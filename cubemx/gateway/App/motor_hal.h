#ifndef MOTOR_HAL_H
#define MOTOR_HAL_H

#include <stdint.h>

void motor_hal_init(void);   /* after config_boot() and meter_hal_start() */
void motor_hal_task(void);   /* every 10 ms */

void motor_hal_apply(void);
/* Last computed meter values (for Modbus and other readers); NULL until the first window. */
const struct meter_values_s *motor_hal_values(void);
uint32_t motor_hal_log_errors(void);
uint32_t motor_hal_events_dropped(void);

#endif
