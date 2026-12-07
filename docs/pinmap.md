# Pin map: STM32G0B1RET6 (LQFP64)

## Pins by function

### analog

| Pin | Signal | Label | Init | Pull | Edge | Note |
|---|---|---|---|---|---|---|
| PA0 | ADC1_IN0 | `V_L1` |  |  |  | Line voltage L1 (PT/divider, AC biased to VDDA/2) |
| PA1 | ADC1_IN1 | `V_L2` |  |  |  | Line voltage L2 |
| PA4 | ADC1_IN4 | `V_L3` |  |  |  | Line voltage L3 |
| PA5 | ADC1_IN5 | `I_L1` |  |  |  | Line current L1 (CT + burden, AC biased to VDDA/2) |
| PA6 | ADC1_IN6 | `I_L2` |  |  |  | Line current L2 |
| PA7 | ADC1_IN7 | `I_L3` |  |  |  | Line current L3 |
| PB0 | ADC1_IN8 | `AIN1` |  |  |  | General analog input 1 (e.g. 4-20 mA pressure) |
| PB1 | ADC1_IN9 | `AIN2` |  |  |  | General analog input 2 |
| PB2 | ADC1_IN10 | `AIN3` |  |  |  | General analog input 3 |

### power

| Pin | Signal | Label | Init | Pull | Edge | Note |
|---|---|---|---|---|---|---|
| PB10 | ADC1_IN11 | `VBATT_SENSE` |  |  |  | Backup battery voltage through divider |
| PB11 | ADC1_IN15 | `VIN_SENSE` |  |  |  | Input supply voltage through divider |
| PC12 | GPIO_Input | `PWR_GOOD` |  | PULLUP |  | Charger power-good (open drain, active low) |
| PC13 | GPIO_Input | `CHG_STAT` |  | PULLUP |  | Charger status (open drain, low = charging) |

### debug

| Pin | Signal | Label | Init | Pull | Edge | Note |
|---|---|---|---|---|---|---|
| PA2 | USART2_TX | `DBG_TX` |  |  |  | Debug console TX (ST-LINK VCP on a Nucleo) |
| PA3 | USART2_RX | `DBG_RX` |  |  |  | Debug console RX |
| PA13 | SYS_SWDIO | `SWDIO` |  |  |  | SWD |
| PA14 | SYS_SWCLK | `SWCLK` |  |  |  | SWD |

### modem

| Pin | Signal | Label | Init | Pull | Edge | Note |
|---|---|---|---|---|---|---|
| PA9 | USART1_TX | `MDM_TXD` |  |  |  | MCU TX -> EC200U MAIN_RXD (1.8 V: level translator) |
| PA10 | USART1_RX | `MDM_RXD` |  |  |  | EC200U MAIN_TXD -> MCU RX (1.8 V: level translator) |
| PA11 | USART1_CTS | `MDM_CTS` |  |  |  | EC200U MAIN_CTS -> MCU CTS (hardware flow control) |
| PA12 | USART1_RTS | `MDM_RTS` |  |  |  | MCU RTS -> EC200U MAIN_RTS |
| PD0 | GPIO_Output | `MDM_PWRKEY` | RESET |  |  | Drives an NPN/open-drain stage: MCU high = PWRKEY low |
| PD1 | GPIO_Output | `MDM_RESET` | RESET |  |  | Drives an NPN/open-drain stage: MCU high = RESET_N low |
| PD3 | GPIO_Output | `MDM_PWR_EN` | RESET |  |  | Enable of the modem VBAT load switch / buck (high = on) |
| PD4 | GPIO_EXTI4 | `MDM_RI` |  | PULLUP | RISING | EC200U MAIN_RI (1.8 V) via NPN inverter (Quectel Fig. 26 style): module pulses RI low -> MCU sees a rising edge; idle low |
| PD5 | GPIO_Input | `MDM_STATUS` |  | PULLUP |  | EC200U STATUS (1.8 V) via NPN inverter (Quectel Fig. 26): LOW = module on; reads HIGH (off) when the modem is unpowered |

### lora

| Pin | Signal | Label | Init | Pull | Edge | Note |
|---|---|---|---|---|---|---|
| PB3 | SPI1_SCK | `LORA_SCK` |  |  |  | SX1262 SCK |
| PB4 | SPI1_MISO | `LORA_MISO` |  |  |  | SX1262 MISO |
| PB5 | SPI1_MOSI | `LORA_MOSI` |  |  |  | SX1262 MOSI |
| PA15 | GPIO_Output | `LORA_NSS` | SET |  |  | SX1262 NSS (software chip select; idle high) |
| PC7 | GPIO_Input | `LORA_BUSY` |  | NOPULL |  | SX1262 BUSY (high = busy) |
| PC8 | GPIO_EXTI8 | `LORA_DIO1` |  | PULLDOWN | RISING | SX1262 DIO1 interrupt (TxDone/RxDone/Timeout) |
| PC9 | GPIO_Output | `LORA_NRESET` | SET |  |  | SX1262 NRESET (active low; idle high) |

### wifi

| Pin | Signal | Label | Init | Pull | Edge | Note |
|---|---|---|---|---|---|---|
| PC0 | USART6_TX | `ESP_TXD` |  |  |  | MCU TX -> ESP32 RXD (ESP-AT) |
| PC1 | USART6_RX | `ESP_RXD` |  |  |  | ESP32 TXD -> MCU RX |
| PD6 | GPIO_Output | `ESP_EN` | RESET |  |  | ESP32 EN (held in reset until the firmware starts it) |
| PD8 | GPIO_Output | `ESP_BOOT` | SET |  |  | ESP32 IO0 (high = normal boot) |

### rs485

| Pin | Signal | Label | Init | Pull | Edge | Note |
|---|---|---|---|---|---|---|
| PC10 | USART3_TX | `RS485_TX` |  |  |  | To transceiver DI |
| PC11 | USART3_RX | `RS485_RX` |  |  |  | From transceiver RO |
| PD2 | USART3_DE | `RS485_DE` |  |  |  | Hardware driver enable (DE and /RE tied together) |

### eeprom

| Pin | Signal | Label | Init | Pull | Edge | Note |
|---|---|---|---|---|---|---|
| PB8 | I2C1_SCL | `EE_SCL` |  |  |  | 24C64-class EEPROM |
| PB9 | I2C1_SDA | `EE_SDA` |  |  |  | 24C64-class EEPROM |
| PB6 | GPIO_Output | `EE_WP` | SET |  |  | EEPROM write protect (high = protected) |

### motor

| Pin | Signal | Label | Init | Pull | Edge | Note |
|---|---|---|---|---|---|---|
| PB13 | GPIO_Output | `RLY_MAIN` | RESET |  |  | Main contactor (DOL / star-delta main) |
| PB14 | GPIO_Output | `RLY_STAR` | RESET |  |  | Star contactor (star-delta only) |
| PB15 | GPIO_Output | `RLY_DELTA` | RESET |  |  | Delta contactor (star-delta only) |

### ui

| Pin | Signal | Label | Init | Pull | Edge | Note |
|---|---|---|---|---|---|---|
| PC2 | GPIO_Output | `LED_PWR` | RESET |  |  | Power / heartbeat LED |
| PC3 | GPIO_Output | `LED_NET` | RESET |  |  | Network LED |
| PC6 | GPIO_Output | `LED_FAULT` | RESET |  |  | Fault LED |

### clock

| Pin | Signal | Label | Init | Pull | Edge | Note |
|---|---|---|---|---|---|---|
| PC14 | RCC_OSC32_IN | `LSE_IN` |  |  |  | 32.768 kHz crystal for the RTC |
| PC15 | RCC_OSC32_OUT | `LSE_OUT` |  |  |  | 32.768 kHz crystal for the RTC |

## Block diagram to pins

| Item | Pins |
|---|---|
| EC200U 4G modem UART with hardware flow control | `MDM_TXD` PA9, `MDM_RXD` PA10, `MDM_CTS` PA11, `MDM_RTS` PA12 |
| EC200U PWRKEY / reset / enable | `MDM_PWRKEY` PD0, `MDM_RESET` PD1, `MDM_PWR_EN` PD3 |
| EC200U RI (ring / SMS / URC) interrupt and status | `MDM_RI` PD4, `MDM_STATUS` PD5 |
| LoRa SX1262 on SPI | `LORA_SCK` PB3, `LORA_MISO` PB4, `LORA_MOSI` PB5, `LORA_NSS` PA15 |
| LoRa IRQ (DIO1) / BUSY / reset | `LORA_DIO1` PC8, `LORA_BUSY` PC7, `LORA_NRESET` PC9 |
| Wi-Fi/BT module UART and control | `ESP_TXD` PC0, `ESP_RXD` PC1, `ESP_EN` PD6, `ESP_BOOT` PD8 |
| RS-485 UART with driver enable (Modbus RTU) | `RS485_TX` PC10, `RS485_RX` PC11, `RS485_DE` PD2 |
| I2C settings EEPROM with write protect | `EE_SCL` PB8, `EE_SDA` PB9, `EE_WP` PB6 |
| 3 voltage inputs | `V_L1` PA0, `V_L2` PA1, `V_L3` PA4 |
| 3 current inputs | `I_L1` PA5, `I_L2` PA6, `I_L3` PA7 |
| 3 general analog inputs | `AIN1` PB0, `AIN2` PB1, `AIN3` PB2 |
| Battery / charge monitoring | `VBATT_SENSE` PB10, `VIN_SENSE` PB11, `CHG_STAT` PC13, `PWR_GOOD` PC12 |
| Motor starter outputs (DOL / star-delta) | `RLY_MAIN` PB13, `RLY_STAR` PB14, `RLY_DELTA` PB15 |
| Status LEDs | `LED_PWR` PC2, `LED_NET` PC3, `LED_FAULT` PC6 |
| SWD and debug UART | `SWDIO` PA13, `SWCLK` PA14, `DBG_TX` PA2, `DBG_RX` PA3 |
| RTC crystal | `LSE_IN` PC14, `LSE_OUT` PC15 |

## Hardware notes for the schematic

For the board design. None of this can be checked in the simulator.

### EC200U modem (Quectel EC200U hardware design guide)
- **The UART is 1.8 V.** Quectel recommends a voltage-level translator, TXS0104EPWR. Its 4 channels carry TXD, RXD, CTS and RTS.
- **STATUS and MAIN_RI are 1.8 V too** (VOH min 1.35 V), which is below the G0's input-high threshold (VIH) at a 3.3 V supply, so the MCU cannot read them directly. They use NPN inverters like Quectel's STATUS reference circuit (Figure 26: 4.7 kΩ base resistor, 47 kΩ base pull-down), with the collector pulled up to 3.3 V. As a result:
  - `MDM_STATUS` reads **LOW when the module is on**. It reads HIGH (off) when the modem is unpowered, which is the safe state.
  - `MDM_RI` idles low. The module's low pulse arrives as a **rising** edge.
- **PWRKEY and RESET_N are driven through an open-drain/open-collector stage**, as Quectel recommends. `MDM_PWRKEY`/`MDM_RESET` high means the module line is pulled low. Both start low (released).
  Timing: PWRKEY low for at least 2 s turns the module on and at least 3 s turns it off; RESET_N needs a 100 ms pulse. VBAT must be stable before PWRKEY.
- `MDM_PWR_EN` switches the modem's VBAT supply (load switch or buck enable). The supply must handle the burst current in the guide; in 2G bursts VBAT must never drop below 3.3 V.
- IVRS audio stays inside the module (its analog/codec audio pins). No MCU pins are needed; the MCU only sends AT commands.

### Motor contactors
- **Relay driver inputs need external pull-downs.** GPIOs are high-impedance from reset until `MX_GPIO_Init` runs, so without pull-downs a contactor could chatter at power-up.
- **Star and delta need a hardware interlock** (auxiliary NC contacts cross-wired, or interlocked relays). Then no firmware fault can energise both contactors at once, which is a phase-to-phase short. The firmware also enforces a dead time, but it must not be the only protection.
- **The relay supply should be removable by an external E-stop / overload relay chain** that is independent of the MCU.

### RS-485 (USART3, hardware driver enable)
- DE and /RE are tied together and driven by USART3's hardware DE output (PD2), so the driver turns off exactly at the end of the stop bit with no software timing.
- Board should have: 120 Ω switchable termination, fail-safe bias resistors, TVS protection, and an optional isolated transceiver.
- **Simulator gap:** Renode's USART model does not drive DE or implement RTS/CTS. Data still flows, but DE timing can only be checked by code review and on hardware.

### SX1262 LoRa
- NSS is a software GPIO (`LORA_NSS`), because the SX1262 protocol holds NSS low across a whole command while BUSY is polled.
- `LORA_DIO1` (rising edge) is the only IRQ line needed; DIO2 can drive the RF switch inside the module.

### ADC front-ends
- Voltage inputs use PT or divider stages; current inputs use a CT and burden resistor. Both are biased to VDDA/2, so the 50 Hz waveform fits inside 0–3.3 V.
- All 11 external channels plus VREFINT use the **"not fully configurable" sequencer** (a channel bitmap, converted in channel order). The fully configurable mode allows only 8 ranks and channels 0–14.

### Reserved and free pins
- PF2 is NRST (reset button / SWD reset) and is not used as I/O.
- PA13/PA14 are SWD. PA14 is also BOOT0, so keep the nBOOT option bytes at their default for boot from flash.
- **Free:** PA8, PB7, PB12 (ADC IN16), PC4 (IN17), PC5 (IN18), PD9, PF0, PF1. Candidates for a contactor auxiliary-feedback input, modem DTR (sleep control), or extra analog inputs.
