#ifndef BOARD_H
#define BOARD_H

#include "main.h"

extern ADC_HandleTypeDef hadc1;
extern I2C_HandleTypeDef hi2c1;
extern IWDG_HandleTypeDef hiwdg;
extern RTC_HandleTypeDef hrtc;
extern SPI_HandleTypeDef hspi1;
extern TIM_HandleTypeDef htim6;   /* ADC pacing timer, 2 kHz TRGO */
extern UART_HandleTypeDef huart1;  /* EC200U modem, RTS/CTS */
extern UART_HandleTypeDef huart2;  /* debug console */
extern UART_HandleTypeDef huart3;  /* RS-485, hardware DE */
extern UART_HandleTypeDef huart6;  /* ESP32 (ESP-AT) */

#endif
