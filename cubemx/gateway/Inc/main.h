/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.h
  * @brief          : Header for main.c file.
  *                   This file contains the common defines of the application.
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32g0xx_hal.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Exported types ------------------------------------------------------------*/
/* USER CODE BEGIN ET */

/* USER CODE END ET */

/* Exported constants --------------------------------------------------------*/
/* USER CODE BEGIN EC */

/* USER CODE END EC */

/* Exported macro ------------------------------------------------------------*/
/* USER CODE BEGIN EM */

/* USER CODE END EM */

/* Exported functions prototypes ---------------------------------------------*/
void Error_Handler(void);

/* USER CODE BEGIN EFP */

/* USER CODE END EFP */

/* Private defines -----------------------------------------------------------*/
#define RS485_RX_Pin GPIO_PIN_11
#define RS485_RX_GPIO_Port GPIOC
#define PWR_GOOD_Pin GPIO_PIN_12
#define PWR_GOOD_GPIO_Port GPIOC
#define CHG_STAT_Pin GPIO_PIN_13
#define CHG_STAT_GPIO_Port GPIOC
#define LSE_IN_Pin GPIO_PIN_14
#define LSE_IN_GPIO_Port GPIOC
#define LSE_OUT_Pin GPIO_PIN_15
#define LSE_OUT_GPIO_Port GPIOC
#define ESP_TXD_Pin GPIO_PIN_0
#define ESP_TXD_GPIO_Port GPIOC
#define ESP_RXD_Pin GPIO_PIN_1
#define ESP_RXD_GPIO_Port GPIOC
#define LED_PWR_Pin GPIO_PIN_2
#define LED_PWR_GPIO_Port GPIOC
#define LED_NET_Pin GPIO_PIN_3
#define LED_NET_GPIO_Port GPIOC
#define V_L1_Pin GPIO_PIN_0
#define V_L1_GPIO_Port GPIOA
#define V_L2_Pin GPIO_PIN_1
#define V_L2_GPIO_Port GPIOA
#define DBG_TX_Pin GPIO_PIN_2
#define DBG_TX_GPIO_Port GPIOA
#define DBG_RX_Pin GPIO_PIN_3
#define DBG_RX_GPIO_Port GPIOA
#define V_L3_Pin GPIO_PIN_4
#define V_L3_GPIO_Port GPIOA
#define I_L1_Pin GPIO_PIN_5
#define I_L1_GPIO_Port GPIOA
#define I_L2_Pin GPIO_PIN_6
#define I_L2_GPIO_Port GPIOA
#define I_L3_Pin GPIO_PIN_7
#define I_L3_GPIO_Port GPIOA
#define AIN1_Pin GPIO_PIN_0
#define AIN1_GPIO_Port GPIOB
#define AIN2_Pin GPIO_PIN_1
#define AIN2_GPIO_Port GPIOB
#define AIN3_Pin GPIO_PIN_2
#define AIN3_GPIO_Port GPIOB
#define VBATT_SENSE_Pin GPIO_PIN_10
#define VBATT_SENSE_GPIO_Port GPIOB
#define VIN_SENSE_Pin GPIO_PIN_11
#define VIN_SENSE_GPIO_Port GPIOB
#define RLY_MAIN_Pin GPIO_PIN_13
#define RLY_MAIN_GPIO_Port GPIOB
#define RLY_STAR_Pin GPIO_PIN_14
#define RLY_STAR_GPIO_Port GPIOB
#define RLY_DELTA_Pin GPIO_PIN_15
#define RLY_DELTA_GPIO_Port GPIOB
#define MDM_TXD_Pin GPIO_PIN_9
#define MDM_TXD_GPIO_Port GPIOA
#define LED_FAULT_Pin GPIO_PIN_6
#define LED_FAULT_GPIO_Port GPIOC
#define LORA_BUSY_Pin GPIO_PIN_7
#define LORA_BUSY_GPIO_Port GPIOC
#define ESP_BOOT_Pin GPIO_PIN_8
#define ESP_BOOT_GPIO_Port GPIOD
#define MDM_RXD_Pin GPIO_PIN_10
#define MDM_RXD_GPIO_Port GPIOA
#define MDM_CTS_Pin GPIO_PIN_11
#define MDM_CTS_GPIO_Port GPIOA
#define MDM_RTS_Pin GPIO_PIN_12
#define MDM_RTS_GPIO_Port GPIOA
#define SWDIO_Pin GPIO_PIN_13
#define SWDIO_GPIO_Port GPIOA
#define SWCLK_Pin GPIO_PIN_14
#define SWCLK_GPIO_Port GPIOA
#define LORA_NSS_Pin GPIO_PIN_15
#define LORA_NSS_GPIO_Port GPIOA
#define LORA_DIO1_Pin GPIO_PIN_8
#define LORA_DIO1_GPIO_Port GPIOC
#define LORA_DIO1_EXTI_IRQn EXTI4_15_IRQn
#define LORA_NRESET_Pin GPIO_PIN_9
#define LORA_NRESET_GPIO_Port GPIOC
#define MDM_PWRKEY_Pin GPIO_PIN_0
#define MDM_PWRKEY_GPIO_Port GPIOD
#define MDM_RESET_Pin GPIO_PIN_1
#define MDM_RESET_GPIO_Port GPIOD
#define RS485_DE_Pin GPIO_PIN_2
#define RS485_DE_GPIO_Port GPIOD
#define MDM_PWR_EN_Pin GPIO_PIN_3
#define MDM_PWR_EN_GPIO_Port GPIOD
#define MDM_RI_Pin GPIO_PIN_4
#define MDM_RI_GPIO_Port GPIOD
#define MDM_RI_EXTI_IRQn EXTI4_15_IRQn
#define MDM_STATUS_Pin GPIO_PIN_5
#define MDM_STATUS_GPIO_Port GPIOD
#define ESP_EN_Pin GPIO_PIN_6
#define ESP_EN_GPIO_Port GPIOD
#define LORA_SCK_Pin GPIO_PIN_3
#define LORA_SCK_GPIO_Port GPIOB
#define LORA_MISO_Pin GPIO_PIN_4
#define LORA_MISO_GPIO_Port GPIOB
#define LORA_MOSI_Pin GPIO_PIN_5
#define LORA_MOSI_GPIO_Port GPIOB
#define EE_WP_Pin GPIO_PIN_6
#define EE_WP_GPIO_Port GPIOB
#define EE_SCL_Pin GPIO_PIN_8
#define EE_SCL_GPIO_Port GPIOB
#define EE_SDA_Pin GPIO_PIN_9
#define EE_SDA_GPIO_Port GPIOB
#define RS485_TX_Pin GPIO_PIN_10
#define RS485_TX_GPIO_Port GPIOC

/* USER CODE BEGIN Private defines */

/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
