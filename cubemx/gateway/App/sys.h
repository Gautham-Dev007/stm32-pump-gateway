#ifndef SYS_H
#define SYS_H

#include <stdbool.h>
#include <stdint.h>

/* Call before HAL_Init: latches RCC_CSR reset flags, then clears them. */
void sys_capture_reset_cause(void);
const char *sys_reset_cause(void);

bool sys_rtc_get(char *buf, unsigned len);  /* "YYYY-MM-DD HH:MM:SS" */
bool sys_rtc_set(const char *date, const char *time);  /* "YYYY-MM-DD", "HH:MM:SS" */

uint32_t sys_micros(void);

void sys_wdg_task(void);      /* call every 100 ms: refreshes the IWDG unless a test stopped it */
void sys_wdg_stop_test(void); /* stop refreshing (watchdog test): the IWDG resets the MCU */

#endif
