#!/usr/bin/env python3
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from sim import ROOT, Sim  # noqa: E402

EE = "sysbus.i2c1.eeprom"
LOGDIR = os.path.join(ROOT, "build/logs/config")
os.makedirs(LOGDIR, exist_ok=True)
EE_FILE = os.path.join(LOGDIR, "eeprom.bin")
if os.path.exists(EE_FILE):
    os.remove(EE_FILE)                      # start from a blank (factory) EEPROM
transcript = open(os.path.join(LOGDIR, "config.log"), "w")
results = []

def check(name, ok, detail=""):
    results.append((name, ok))
    line = f"{'PASS' if ok else 'FAIL'}  {name}" + (f"  ({detail})" if detail else "")
    print(line)
    transcript.write(line + "\n")

def run(con, line, timeout=10):
    out = con.cmd(line, timeout=timeout)
    transcript.write(f"> {line}\n{out}\n")
    return out

def prop(sim, name):
    out = sim.monitor(f"{EE} {name}", 0.6)
    m = re.findall(r"^\s*(0x[0-9A-Fa-f]+|-?\d+|True|False)\s*$", out, re.M)
    if not m:
        raise RuntimeError(f"no value for {name}: {out!r}")
    v = m[-1]
    return v == "True" if v in ("True", "False") else int(v, 0)

def boot(con, timeout=20):
    m, text = con.expect(r"cfg: ([^\r\n]+)\r\n", timeout)
    transcript.write(text + "\n")
    con.expect(r"> ", 5)
    return m.group(1)

def reboot(con):
    con.buf = ""
    con.send("reboot\r")
    return boot(con)

persist = [f"{EE} PersistFile @{EE_FILE}"]
with Sim("renode/gateway.resc", os.path.join(LOGDIR, "renode.log"), before_start=persist) as sim:
    con = sim.uart(34567)
    msg = boot(con)
    check("blank EEPROM -> defaults", "using defaults" in msg, msg)
    out = run(con, "config get telemetry.period")
    check("default telemetry period 300 s", "= 300" in out, out.strip())
    check("WP high after boot (EEPROM protected)", prop(sim, "WriteProtected") is True)

    out = run(con, "eeprom wptest")
    check("write-protect test: write with WP high ignored", "PASS" in out, out.strip())
    check("model saw the rejected write", prop(sim, "RejectedWrites") >= 1)

    out = run(con, "config set apn jionet")
    check("set apn", "apn = jionet" in out, out.strip())
    run(con, "config set admin1 +919876543210")
    run(con, "config set sms.pin 4321")
    run(con, "config set motor.flc 125")
    out = run(con, "config set mqtt.port 99999")
    check("range check rejects mqtt.port 99999", "out of range" in out, out.strip())
    out = run(con, "config set admin2 12ab")
    check("phone number validation", "error" in out, out.strip())
    out = run(con, "config get sms.pin")
    check("secret is masked", "= ***" in out, out.strip())
    out = run(con, "status")
    check("status shows unsaved changes", "unsaved changes" in out)

    pages0 = prop(sim, "PageWrites")
    out = run(con, "config save")
    pages = prop(sim, "PageWrites") - pages0
    check("save -> slot A, seq 1", "saved to slot A, seq 1" in out, out.strip())
    check("save programmed 18 pages (17 payload + header)", pages == 18, f"{pages} pages")
    check("WP high again after the save", prop(sim, "WriteProtected") is True)
    dump = sim.monitor(f"{EE} Dump 0 16", 0.6)
    line = next((l for l in dump.splitlines() if l.startswith("0000:")), "")
    check("record magic 'CFG1' at 0x0000", "43 46 47 31" in line, line.strip())

    msg = reboot(con)
    check("reboot -> loaded from slot A seq 1", "slot A, seq 1" in msg, msg)
    out = run(con, "config get apn") + run(con, "config get admin1") + run(con, "config get motor.flc")
    check("settings survived reboot", "jionet" in out and "+919876543210" in out and "= 125" in out)

    # Power cut during a save: the model drops every page write after the first 3.
    run(con, "config set apn power-cut-apn")
    sim.monitor(f"{EE} PowerFailAfterPages 3", 0.5)
    out = run(con, "config save")
    check("interrupted save reported", "save failed" in out, out.strip())
    sim.monitor(f"{EE} PowerFailAfterPages -1", 0.5)
    msg = reboot(con)
    out = run(con, "config get apn")
    check("after power cut: previous settings (slot A seq 1)", "slot A, seq 1" in msg and "jionet" in out,
          f"{msg} / {out.strip()}")

    run(con, "config set apn second")
    out = run(con, "config save")
    check("next save -> slot B, seq 2", "slot B, seq 2" in out, out.strip())

    # Corrupt one payload byte of the newest record (slot B) -> fall back to slot A.
    b = int(re.findall(r"0840: ([0-9A-F]{2})", sim.monitor(f"{EE} Dump 0x0840 1", 0.6))[-1], 16)
    sim.monitor(f"{EE} Poke 0x0840 {b ^ 0xFF}", 0.5)
    msg = reboot(con)
    out = run(con, "config get apn")
    check("corrupted slot B -> slot A used", "slot A, seq 1" in msg and "other slot empty or invalid" in msg
          and "jionet" in out, msg)
    out = run(con, "config save")
    check("save after corruption rewrites slot B (seq 2)", "slot B, seq 2" in out, out.strip())
    out = run(con, "eeprom stats")
    check("eeprom stats", "page writes" in out, out.strip())

# Restart the whole simulator with the same EEPROM file: settings must still be there.
with Sim("renode/gateway.resc", os.path.join(LOGDIR, "renode2.log"), before_start=persist) as sim:
    con = sim.uart(34567)
    msg = boot(con)
    out = run(con, "config get apn") + run(con, "config get admin1")
    check("settings survive a simulator restart", "slot B, seq 2" in msg and "jionet" in out
          and "+919876543210" in out, msg)
    out = run(con, "config")
    check("config listing complete (57 keys)", out.count("\r\n  ") + (1 if out.startswith("  ") else 0) >= 56
          and "motor.iimbalance" in out and "modbus.timeout" in out, f"{len(out)} chars")

failed = [n for n, ok in results if not ok]
summary = f"\n{len(results) - len(failed)}/{len(results)} checks passed"
print(summary)
transcript.write(summary + "\n")
sys.exit(1 if failed else 0)
