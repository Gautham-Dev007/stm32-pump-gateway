/*
 * app.h - application entry points, called from CubeMX USER CODE sections in Src/main.c:
 *   USER CODE 1 : app_early()  - before HAL_Init (latches the reset cause)
 *   USER CODE 2 : app_init()   - after all MX_*_Init
 *   USER CODE 3 : app_poll()   - every pass of the while(1) loop
 */
#ifndef APP_H
#define APP_H

#define APP_NAME    "ctx-pump-gateway"
#define APP_VERSION "0.9.0"   /* MQTT */

void app_early(void);
void app_init(void);
void app_poll(void);

#endif
