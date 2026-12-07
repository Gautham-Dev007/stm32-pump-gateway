#ifndef LORA_HAL_H
#define LORA_HAL_H

#include "loranet.h"
#include "sx126x.h"

void lora_hal_init(void);
void lora_hal_task(void);
ln_t *lora_hal_net(void);
sx_t *lora_hal_radio(void);
bool lora_hal_ready(void);
int lora_hal_send(uint8_t node, const char *text);
void lora_hal_poll_now(void);

#endif
