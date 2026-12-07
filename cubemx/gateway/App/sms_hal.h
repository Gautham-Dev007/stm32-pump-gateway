#ifndef SMS_HAL_H
#define SMS_HAL_H

#include "sms.h"

void sms_hal_init(void);                 /* after modem_hal_init() */
void sms_hal_task(void);                 /* every main-loop pass */
void sms_hal_alarm(const char *text);    /* SMS to every admin number (motor trips) */
sms_t *sms_hal_get(void);

#endif
