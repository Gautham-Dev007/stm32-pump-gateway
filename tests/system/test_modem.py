#!/usr/bin/env python3
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "../../tools"))
from sim import ROOT, Sim  # noqa: E402
from ec200u_bridge import Bridge  # noqa: E402
from ec200u_emu import EC200U  # noqa: E402

LOGDIR = os.path.join(ROOT, "build/logs/modem")
os.makedirs(LOGDIR, exist_ok=True)
transcript = open(os.path.join(LOGDIR, "modem.log"), "w")
results = []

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

def wait_log(con, rx, start=0, timeout=60):
    end = time.time() + timeout
    r = re.compile(rx)
    while time.time() < end:
        con._pump()
        for line in con.logs[start:]:
            m = r.search(line)
            if m:
                return m
    return None

def history(sim):
    out = sim.monitor("gpioPortD.modem History", 0.8)
    transcript.write("modem pin history:\n" + out + "\n")
    return out

def pulses(hist, pin):
    """Durations (ms) of the pulses on a pin from the model's history."""
    t0 = None
    res = []
    for m in re.finditer(r"t=([\d.]+) " + pin + r"=(\d)", hist):
        t, v = float(m.group(1)), m.group(2)
        if v == "1":
            t0 = t
        elif t0 is not None:
            res.append(t - t0)
            t0 = None
    return res

def session(name, emu, body, pre=()):
    with Sim("renode/gateway.resc", os.path.join(LOGDIR, f"renode_{name}.log"), before_start=list(pre)) as sim:
        con = sim.uart(34567)
        con.strip_logs = True
        bridge = Bridge(emu, monitor=sim.monitor)
        bridge.start()
        try:
            body(sim, con, bridge)
        finally:
            bridge.stop()
            bridge.join(timeout=3)

# ------------------------------------------------------------------ 1. cold start to online
def cold(sim, con, bridge):
    m = wait_log(con, r"modem: online: TEST OPERATOR, CSQ (\d+), IP (\S+)", 0, 150)
    check("cold start reaches 'online' with the operator, CSQ and IP in the log",
          bool(m) and m.group(1) == "23" and m.group(2) == "10.64.12.34", m.group(0) if m else "no online line: " + " | ".join(con.logs[-6:]))
    states = [re.search(r"modem: (power-on|booting|probe|init|sim|registration|data|online)(?::|$)", l) for l in con.logs]
    seq = [s.group(1) for s in states if s]
    order = ["power-on", "booting", "probe", "init", "sim", "registration", "data", "online"]
    check("states pass in order power-on, booting, probe, init, sim, registration, data, online", seq == order, " ".join(seq))
    h = history(sim)
    keys = pulses(h, "PWRKEY")
    vbat_t = re.search(r"t=([\d.]+) VBAT=1", h)
    key_t = re.search(r"t=([\d.]+) PWRKEY=1", h)
    check("VBAT is switched on before PWRKEY is pressed",
          bool(vbat_t and key_t) and float(vbat_t.group(1)) + 400 <= float(key_t.group(1)),
          f"VBAT at {vbat_t.group(1) if vbat_t else '?'} ms, PWRKEY at {key_t.group(1) if key_t else '?'} ms")
    check("PWRKEY held 2.5 s in virtual time (the module needs >= 2 s)", len(keys) == 1 and 2499 <= keys[0] <= 2512, str(keys))
    check("the pin model turned the module on", "module ON: on after" in h)
    out = run(con, "modem")
    check("'modem' reports state, identity, network and data",
          "state     online" in out and "IMEI 866000000000017" in out and "ICCID 8991000000000000001F" in out
          and "IMSI 404450123456789" in out and "TEST OPERATOR" in out and "IP 10.64.12.34" in out and "STATUS on" in out, out.replace("\r\n", " | ")[:300])
    s = len(con.logs)
    run(con, "modem at AT+CSQ")
    m = wait_log(con, r"AT ok \(\d+ ms\): \+CSQ: 23,99", s, 10)
    check("'modem at AT+CSQ' sends a raw command and logs the answer", bool(m))
    # the data context is lost: URC, then the modem re-activates it
    s = len(con.logs)
    bridge.emu.ctx_active = False
    bridge.emu._send(bridge.now(), '+QIURC: "pdpdeact",1')
    m = wait_log(con, r"modem: data$", s, 20)
    m2 = wait_log(con, r"modem: online: .* IP 10\.64\.12\.34", s, 60)
    check("a lost data context (+QIURC pdpdeact) is re-activated", bool(m) and bool(m2))
    # stop and start
    s = len(con.logs)
    run(con, "modem stop")
    m = wait_log(con, r"modem: stopped", s, 90)
    out = run(con, "modem")
    st = sim.monitor("gpioPortD.modem State", 0.6)
    check("'modem stop' powers the module down cleanly (STATUS off)", bool(m) and "state     stopped" in out and "on=0" in st, st.strip()[-60:])
    s = len(con.logs)
    run(con, "modem start")
    m = wait_log(con, r"modem: online: ", s, 150)
    check("'modem start' brings it back online", bool(m))
    out = run(con, "modem")
    mm = re.search(r"(\d+) commands, (\d+) ok, (\d+) errors, (\d+) timeouts", out)
    busy = sum(t.count("+CME ERROR: 14") for _, d, t in bridge.emu.log if d == "tx")
    check("AT statistics: no timeouts, and the only errors are the emulator's 'SIM busy' answers",
          bool(mm) and mm.group(4) == "0" and int(mm.group(3)) == busy and int(mm.group(3)) >= 1, mm.group(0) if mm else out)
    # a reboot of the MCU removes VBAT: the modem is powered up again from scratch
    s = len(con.logs)
    con.send("reboot\r")
    time.sleep(1)
    m = wait_log(con, r"modem: online: ", s, 150)
    h = history(sim)
    check("an MCU reset cuts VBAT; the modem is powered up again and comes online", bool(m) and "VBAT removed" in h and len(pulses(h, "PWRKEY")) >= 2)

session("cold", EC200U(), cold)

# ------------------------------------------------------------------ 2. no SIM
def no_sim(sim, con, bridge):
    m = wait_log(con, r"modem: back-off: no SIM card", 0, 120)
    out = run(con, "modem")
    check("no SIM card: reported, no reset or power cycle", bool(m) and "last failure: no SIM card" in out and "0 resets, 0 power cycles" in out,
          re.search(r"recovery.*", out).group(0) if re.search(r"recovery.*", out) else "")

e = EC200U()
e.sim = "absent"
session("nosim", e, no_sim)

# ------------------------------------------------------------------ 3. modem disabled
def disabled(sim, con, bridge):
    m = wait_log(con, r"modem: starting EC200U", 0, 30)
    run(con, "config set modem.enable 0")
    run(con, "config save")
    s = len(con.logs)
    con.send("reboot\r")
    m = wait_log(con, r"modem: disabled \(modem.enable 0\)", s, 40)
    time.sleep(3)
    st = sim.monitor("gpioPortD.modem State", 0.6)
    out = run(con, "modem")
    check("modem.enable 0: the modem stays off after a reboot (no pulse, STATUS off)", bool(m) and "state     off" in out and "on=0" in st, st.strip()[-50:])

session("disabled", EC200U(), disabled)

passed = sum(1 for _, ok in results if ok)
print(f"\n{passed}/{len(results)} checks passed", flush=True)
transcript.write(f"\n{passed}/{len(results)} checks passed\n")
transcript.flush()
os._exit(0 if passed == len(results) else 1)
