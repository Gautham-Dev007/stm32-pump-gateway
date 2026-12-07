# STM32G0B1 pump controller / IoT gateway

Firmware for an STM32G0B1RET6.

- 4G (Quectel EC200U): SMS control, MQTT telemetry every 5 min, IVRS, normal and IoT SIM profiles
- LoRa (SX1262): gateway for 20 nodes, forwarded over MQTT
- ESP32 (ESP-AT): BLE commissioning
- RS-485: Modbus RTU master and slave
- Settings in I2C EEPROM
- 3-phase voltage and current measurement with calibration
- Motor protection, DOL and star-delta

I don't have the hardware, so it runs in Renode, with Python scripts standing in for the modem, the ESP32 and the LoRa nodes.

## Layout

    cubemx/gateway/   CubeMX / CubeIDE project, application code is in App/
    renode/           board description and peripheral models
    tools/            emulators, dashboard, demo scripts
    tests/            host unit tests and simulator tests
    docs/             design notes, pin map

## Build and run

Needs STM32CubeIDE (in /opt/stm32cubeide), Renode, cmake, gcc, mosquitto and Python 3.

    python3 -m venv .venv
    .venv/bin/pip install -r tests/requirements.txt
    tools/build.sh
    ./demo.sh

The project also imports and builds from the CubeIDE window.

Tests (about half an hour):

    tests/run_all.sh
    tests/run_all.sh motor modbus    # only some of them

## Not tested yet

- Nothing has run on real hardware.
- The ADC front-end scaling (300 V/V, 50 A/V) is a guess until there is a board.
- Call audio and DTMF, BLE from a real phone, and the SX1262 on a real radio.
- MQTT has no TLS and has only been run against a local broker.
