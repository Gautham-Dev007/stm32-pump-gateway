#ifndef IVRS_HAL_H
#define IVRS_HAL_H
#include "ivrs.h"
ivrs_t *ivrs_hal_get(void);
void ivrs_hal_init(void);
void ivrs_hal_task(void);
#endif
