#!/usr/bin/env python3
import asyncio
import math
import os
import re
import sys
import threading
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from sim import ROOT, Sim  # noqa: E402

from pymodbus import FramerType  # noqa: E402
from pymodbus.client import AsyncModbusTcpClient  # noqa: E402
from pymodbus.datastore import ModbusDeviceContext, ModbusSequentialDataBlock, ModbusServerContext  # noqa: E402
from pymodbus.server import ModbusTcpServer  # noqa: E402

LOGDIR = os.path.join(ROOT, "build/logs/modbus")
os.makedirs(LOGDIR, exist_ok=True)
transcript = open(os.path.join(LOGDIR, "modbus.log"), "w")
results = []
RS485 = 34568

def check(name, ok, detail=""):
    results.append((name, ok))
    line = f"{'PASS' if ok else 'FAIL'}  {name}" + (f"  ({detail})" if detail else "")
    print(line, flush=True)
    transcript.write(line + "\n")
    transcript.flush()

def run(con, line, timeout=10):
    out = con.cmd(line, timeout=timeout)
    transcript.write(f"> {line}\n{out}\n")
    return out

V_CH, I_CH = (0, 1, 4), (5, 6, 7)

def signals():
    cmds = []
    for p in range(3):
        a = 240 / 300 * math.sqrt(2)
        cmds += [f"adc SetChannelSine {V_CH[p]} 1.65 {a:.6f} 50 {-120 * p}", f"adc SetChannelNoise {V_CH[p]} 0.003"]
        cmds += [f"adc SetChannelSine {I_CH[p]} 1.65 {8 / 50 * math.sqrt(2):.6f} 50 {-120 * p - 30}"]
    cmds += ["adc SetChannelVoltage 8 0.5", "adc SetChannelVoltage 9 1.0", "adc SetChannelVoltage 10 1.5",
             "adc SetChannelVoltage 11 1.5", "adc SetChannelVoltage 15 2.0", "gpioPortB.contactors Enabled true"]
    return cmds

def wait_log(con, rx, start, timeout=30):
    end = time.time() + timeout
    r = re.compile(rx)
    while time.time() < end:
        con._pump()
        for line in con.logs[start:]:
            m = r.search(line)
            if m:
                return m
    return None

def boot(con, start=0):
    m = wait_log(con, r"modbus: RTU (slave|master) on RS-485, (\d+) baud.*address (\d+), t3.5 (\d+) us", start, 40)
    time.sleep(0.5)
    con.drain(0.5)
    return m

async def with_client(fn, timeout=6, retries=0):
    c = AsyncModbusTcpClient("127.0.0.1", port=RS485, framer=FramerType.RTU, timeout=timeout, retries=retries)
    await c.connect()
    try:
        return await fn(c)
    except Exception as e:   # pymodbus raises on a timeout instead of returning an error response
        return e
    finally:
        c.close()

def iserr(r):
    return isinstance(r, Exception) or r.isError()

def pm(fn, **kw):
    return asyncio.run(with_client(fn, **kw))

# ------------------------------------------------------------------ Part A: firmware = slave
with Sim("renode/gateway.resc", os.path.join(LOGDIR, "renode_slave.log"), before_start=signals()) as sim:
    con = sim.uart(34567)
    con.strip_logs = True
    m = boot(con)
    check("boot: RTU slave, 9600 baud, address 1, t3.5 = 4011 us",
          bool(m) and m.group(1) == "slave" and m.group(2) == "9600" and m.group(3) == "1" and m.group(4) == "4011",
          m.group(0) if m else "no boot line")
    time.sleep(3)
    run(con, "config set motor.restart 0")

    # 1. measurements: input registers against the signal definitions
    r = pm(lambda c: c.read_input_registers(0, count=23, device_id=1))
    reg = r.registers if not r.isError() else []
    check("FC04 read 23 input registers", len(reg) == 23, str(r)[:80])
    if reg:
        want_vll = 240 * math.sqrt(3) * 10
        check("V L-L registers = 415.7 V (0.1 V units) within 1 %", all(abs(v - want_vll) / want_vll < 0.01 for v in reg[0:3]), str(reg[0:3]))
        check("current registers: 0 A with the contactors open (0.01 A units)", all(v < 40 for v in reg[3:6]), str(reg[3:6]))
        check("frequency register = 50.00 Hz", abs(reg[6] - 5000) <= 5, str(reg[6]))
        check("phase voltage registers = 240 V... (0.1 V units, with noise)", all(abs(v - 2400) < 30 for v in reg[7:10]), str(reg[7:10]))
        check("AIN / VBAT / VIN registers (0.5 V, 1.0 V, 1.5 V; 3.0 V = 300; 22 V = 2200)",
              abs(reg[10] - 500) <= 8 and abs(reg[11] - 1000) <= 12 and abs(reg[12] - 1500) <= 15
              and abs(reg[13] - 300) <= 4 and abs(reg[14] - 2200) <= 25, str(reg[10:15]))
        check("motor state register = IDLE (0), firmware 0.9.0", reg[15] == 0 and reg[22] == 0x0090, f"{reg[15]} {reg[22]:#x}")

    # 2. settings through holding registers
    r = pm(lambda c: c.read_holding_registers(0, count=13, device_id=1))
    check("FC03 holding registers = default settings",
          not r.isError() and r.registers == [100, 457, 353, 10, 30, 7000, 0, 10, 0, 0, 10, 25, 6], str(r.registers if not r.isError() else r))
    r = pm(lambda c: c.write_register(5, 4000, device_id=1))
    check("FC06 write motor.sd_time = 4000", not r.isError() and "4000" in run(con, "config get motor.sd_time"))
    r = pm(lambda c: c.write_registers(1, [450, 340, 12], device_id=1))
    out = run(con, "config get motor.ov") + run(con, "config get motor.uv") + run(con, "config get motor.imbalance")
    check("FC16 write 3 registers", not r.isError() and "450" in out and "340" in out and "12" in out, out.replace("\r\n", " | "))
    r = pm(lambda c: c.write_registers(1, [455, 9999], device_id=1))
    out = run(con, "config get motor.ov")
    check("FC16 with an out-of-range value: exception 3 and nothing applied", r.isError() and getattr(r, "exception_code", 0) == 3 and "450" in out,
          f"{r} {out.strip()}")

    # 3. exceptions
    r = pm(lambda c: c.read_holding_registers(100, count=1, device_id=1))
    check("read past the table: exception 2 (illegal data address)", r.isError() and r.exception_code == 2, str(r))
    r = pm(lambda c: c.read_input_registers(22, count=2, device_id=1))
    check("read crossing the end of the table: exception 2", r.isError() and r.exception_code == 2, str(r))
    r = pm(lambda c: c.read_coils(0, count=3, device_id=1))
    check("FC01 read coils", not iserr(r) and r.bits[:3] == [False, False, False], str(r)[:60])

    # 4. motor control through coils: start, check state and relays, stop
    r = pm(lambda c: c.write_coil(0, True, device_id=1))
    time.sleep(2)
    st = pm(lambda c: c.read_discrete_inputs(0, count=7, device_id=1))
    ir = pm(lambda c: c.read_input_registers(3, count=3, device_id=1))
    check("coil 0 = start: MAIN relay on, motor on", not r.isError() and st.bits[0] is True and st.bits[6] is True, str(st.bits[:7]))
    check("motor current flows through the closed contactor (8 A = 800)", all(abs(v - 800) < 30 for v in ir.registers), str(ir.registers))
    r = pm(lambda c: c.write_coil(0, False, device_id=1))
    time.sleep(1)
    st = pm(lambda c: c.read_discrete_inputs(0, count=7, device_id=1))
    check("coil 0 = stop: relays off", not r.isError() and st.bits[0] is False, str(st.bits[:7]))
    async def stop_then_start(c):   # back to back on one connection: STOPPING lasts 2 s, whatever the simulator speed
        await c.write_coil(0, False, device_id=1)
        return await c.write_coil(0, True, device_id=1)
    time.sleep(2.5)   # let the stop above finish (IDLE) so this one starts from a known state
    pm(lambda c: c.write_coil(0, True, device_id=1))
    time.sleep(2.5)
    r = pm(stop_then_start)
    check("start refused while STOPPING: exception 4", r.isError() and r.exception_code == 4, str(r))
    r = pm(lambda c: c.write_coil(2, True, device_id=1))
    out = run(con, "config")
    check("coil 2 = save: settings stored", not r.isError() and "unsaved" not in out, "")

    # 5. station filtering and broadcast
    n0 = re.search(r"slave\s+(\d+) frames, (\d+) CRC errors, (\d+) other station", run(con, "modbus"))
    r = pm(lambda c: c.read_input_registers(0, count=1, device_id=5), timeout=1.5)
    n1 = re.search(r"slave\s+(\d+) frames, (\d+) CRC errors, (\d+) other station", run(con, "modbus"))
    check("another station's request gets no answer", iserr(r) and int(n1.group(3)) == int(n0.group(3)) + 1, str(r)[:60])
    pm(lambda c: c.write_register(6, 77, device_id=0, no_response_expected=True))
    time.sleep(1)
    check("broadcast write is executed, never answered", "77" in run(con, "config get motor.restart"))

    # 6. raw frame faults
    async def raw(chunks):
        rd, wr = await asyncio.open_connection("127.0.0.1", RS485)
        for data, wait in chunks:
            wr.write(data)
            await wr.drain()
            await asyncio.sleep(wait)
        try:
            return await asyncio.wait_for(rd.read(100), 2.0)
        except asyncio.TimeoutError:
            return b""
        finally:
            wr.close()

    def crc16(b):
        c = 0xFFFF
        for x in b:
            c ^= x
            for _ in range(8):
                c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
        return c

    def frame(b):
        c = crc16(b)
        return bytes(b) + bytes([c & 0xFF, c >> 8])

    good = frame([1, 4, 0, 0, 0, 1])
    s0 = re.search(r"slave\s+(\d+) frames, (\d+) CRC errors", run(con, "modbus"))
    rsp = asyncio.run(raw([(good[:-1] + bytes([good[-1] ^ 0xFF]), 0.3)]))
    s1 = re.search(r"slave\s+(\d+) frames, (\d+) CRC errors", run(con, "modbus"))
    check("bad CRC: no answer, counted", rsp == b"" and int(s1.group(2)) == int(s0.group(2)) + 1, f"{rsp!r}")
    c0 = int(re.search(r"(\d+) CRC errors", run(con, "modbus")).group(1))
    rsp = asyncio.run(raw([(good[:4], 1.0), (good[4:], 0.1)]))   # 1 s of sim time inside the frame
    c1 = int(re.search(r"(\d+) CRC errors", run(con, "modbus")).group(1))
    check("frame split by a long pause: each half is judged alone (bad CRC), no answer", rsp == b"" and c1 == c0 + 2, f"CRC errors {c0} -> {c1}")
    rsp = asyncio.run(raw([(good, 0.1)]))
    check("a good frame is answered right after the faults", len(rsp) == 7 and rsp[0] == 1 and rsp[1] == 4, rsp.hex())
    two = good + good   # back to back without t3.5 between them: one 16-byte frame, not two requests
    rsp = asyncio.run(raw([(two, 0.1)]))
    check("two frames glued together (no t3.5 between): rejected as one bad frame", rsp == b"", rsp.hex())
    out = run(con, "modbus 3 1 0 1")
    check("console master request in slave role is refused", "modbus.role 1" in out, out.strip())

    run(con, "config set modbus.role 1")
    run(con, "config set modbus.timeout 300")
    run(con, "config set modbus.retries 1")
    run(con, "config save")
    con.send("reboot\r")

    # ------------------------------------------------------------------ Part B: firmware = master
    start = len(con.logs)
    m = boot(con, start)
    check("after reboot: RTU master", bool(m) and m.group(1) == "master", m.group(0) if m else "")

    store = ModbusDeviceContext(
        di=ModbusSequentialDataBlock(1, [1, 0, 1, 1, 0, 0, 1, 0] * 4),
        co=ModbusSequentialDataBlock(1, [0] * 64),
        hr=ModbusSequentialDataBlock(1, [10 + i for i in range(64)]),
        ir=ModbusSequentialDataBlock(1, [500 + i for i in range(64)]))
    ctx = ModbusServerContext(devices={1: store}, single=False)
    loop = asyncio.new_event_loop()
    state = {}

    async def serve():
        server = ModbusTcpServer(ctx, framer=FramerType.RTU, address=("127.0.0.1", 5020), ignore_missing_devices=True)
        state["server"] = server
        asyncio.ensure_future(server.serve_forever())
        await asyncio.sleep(0.5)
        rd_f, wr_f = await asyncio.open_connection("127.0.0.1", RS485)     # firmware side (Renode)
        rd_s, wr_s = await asyncio.open_connection("127.0.0.1", 5020)      # pymodbus server side

        async def pump(rd, wr, tag):
            while True:
                d = await rd.read(512)
                if not d:
                    break
                transcript.write(f"{tag} {d.hex(' ')}\n")
                wr.write(d)
                await wr.drain()
        await asyncio.gather(pump(rd_f, wr_s, "fw->srv"), pump(rd_s, wr_f, "srv->fw"))

    threading.Thread(target=lambda: loop.run_until_complete(serve()), daemon=True).start()
    time.sleep(2.5)

    def srv(kind, addr, n):
        """Reads the pymodbus server's own data store through a second connection to it."""
        async def go():
            c = AsyncModbusTcpClient("127.0.0.1", port=5020, framer=FramerType.RTU, timeout=5, retries=0)
            await c.connect()
            try:
                if kind == "hr":
                    return (await c.read_holding_registers(addr, count=n, device_id=1)).registers
                return [int(b) for b in (await c.read_coils(addr, count=n, device_id=1)).bits[:n]]
            finally:
                c.close()
        return asyncio.run(go())

    def mreq(cmd, rx, timeout=25):
        s = len(con.logs)
        out = run(con, cmd)
        return out, wait_log(con, rx, s, timeout)

    out, m = mreq("modbus 3 1 0 4", r"ok fc3 station 1 @0: 10 11 12 13")
    check("master FC03 read 4 holding registers from pymodbus", bool(m), out.strip() + " " + (m.group(0) if m else "no log"))
    out, m = mreq("modbus 4 1 8 3", r"ok fc4 station 1 @8: 508 509 510")
    check("master FC04 read input registers", bool(m))
    out, m = mreq("modbus 2 1 0 8", r"ok fc2 station 1 @0: 1 0 1 1 0 0 1 0")
    check("master FC02 read discrete inputs", bool(m))
    out, m = mreq("modbus 6 1 20 4660", r"ok fc6 station 1 @20: written")
    hr = srv("hr", 20, 1)
    check("master FC06 write single register (0x1234)", bool(m) and hr == [4660], str(hr))
    out, m = mreq("modbus 16 1 30 7 8 9", r"ok fc16 station 1 @30: written")
    check("master FC16 write 3 registers", bool(m) and srv("hr", 30, 3) == [7, 8, 9], str(srv("hr", 30, 3)))
    out, m = mreq("modbus 5 1 3 1", r"ok fc5 station 1 @3: written")
    check("master FC05 write single coil", bool(m) and srv("co", 3, 1) == [1], str(srv("co", 3, 1)))
    out, m = mreq("modbus 15 1 8 1011001110", r"ok fc15 station 1 @8: written")
    check("master FC15 write 10 coils", bool(m) and srv("co", 8, 10) == [1, 0, 1, 1, 0, 0, 1, 1, 1, 0], str(srv("co", 8, 10)))
    out, m = mreq("modbus 1 1 8 10", r"ok fc1 station 1 @8: 1 0 1 1 0 0 1 1 1 0")
    check("master FC01 reads back what it wrote", bool(m))
    out, m = mreq("modbus 3 1 500 1", r"exception (\d+) \(illegal data address\) fc3")
    check("master sees pymodbus's exception 2", bool(m) and m.group(1) == "2", "")
    before = run(con, "modbus")
    out, m = mreq("modbus 3 9 0 1", r"timeout fc3 station 9")
    after = run(con, "modbus")
    t0 = int(re.search(r"(\d+) timeouts", before).group(1))
    t1 = int(re.search(r"(\d+) timeouts", after).group(1))
    rt = int(re.search(r"(\d+) retries", after).group(1))
    check("no station 9: timeout after 1 retry (2 attempts at 300 ms)", bool(m) and t1 == t0 + 2 and rt >= 1, f"timeouts {t0} -> {t1}, retries {rt}")
    out = run(con, "modbus 3 1 0 126")
    check("request limits are checked before sending (126 registers)", "bad request" in out, out.strip())
    st = run(con, "modbus")
    check("master statistics", re.search(r"master\s+\d+ requests, (\d+) ok", st) is not None and int(re.search(r"(\d+) ok", st).group(1)) == 8 and "1 exceptions" in st, st.strip().splitlines()[-1])

passed = sum(1 for _, ok in results if ok)
print(f"\n{passed}/{len(results)} checks passed", flush=True)
transcript.write(f"\n{passed}/{len(results)} checks passed\n")
transcript.flush()
os._exit(0 if passed == len(results) else 1)
