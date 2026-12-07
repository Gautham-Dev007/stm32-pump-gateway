# Design notes

One cooperative main loop, no RTOS. Each driver is a non-blocking state machine and the CPU sleeps between interrupts. The protocol and motor logic has no HAL calls, so it can be unit tested on a PC; the `*_hal.c` files connect it to the hardware.

SMS, MQTT, voice and BLE all go through the same command set (`rcmd.c`).

## MQTT

Topics are under `ctx/<IMEI>/`: `status` (retained, with a will), `telemetry`, `events`, `lora/<n>`, `cmd` and `cmd/resp`.

Telemetry goes out every 300 s. If the link is down, messages wait in a queue in RAM and the oldest telemetry is dropped first. Commands have to be signed with HMAC-SHA-256 and carry a counter that only goes up.

## Normal SIM and IoT SIM

The profile comes from the ICCID/IMSI prefix in `sim.iot_match`, or can be forced with `sim.profile`.

|                    | Normal SIM        | IoT SIM                       |
|--------------------|-------------------|-------------------------------|
| SMS and voice      | on                | off, everything goes via MQTT |
| Telemetry packet   | 184 B, full JSON  | 129 B, short JSON             |
| Keep-alive         | 120 s             | shortened if `sim.nat` is set |
| Broker             | any               | only hosts in `sim.whitelist` |
| Data per day       | about 55.9 kB     | about 45.8 kB (40 s keep-alive) |

The daily figures count MQTT bytes only, without TCP/IP or radio overhead. The shorter keep-alive costs about 5.8 kB a day, so only set `sim.nat` if the carrier really drops idle connections.

## LoRa

Not LoRaWAN. The gateway polls the 20 nodes one at a time, so they never collide and don't need clocks. Each poll gets up to 3 tries, and a node is marked offline after 3 silent cycles. Frames are at most 32 bytes with a CRC-16.

## Modbus RTU

`modbus.c` has no board dependencies, so it can be reused. USART3 drives DE in hardware. Address, baud rate, parity, stop bits and master/slave role are settings.

On the board:

- 120 ohm termination at the two ends of the bus only, on a jumper
- fail-safe bias on A and B, about 560 to 680 ohm, one pair per bus
- TVS at the connector
- isolation is a good idea inside a motor panel
