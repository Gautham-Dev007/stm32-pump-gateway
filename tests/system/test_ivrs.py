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

LOGDIR = os.path.join(ROOT, "build/logs/ivrs")
os.makedirs(LOGDIR, exist_ok=True)
transcript = open(os.path.join(LOGDIR, "ivrs.log"), "w")
results = []
ADMIN1, ADMIN2, STRANGER, PIN = "+919800000001", "+919800000002", "+919811111111", "4821"
V_CH, I_CH = (0, 1, 4), (5, 6, 7)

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

def wait_log(con, rx, start=0, timeout=60):
    end = time.time() + timeout
    r = re.compile(rx)
    while time.time() < end:
        con._pump()
        for line in con.logs[start:]:
            if r.search(line):
                return True
        time.sleep(0.1)
    return False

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

emu = EC200U()
v = emu.voice
with Sim("renode/gateway.resc", os.path.join(LOGDIR, "renode_main.log"), before_start=supply_cmds() + load_cmds(8) + ["gpioPortB.contactors Enabled true"]) as sim:
    con = sim.uart(34567)
    con.strip_logs = True
    bridge = Bridge(emu, monitor=sim.monitor)
    bridge.start()
    now = bridge.now

    def keys(s, gap=0.35):
        for ch in s:
            v.dtmf(ch, now())
            time.sleep(gap)

    def spoken():
        return " | ".join(t for _, t in v.spoken)

    def motor_state():
        m = re.search(r"state\s+(\w+)", run(con, "motor"))
        return m.group(1) if m else "?"

    try:
        wait_log(con, r"modem: online: ", 0, 150)
        for k, val in (("admin1", ADMIN1), ("admin2", ADMIN2), ("sms.pin", PIN), ("motor.restart", "0"), ("motor.dry_delay", "30")):
            run(con, f"config set {k} {val}")
        run(con, "config save")
        s = len(con.logs)
        con.send("reboot\r")
        time.sleep(1)
        wait_log(con, r"modem: online: ", s, 150)
        check("setup: AT+CLIP=1 was sent to the module and the voice menu is ready", wait_for(lambda: v.clip == 1, 40) and wait_log(con, r"ivrs: voice menu ready", s, 20),
              run(con, "ivrs").replace("\r\n", " | ")[:140])

        # ---- a stranger is hung up on, not answered
        v.incoming(STRANGER, now())
        ok = wait_for(lambda: v.state == "idle" and v.hangups == 1, 25)
        check("a caller who is not an admin is hung up on (AT+CHUP) and never answered", ok and v.answered == 0 and not v.spoken and motor_state() == "IDLE",
              f"hangups={v.hangups} answered={v.answered}")

        # ---- an admin: answered, PIN, start / status / stop
        v.incoming(ADMIN1, now())
        check("an admin number is answered (ATA)", wait_for(lambda: v.state == "active", 25) and v.answered == 1)
        check("DTMF detection was switched on and the caller is asked for the PIN", wait_for(lambda: v.tone_det == 1 and "Enter your PIN" in spoken(), 25), spoken())
        keys("0000#")
        check("a wrong PIN is refused and the caller can try again", wait_for(lambda: "Wrong PIN. Enter your PIN" in spoken(), 25), spoken())
        keys(PIN + "#")
        check("the right PIN opens the menu (spoken: the choices)", wait_for(lambda: "Welcome" in spoken() and "Press 1 to start" in spoken(), 25), spoken()[-200:])
        check("before the menu key nothing has moved the motor", motor_state() == "IDLE")
        n = len(v.spoken)
        keys("1")
        ok = wait_for(lambda: motor_state() in ("STARTING", "RUNNING"), 20)
        check("key 1 starts the motor", ok, motor_state())
        check("the result is spoken back, then the menu again", wait_for(lambda: len(v.spoken) >= n + 2, 25), " | ".join(t for _, t in v.spoken[n:]))
        ok = wait_for(lambda: motor_state() == "RUNNING", 25)
        n = len(v.spoken)
        keys("3")
        check("key 3 speaks the status (state and current)", wait_for(lambda: any("RUNNING" in t for _, t in v.spoken[n:]), 25) and ok, " | ".join(t for _, t in v.spoken[n:])[:120])
        time.sleep(3)
        keys("2")
        check("key 2 stops the motor", wait_for(lambda: motor_state() in ("STOPPING", "IDLE"), 20), motor_state())
        time.sleep(3)
        keys("*")
        check("star says goodbye and the firmware hangs up", wait_for(lambda: v.state == "idle" and "Goodbye" in spoken(), 25) and v.hangups == 2, f"hangups={v.hangups}")
        out = run(con, "ivrs")
        check("'ivrs' counts the calls, the keys and the commands", bool(re.search(r"calls\s+2: 1 answered, 1 not an admin", out) and re.search(r"3 commands", out)), out.replace("\r\n", " | ")[:260])

        # ---- three wrong PINs lock the caller (the other admin is not affected)
        v.spoken.clear()
        v.incoming(ADMIN1, now())
        wait_for(lambda: v.state == "active" and "Enter your PIN" in spoken(), 25)
        for bad in ("1111#", "2222#", "3333#"):
            keys(bad)
            time.sleep(3)
        check("three wrong PINs: goodbye, hang-up, caller locked", wait_for(lambda: v.state == "idle" and "Wrong PIN. Goodbye" in spoken(), 30), spoken()[-120:])
        before = v.answered
        v.incoming(ADMIN1, now())
        ok = wait_for(lambda: v.state == "idle", 25)
        check("the locked caller is hung up on the next call", ok and v.answered == before, f"answered {v.answered}")
        v.spoken.clear()
        v.incoming(ADMIN2, now())
        check("the other admin is still answered", wait_for(lambda: v.state == "active", 25) and v.answered == before + 1)
        wait_for(lambda: "Enter your PIN" in spoken(), 25)      # the call is established (a hang-up between ATA and its OK would leave a stray OK)
        v.remote_hangup(now())
        check("the far end hangs up in the middle of a call: the menu is ready again, no AT+CHUP needed",
              wait_for(lambda: "state     idle" in run(con, "ivrs"), 20), run(con, "ivrs").replace("\r\n", " | ")[:100])
        time.sleep(3)

        # ---- the other DTMF report form (ASCII code)
        v.dtmf_format = "ascii"
        v.spoken.clear()
        v.incoming(ADMIN2, now())
        wait_for(lambda: v.state == "active" and "Enter your PIN" in spoken(), 25)
        keys(PIN + "#")
        ok = wait_for(lambda: "Welcome" in spoken(), 25)
        check("keys reported as ASCII codes (+QTONEDET: 52 ...) are understood too", ok, f"spoken={spoken()[-80:]!r} emu={v.state} tone={v.tone_det} fw={run(con, 'ivrs')}".replace("\r\n", " | ")[:400])
        transcript.write("emulator traffic (last 30): " + " || ".join(f"{d}:{t.strip()}" for _, d, t in emu.log[-30:]).replace("\r\n", " ") + "\n")
        v.remote_hangup(now())
        v.dtmf_format = "char"
        time.sleep(3)

        # ---- a module firmware without DTMF detection: never a menu that cannot work
        v.dtmf_support = False
        v.spoken.clear()
        h = v.hangups
        v.incoming(ADMIN2, now())
        ok = wait_for(lambda: v.state == "idle" and v.hangups == h + 1, 30)
        check("QTONEDET refused by the module: the caller is told, and the call is ended", ok and "Keypad input is not available" in spoken() and motor_state() in ("IDLE", "STOPPING"), spoken())
        v.dtmf_support = True
        time.sleep(3)

        # ---- SIM profile with voice off: the firmware does not touch the call
        run(con, "config set sim.profile 2")
        time.sleep(3)
        a = v.answered
        v.incoming(ADMIN2, now())
        time.sleep(10)
        check("IoT SIM profile (voice off): the call is neither answered nor rejected by the firmware", v.answered == a and v.state == "ringing" and "state     off" in run(con, "ivrs"),
              f"state={v.state}")
        v.remote_hangup(now())
        mm = re.search(r"(\d+) commands, (\d+) ok, (\d+) errors, (\d+) timeouts", run(con, "modem"))
        check("no AT command timed out", bool(mm) and mm.group(4) == "0", mm.group(0) if mm else "")
    finally:
        bridge.stop()
        bridge.join(timeout=3)

passed = sum(results)
print(f"\n{passed}/{len(results)} checks passed", flush=True)
transcript.write(f"\n{passed}/{len(results)} checks passed\n")
transcript.flush()
os._exit(0 if passed == len(results) else 1)
