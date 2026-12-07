#ifndef METER_HAL_H
#define METER_HAL_H

#include <stdint.h>

#define METER_HALF_SCANS 20u   /* scans per DMA half buffer: 10 ms at 2 kHz */

int meter_hal_start(void);           /* 0 = running; logs and returns -1 on a HAL error */
void meter_hal_task(void);           /* 1 s task: measures the scan rate */
uint16_t meter_hal_vrefint_cal(void);/* factory VREFINT_CAL word */
uint32_t meter_hal_rate_hz(void);    /* scans in the last second */
uint32_t meter_hal_dma_halves(void); /* DMA half/full-transfer interrupts since start */
uint32_t meter_hal_errors(void);     /* ADC/DMA error callbacks since start */

#endif
