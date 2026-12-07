#ifndef MODEM_HAL_H
#define MODEM_HAL_H

#include "modem.h"

void modem_hal_init(void);   /* after config_boot(): applies the APN and, if modem.enable, starts the bring-up */
void modem_hal_task(void);   /* every main-loop pass */
modem_t *modem_hal_get(void);

#endif
