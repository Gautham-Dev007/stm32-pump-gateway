#ifndef ESP_HAL_H
#define ESP_HAL_H
#include "esp.h"
void esp_hal_init(void);
void esp_hal_task(void);
esp_t *esp_hal_get(void);
void esp_hal_start(void);
void esp_hal_stop(void);
#endif
