#!/usr/bin/env python3
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "../../tools"))
from sim import ROOT, Sim  # noqa: E402
from esp_bridge import EspBridge  # noqa: E402

LOGDIR = os.path.join(ROOT, "build/logs/ble")
os.makedirs(LOGDIR, exist_ok=True)
transcript = open(os.path.join(LOGDIR, "ble.log"), "w")
results = []

def check(name, ok, detail=""):
    results.append(ok)
    line = f"{'PASS' if ok else 'FAIL'}  {name}" + (f"  ({detail})" if detail else "")
    print(line, flush=True)
    transcript.write(line + "\n")
    transcript.flush()

def run(con, line, timeout=10):
    out = con.cmd(line, timeout=timeout)
    transcript.write(f"> {line}\n{out}\n")
    return out

def wait_for(cond, timeout=30):
    end = time.time() + timeout
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.2)
    return cond()

def wait_log(con, rx, start=0, timeout=60):
    r = re.compile(rx)
    end = time.time() + timeout
    while time.time() < end:
        con._pump()
        for line in con.logs[start:]:
            if r.search(line):
                return line
        time.sleep(0.2)
    return None

def answer(bridge, before=b""):
    """The text in the answer characteristic once it changed."""
    wait_for(lambda: bridge.phone_read() != before, 8)
    return (bridge.phone_read() or b"").decode(errors="replace")

def phone(bridge, text):
    old = bridge.phone_read()
    bridge.phone_write(text)
    ok = wait_for(lambda: bridge.phone_read() != old or text.startswith("0000"), 8)
    time.sleep(0.5)
    return (bridge.phone_read() or b"").decode(errors="replace"), ok

with Sim("renode/gateway.resc", os.path.join(LOGDIR, "renode.log")) as sim:
    con = sim.uart(34567)
    con.strip_logs = True
    bridge = EspBridge(monitor=sim.monitor)
    bridge.start()
    emu = bridge.emu
    try:
        con.expect(r"for commands", 20)
        time.sleep(4)                 # the simulator runs slowly for the first seconds
        out = run(con, "esp", 30)
        check("BLE is off until it is enabled (ble.enable 0): the module is not started", "state     off" in out and emu.boots == 0, out.replace("\r\n", " | ")[:120])
        for k, v in (("modem.enable", "0"), ("sms.pin", "4821"), ("ble.name", "GW-Test"), ("ble.enable", "1")):
            run(con, f"config set {k} {v}")
        run(con, "config save")
        s = len(con.logs)
        con.send("reboot\r")
        time.sleep(1)
        ok = wait_log(con, r"esp: advertising", s, 60) is not None
        check("after a reboot with ble.enable 1 the module starts and the firmware reaches 'advertising'", ok and emu.boots == 1, f"boots {emu.boots}")
        cmds = [c for c in emu.log]
        want = ["ATE0", "AT+BLEINIT=2", 'AT+BLENAME="GW-Test"', "AT+BLEGATTSSRVCRE", "AT+BLEGATTSSRVSTART", "AT+BLEADVSTART"]
        check("the commands arrive in the order the manual requires, and the name is the setting", cmds[:6] == want and emu.name == "GW-Test" and emu.advertising, cmds[:8])
        hist = sim.monitor("gpioPortD.esp History", 0.8)
        en = [(float(m.group(1)), int(m.group(2))) for m in re.finditer(r"t=([\d.]+) EN=(\d)", hist)]
        st = sim.monitor("gpioPortD.esp State", 0.8)
        rises = [i for i in range(1, len(en)) if en[i][1] == 1 and en[i - 1][1] == 0]
        gap_ok = bool(rises) and all(en[i][0] - en[i - 1][0] >= 100 for i in rises)
        check("EN is held low at least 100 ms before the module starts, IO0 is high (normal boot, not download mode)", gap_ok and "io0=1" in st and "download=0" in st, f"{st.strip()[:60]}; edges {en[:4]}")

        check("no client yet: 'esp' says so", "no client" in run(con, "esp"))
        bridge.connect_phone()
        ok = wait_for(lambda: "a client is connected" in run(con, "esp"), 10)
        check("a phone connects: the firmware knows (+BLECONN)", ok and emu.conn == 0)

        # --- commissioning over BLE ---
        a, ok = phone(bridge, "4821 SET apn ble.example.net")
        check("a write 'PIN SET apn ...' is executed and answered 'OK' in the answer characteristic", a.startswith("OK") and "ble.example.net" in run(con, "config get apn"), a)
        a, _ = phone(bridge, "4821 SET admin1 +919876543210")
        check("a phone number can be set over BLE", a.startswith("OK") and "+919876543210" in run(con, "config get admin1"), a)
        a, _ = phone(bridge, "4821 SET mqtt.host broker.example.com")
        check("the server (MQTT host) can be set over BLE", a.startswith("OK") and "broker.example.com" in run(con, "config get mqtt.host"), a)
        a, _ = phone(bridge, "4821 SET motor.flc 125")
        out = run(con, "config get motor.flc")
        check("a threshold can be set over BLE", a.startswith("OK") and "125" in out, f"{a} | {out.strip()[:50]}")
        a, _ = phone(bridge, "4821 GET apn")
        check("a value can be read: GET apn", "ble.example.net" in a, a)
        a, _ = phone(bridge, "4821 STATUS")
        check("STATUS is answered with the motor state", re.match(r"(IDLE|STARTING|RUNNING|STOPPING|TRIPPED|LOCKOUT)", a) is not None, a)
        for key in ("sms.pin 1111", "mqtt.key secret", "mqtt.pass secret", "sim.whitelist evil.com"):
            a, _ = phone(bridge, f"4821 SET {key}")
            check(f"a secret cannot be set over BLE: {key.split()[0]}", "not allowed" in a, a)
        a, _ = phone(bridge, "4821 FLY")
        check("an unknown command is answered with an error", a.startswith("ERR unknown"), a)
        a, _ = phone(bridge, "4821 SAVE")
        check("SAVE writes the settings to the EEPROM", a.startswith("OK"), a)

        # --- the access rules ---
        a, _ = phone(bridge, "0000 SET apn hacked")
        check("a wrong PIN is answered 'ERR denied' and changes nothing", a == "ERR denied" and "hacked" not in run(con, "config get apn"), a)
        phone(bridge, "1111 STATUS")
        phone(bridge, "2222 STATUS")
        a, _ = phone(bridge, "4821 STATUS")
        check("three wrong PINs in a row lock BLE commands: not even the right PIN works", a == "ERR denied" and "LOCKED" in run(con, "esp"), a)
        out = run(con, "esp")
        check("the console counts the wrong PINs and the locked write", re.search(r"3 wrong PIN, 1 while locked", out) is not None, out.replace("\r\n", " | ")[:200])
        a, _ = phone(bridge, "4821 GET apn")
        check("still locked for later writes", a == "ERR denied", a)

        # --- disconnect and the module restarting by itself ---
        bridge.disconnect_phone()
        ok = wait_for(lambda: emu.advertising, 10)
        check("the phone disconnects: advertising starts again", ok and "no client" in run(con, "esp"))
        s = len(con.logs)
        n0 = emu.boots
        bridge._later(lambda now: emu.boot(now))      # the module restarts (brown-out): it prints ready again
        ok = wait_log(con, r"esp: advertising", s, 40) is not None
        check("the module restarts by itself: the firmware sets it up again", ok and emu.advertising and emu.log[-6:] == want, emu.log[-6:])

        # --- the settings survive a reboot ---
        s = len(con.logs)
        con.send("reboot\r")
        time.sleep(1)
        wait_log(con, r"esp: advertising", s, 60)
        out = run(con, "config get apn") + run(con, "config get admin1") + run(con, "config get mqtt.host")
        check("after a reboot the settings written over BLE are still there", "ble.example.net" in out and "+919876543210" in out and "broker.example.com" in out, out.replace("\r\n", " | ")[:140])
        check("the module was started again by the reboot, with the same name", emu.boots >= 2 and emu.name == "GW-Test" and emu.advertising)
        bridge.connect_phone()
        wait_for(lambda: "a client is connected" in run(con, "esp"), 10)
        a, _ = phone(bridge, "4821 GET apn")
        check("BLE works again after the reboot (the lock was only in RAM)", "ble.example.net" in a, a)
        out = run(con, "esp")
        check("no AT command to the module timed out during the whole test", re.search(r"\b0 AT time-outs", out) is not None, out.replace("\r\n", " | ")[-120:])

        # --- stop and start from the console ---
        run(con, "esp stop")
        time.sleep(1)
        st = sim.monitor("gpioPortD.esp State", 0.8)
        check("'esp stop' puts the module in reset (EN low)", "en=0" in st and "state     off" in run(con, "esp"), st.strip())
        b = emu.boots
        run(con, "esp start")
        ok = wait_for(lambda: emu.boots == b + 1 and emu.advertising, 30)
        check("'esp start' starts it again", ok)
    finally:
        bridge.stop()

failed = results.count(False)
summary = f"\n{len(results) - failed}/{len(results)} checks passed"
print(summary)
transcript.write(summary + "\n")
sys.exit(1 if failed else 0)
