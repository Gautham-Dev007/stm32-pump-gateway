#!/usr/bin/env python3
"""Modbus demo client for the simulated gateway: a pymodbus master on the RS-485 socket."""
import asyncio
import sys

from pymodbus import FramerType
from pymodbus.client import AsyncModbusTcpClient

STATES = ["IDLE", "STARTING", "RUNNING", "STOPPING", "TRIPPED", "LOCKOUT"]

async def main(argv):
    c = AsyncModbusTcpClient("127.0.0.1", port=34568, framer=FramerType.RTU, timeout=5, retries=1)
    await c.connect()
    try:
        if argv[:1] == ["start"] or argv[:1] == ["stop"]:
            r = await c.write_coil(0, argv[0] == "start", device_id=1)
            print("coil 0 =", argv[0], "->", "exception" if r.isError() else "ok", getattr(r, "exception_code", ""))
        elif argv[:1] == ["set"] and len(argv) == 3:
            r = await c.write_register(int(argv[1]), int(argv[2]), device_id=1)
            print("register", argv[1], "=", argv[2], "->", "exception" if r.isError() else "ok", getattr(r, "exception_code", ""))
        r = await c.read_input_registers(0, count=23, device_id=1)
        if r.isError():
            print("read failed:", r)
            return
        v = r.registers
        d = await c.read_discrete_inputs(0, count=7, device_id=1)
        print(f"V L-L   {v[0] / 10:.1f} {v[1] / 10:.1f} {v[2] / 10:.1f} V      frequency {v[6] / 100:.2f} Hz")
        print(f"I       {v[3] / 100:.2f} {v[4] / 100:.2f} {v[5] / 100:.2f} A      phase V {v[7] / 10:.1f} {v[8] / 10:.1f} {v[9] / 10:.1f}")
        print(f"AIN     {v[10]} {v[11]} {v[12]} mV      battery {v[13] / 100:.2f} V   supply {v[14] / 100:.2f} V")
        print(f"motor   {STATES[v[15]]}, last trip {v[16]}, thermal {v[17] / 10:.1f} %, starts/h {v[18]}, restart wait {v[19]} s")
        print(f"relays  MAIN={int(d.bits[0])} STAR={int(d.bits[1])} DELTA={int(d.bits[2])}   uptime {(v[20] << 16 | v[21])} s   firmware {v[22]:#06x}")
    finally:
        c.close()

asyncio.run(main(sys.argv[1:]))
