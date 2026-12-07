#include "meter_hal.h"

#include "board.h"
#include "log.h"
#include "meter.h"

#define BUF_SCANS (2u * METER_HALF_SCANS)

static uint16_t dma_buf[BUF_SCANS * MTR_SCAN_LEN];
static volatile uint32_t halves, errors;
static uint32_t rate_hz, last_scans, last_ms;
static uint8_t rate_warned, rate_runs;

int meter_hal_start(void)
{
    meter_init();
    if (HAL_ADCEx_Calibration_Start(&hadc1) != HAL_OK) {
        LOGE("adc", "calibration failed");
        return -1;
    }
    if (HAL_ADC_Start_DMA(&hadc1, (uint32_t *)dma_buf, BUF_SCANS * MTR_SCAN_LEN) != HAL_OK) {
        LOGE("adc", "DMA start failed");
        return -1;
    }
    if (HAL_TIM_Base_Start(&htim6) != HAL_OK) {
        LOGE("adc", "TIM6 start failed");
        return -1;
    }
    last_ms = HAL_GetTick();
    LOGI("adc", "sampling %u channels at %u Hz (TIM6 TRGO, DMA1 ch1), VREFINT_CAL %u",
         (unsigned)MTR_SCAN_LEN, (unsigned)MTR_FS_HZ, (unsigned)meter_hal_vrefint_cal());
    return 0;
}

void HAL_ADC_ConvHalfCpltCallback(ADC_HandleTypeDef *hadc)
{
    if (hadc == &hadc1) {
        halves++;
        meter_feed(dma_buf, METER_HALF_SCANS);
    }
}

void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *hadc)
{
    if (hadc == &hadc1) {
        halves++;
        meter_feed(dma_buf + METER_HALF_SCANS * MTR_SCAN_LEN, METER_HALF_SCANS);
    }
}

void HAL_ADC_ErrorCallback(ADC_HandleTypeDef *hadc)
{
    if (hadc == &hadc1) {
        errors++;
    }
}

void meter_hal_task(void)
{
    uint32_t now = HAL_GetTick(), scans = meter_scans_total();
    uint32_t dt = now - last_ms;
    if (dt == 0u) {
        return;
    }
    rate_hz = (uint32_t)(((uint64_t)(scans - last_scans) * 1000u + dt / 2u) / dt);
    last_ms = now;
    last_scans = scans;

    if (rate_runs < 3u) {
        rate_runs++;   /* the first second(s) after start are partial */
        return;
    }
    if ((rate_hz < MTR_FS_HZ * 99u / 100u || rate_hz > MTR_FS_HZ * 101u / 100u) && !rate_warned) {
        rate_warned = 1;
        LOGW("adc", "scan rate %lu Hz, expected %u", (unsigned long)rate_hz, (unsigned)MTR_FS_HZ);
    }
}

uint16_t meter_hal_vrefint_cal(void) { return *VREFINT_CAL_ADDR; }
uint32_t meter_hal_rate_hz(void) { return rate_hz; }
uint32_t meter_hal_dma_halves(void) { return halves; }
uint32_t meter_hal_errors(void) { return errors; }
