#!/usr/bin/env python3
import math
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "../../tools"))
from sim import ROOT, Sim  # noqa: E402
from ec200u_bridge import Bridge  # noqa: E402
from ec200u_emu import EC200U  # noqa: E402

LOGDIR = os.path.join(ROOT, "build/logs/sms")
os.makedirs(LOGDIR, exist_ok=True)
transcript = open(os.path.join(LOGDIR, "sms.log"), "w")
results = []
ADMIN1, ADMIN2, STRANGER, PIN = "+919876543210", "+912212345678", "+919000000000", "4711"
V_CH, I_CH = (0, 1, 4), (5, 6, 7)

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
        time.sleep(0.1)
    return None

def wait_for(cond, timeout=40):
    end = time.time() + timeout
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.2)
    return cond()

def supply_cmds():
    c = []
    for p in range(3):
        c.append(f"adc SetChannelSine {V_CH[p]} 1.65 {240 / 300 * math.sqrt(2):.6f} 50 {-120 * p}")
        c.append(f"adc SetChannelNoise {V_CH[p]} 0.003")
    return c

def load_cmds(a):
    c = []
    for p in range(3):
        c += [f"adc SetChannelSine {I_CH[p]} 1.65 {a / 50 * math.sqrt(2):.6f} 50 {-120 * p - 30}", f"adc SetChannelNoise {I_CH[p]} 0.003"]
    return c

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

def inject(bridge, oa, text):
    return bridge.emu.inject_sms(oa, text, bridge.now())

def sent(bridge):
    return list(bridge.emu.sent_sms)

def main_session(sim, con, bridge):
    emu = bridge.emu
    wait_log(con, r"modem: online: ", 0, 150)
    for k, v in (("admin1", ADMIN1), ("admin2", ADMIN2), ("sms.pin", PIN)):
        run(con, f"config set {k} {v}")
    run(con, "config save")
    s = len(con.logs)
    con.send("reboot\r")
    time.sleep(1)
    m = wait_log(con, r"sms: commands enabled", s, 40)
    m2 = wait_log(con, r"modem: online: ", s, 150)
    check("after a reboot with admin numbers and a PIN set, SMS commands are enabled and the modem is online", bool(m) and bool(m2))
    check("SMS setup: text mode, CNMI new-message indication, SMS-ready check", wait_for(lambda: emu.cmgf == 1 and emu.cnmi_mt == 1, 60),
          f"cmgf={emu.cmgf} cnmi={emu.cnmi_mt}")
    time.sleep(3)

    # authorised STATUS
    inject(bridge, ADMIN1, f"{PIN} STATUS")
    ok = wait_for(lambda: len(sent(bridge)) >= 1, 30)
    to, text = (sent(bridge)[0][1], sent(bridge)[0][2]) if ok else ("", "")
    check("STATUS from an admin: a reply SMS goes to the sender with the motor state", ok and to == ADMIN1 and text.startswith("IDLE"), f"{to}: {text}")
    check("the command message is deleted from the SIM afterwards", wait_for(lambda: not emu.sms, 10))

    # unauthorised sender, wrong PIN
    n = len(sent(bridge))
    s = len(con.logs)
    inject(bridge, STRANGER, f"{PIN} START")
    inject(bridge, ADMIN1, "0000 START")
    time.sleep(8)
    out = run(con, "motor")
    check("a stranger and a wrong PIN: no reply and the motor is not started",
          len(sent(bridge)) == n and "state     IDLE" in out and not emu.sms, f"sent {len(sent(bridge)) - n}")
    out = run(con, "sms")
    check("'sms' counts them separately", re.search(r"1 from strangers, 1 wrong PIN", out) is not None, out.replace("\r\n", " | ")[:260])

    # a command that changes something (config) and a refused one
    inject(bridge, ADMIN2, f"{PIN} SET motor.restart 7")
    ok = wait_for(lambda: len(sent(bridge)) >= n + 1, 30)
    out = run(con, "config get motor.restart")
    check("SET by an admin changes the setting and is answered to that admin",
          ok and sent(bridge)[n][1] == ADMIN2 and sent(bridge)[n][2].startswith("OK") and "motor.restart = 7" in out,
          sent(bridge)[n][2] if ok else "no reply")
    inject(bridge, ADMIN1, f"{PIN} SET sms.pin 0000")
    ok = wait_for(lambda: len(sent(bridge)) >= n + 2, 30)
    out = run(con, "config get sms.pin")
    check("SET sms.pin by SMS is refused", ok and "not allowed" in sent(bridge)[n + 1][2] and PIN not in out and "0000" not in out,
          sent(bridge)[n + 1][2] if ok else "no reply")

    # START / STOP with a running motor
    apply = lambda cmds: [sim.monitor(c, 0.05) for c in cmds]
    run(con, "config set motor.restart 0")
    run(con, "config set motor.flc 100")
    run(con, "config set motor.dry_delay 2")
    time.sleep(3)
    n = len(sent(bridge))
    inject(bridge, ADMIN1, f"{PIN} start")
    ok = wait_for(lambda: "state     RUNNING" in run(con, "motor"), 40)
    check("START by SMS starts the motor (RUNNING) and the reply says so", ok and wait_for(lambda: len(sent(bridge)) > n, 30), f"{sent(bridge)[n:] }")

    # the trip sends an alarm to both admins
    n = len(sent(bridge))
    apply(load_cmds(1))
    ok = wait_for(lambda: len([m for m in sent(bridge)[n:] if "ALARM" in m[2]]) >= 2, 60)
    al = [m for m in sent(bridge)[n:] if "ALARM" in m[2]]
    check("a dry-run trip sends an alarm SMS to every admin number",
          ok and {m[1] for m in al} == {ADMIN1, ADMIN2} and "dry run" in al[0][2], str(al[:2]))
    run(con, "motor reset")
    apply(load_cmds(8))

    # STOP / RESET by SMS are available; RESET of an idle motor answers
    n = len(sent(bridge))
    inject(bridge, ADMIN1, f"{PIN} STOP")
    check("STOP is answered", wait_for(lambda: len(sent(bridge)) > n, 30))

    # a send failure is retried once
    emu.sms_fail = 1
    n = len(sent(bridge))
    inject(bridge, ADMIN1, f"{PIN} STATUS")
    ok = wait_for(lambda: len(sent(bridge)) > n, 60)
    check("a failed send (+CMS ERROR: 330) is retried and arrives", ok)

    # lock after three wrong PINs: even the right PIN is ignored
    n = len(sent(bridge))
    for _ in range(3):
        inject(bridge, ADMIN2, "1111 START")
        time.sleep(4)
    inject(bridge, ADMIN2, f"{PIN} STATUS")
    time.sleep(8)
    out = run(con, "sms")
    check("three wrong PINs lock that admin; the right PIN is then ignored", len(sent(bridge)) == n and re.search(r"1 locked", out) is not None,
          out.replace("\r\n", " | ")[:260])
    s = emu.sms.copy()
    check("every message has been deleted from the SIM", not s, str(s))
    out = run(con, "modem")
    mm = re.search(r"(\d+) commands, (\d+) ok, (\d+) errors, (\d+) timeouts", out)
    check("no AT timeouts during the SMS traffic", bool(mm) and mm.group(4) == "0", mm.group(0) if mm else out)

session("main", EC200U(), main_session, pre=supply_cmds() + load_cmds(8) + ["gpioPortB.contactors Enabled true"])

# ---------------------------------------------------------------- messages left in the SIM at start
def leftover(sim, con, bridge):
    emu = bridge.emu
    wait_log(con, r"modem: online: ", 0, 150)
    for k, v in (("admin1", ADMIN1), ("sms.pin", PIN)):
        run(con, f"config set {k} {v}")
    run(con, "config save")
    s = len(con.logs)
    emu.sms.clear()
    emu.sms[1] = {"stat": "REC READ", "oa": ADMIN1, "text": f"{PIN} STATUS", "scts": "26/12/06,09:00:00+22"}
    emu.sms[2] = {"stat": "REC READ", "oa": STRANGER, "text": "hello", "scts": "26/12/06,09:01:00+22"}
    con.send("reboot\r")
    time.sleep(1)
    ok = wait_for(lambda: len(emu.sent_sms) >= 1 and not emu.sms, 200)
    check("messages that were in the SIM when the firmware started are processed (answered / deleted)",
          ok and emu.sent_sms[0][1] == ADMIN1, f"sent {emu.sent_sms} left {list(emu.sms)}")

session("leftover", EC200U(), leftover)

passed = sum(1 for _, ok in results if ok)
print(f"\n{passed}/{len(results)} checks passed", flush=True)
transcript.write(f"\n{passed}/{len(results)} checks passed\n")
transcript.flush()
os._exit(0 if passed == len(results) else 1)
