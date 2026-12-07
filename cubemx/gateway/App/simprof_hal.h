#ifndef SIMPROF_HAL_H
#define SIMPROF_HAL_H
#include "simprof.h"
/* The current SIM profile: resolved from the settings and the SIM identity the modem has read. */
const simprof_t *simprof_hal_get(void);
void simprof_hal_task(void);
#endif
