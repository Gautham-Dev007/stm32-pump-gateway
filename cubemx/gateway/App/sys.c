#include "sys.h"

#include <stdio.h>

#include "board.h"

static uint32_t csr_at_boot;
static bool wdg_stopped;

void sys_capture_reset_cause(void)
{
    csr_at_boot = RCC->CSR;
    __HAL_RCC_CLEAR_RESET_FLAGS();
}

const char *sys_reset_cause(void)
{
    /* Most specific first: a power-on also sets PINRSTF. Bits per RM0444 RCC_CSR. */
    if (csr_at_boot & RCC_CSR_IWDGRSTF) return "watchdog (IWDG)";
    if (csr_at_boot & RCC_CSR_WWDGRSTF) return "window watchdog";
    if (csr_at_boot & RCC_CSR_SFTRSTF)  return "software";
    if (csr_at_boot & RCC_CSR_LPWRRSTF) return "low-power";
    if (csr_at_boot & RCC_CSR_OBLRSTF)  return "option-byte load";
    if (csr_at_boot & RCC_CSR_PWRRSTF)  return "power-on";
    if (csr_at_boot & RCC_CSR_PINRSTF)  return "reset pin";
    return "unknown";
}

bool sys_rtc_get(char *buf, unsigned len)
{
    RTC_TimeTypeDef t;
    RTC_DateTypeDef d;
    /* HAL requires reading the time before the date (unlocks the shadow registers). */
    if (HAL_RTC_GetTime(&hrtc, &t, RTC_FORMAT_BIN) != HAL_OK ||
        HAL_RTC_GetDate(&hrtc, &d, RTC_FORMAT_BIN) != HAL_OK) {
        return false;
    }
    snprintf(buf, len, "20%02u-%02u-%02u %02u:%02u:%02u", d.Year, d.Month, d.Date, t.Hours,
             t.Minutes, t.Seconds);
    return true;
}

bool sys_rtc_set(const char *date, const char *time)
{
    unsigned y, mo, da, h, mi, s;
    char extra;
    if (sscanf(date, "%4u-%2u-%2u%c", &y, &mo, &da, &extra) != 3 ||
        sscanf(time, "%2u:%2u:%2u%c", &h, &mi, &s, &extra) != 3) {
        return false;
    }
    static const uint8_t mdays[12] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (y < 2000u || y > 2099u || mo < 1u || mo > 12u || h > 23u || mi > 59u || s > 59u) {
        return false;
    }
    bool leap = (y % 4u) == 0u;  /* exact for 2000-2099 */
    if (da < 1u || da > mdays[mo - 1u] || (mo == 2u && da == 29u && !leap)) {
        return false;
    }
    RTC_TimeTypeDef t = { .Hours = (uint8_t)h, .Minutes = (uint8_t)mi, .Seconds = (uint8_t)s };
    /* Weekday is not used by the application; RTC_WEEKDAY_MONDAY is a placeholder. */
    RTC_DateTypeDef d = { .WeekDay = RTC_WEEKDAY_MONDAY, .Month = (uint8_t)mo,
                          .Date = (uint8_t)da, .Year = (uint8_t)(y - 2000u) };
    return HAL_RTC_SetTime(&hrtc, &t, RTC_FORMAT_BIN) == HAL_OK &&
           HAL_RTC_SetDate(&hrtc, &d, RTC_FORMAT_BIN) == HAL_OK;
}

void sys_wdg_task(void)
{
    if (!wdg_stopped) {
        (void)HAL_IWDG_Refresh(&hiwdg);
    }
}

void sys_wdg_stop_test(void)
{
    wdg_stopped = true;
}

uint32_t sys_micros(void)
{
    uint32_t ms, val, load = SysTick->LOAD + 1u, pending;
    do {
        ms = HAL_GetTick();
        val = SysTick->VAL;
        pending = (SCB->ICSR & SCB_ICSR_PENDSTSET_Msk) ? 1u : 0u;
    } while (ms != HAL_GetTick());
    uint32_t per_us = load / 1000u;   /* core clocks per microsecond (64) */
    if (pending && val > load / 2u) {
        /* the counter has just wrapped and the tick interrupt has not run yet */
        ms += 1u;
    }
    return ms * 1000u + (load - 1u - val) / per_us;
}
