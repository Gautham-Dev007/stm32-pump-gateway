#ifndef MODBUS_HAL_H
#define MODBUS_HAL_H

#include <stdint.h>

void modbus_hal_init(void);   /* after config_boot(): applies modbus.baud/parity/stop and the role */
void modbus_hal_task(void);   /* every main-loop pass */
/* Master: queue a request (console). Returns 0, or a negative MB_E_* value. */
int modbus_hal_request(const uint8_t *frame, uint16_t len);
void modbus_hal_print_status(void);

#endif
