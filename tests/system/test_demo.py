#!/usr/bin/env python3
"""The interview demo, tested the way it is used: `./demo.sh` is started and driven through the same /api the browser"""
import json
import os
import re
import signal
import subprocess
import sys
import time
import urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import ports  # noqa: E402
from sim import ROOT  # noqa: E402  (also turns SIGTERM into a clean exit)

DEMO_PORTS = ports.SIM_PORTS + ports.BROKER_PORTS + ports.WEB_PORTS
OUT = os.path.join(ROOT, "build/logs/demo/test_demo_output.log")
results = []

def check(name, ok, detail=""):
    results.append(bool(ok))
    print(("PASS  " if ok else "FAIL  ") + name + (f"  [{detail}]" if detail else ""), flush=True)
    return ok

def api(cmd):
    req = urllib.request.Request("http://127.0.0.1:8080/api", data=json.dumps({"cmd": cmd}).encode(), method="POST")
    with urllib.request.urlopen(req, timeout=90) as r:
        return json.load(r)["out"]

def motor():
    out = api("motor")
    state = re.search(r"state\s+(\w+)", out)
    cause = re.search(r"last trip ([^\r\n]+)", out)
    return (state.group(1) if state else "?"), (cause.group(1).strip() if cause else "?")

def wait_state(wanted, timeout):
    end = time.time() + timeout
    while True:
        s, c = motor()
        if s == wanted or time.time() > end:
            return s, c
        time.sleep(1)

def start_motor():
    """Press Start like the presenter does; only the restart delay is worth waiting for."""
    end = time.time() + 40
    while True:
        out = api("motor start")
        if out.strip() == "ok":
            return wait_state("RUNNING", 20)[0] == "RUNNING", "ok"
        if "restart delay" not in out or time.time() > end:
            return False, out
        time.sleep(2)

def fault_cycle(name, cause, final_state="TRIPPED", timeout=30, reset="ok"):
    ok, why = start_motor()
    if not check(f"{name}: the motor starts", ok, why):
        return
    time.sleep(3)
    s, _ = motor()
    check(f"{name}: no trip with a healthy supply", s == "RUNNING", s)
    api(f"fault {name}")
    if name == "welded":
        time.sleep(1)
        api("motor stop")          # a welded contactor shows only when the motor should be off
    s, c = wait_state(final_state, timeout)
    check(f"{name}: {final_state} with cause '{cause}'", (s, c) == (final_state, cause), f"{s}, {c}")
    api("fault normal")
    time.sleep(3)
    out = api("motor reset").strip()
    check(f"{name}: reset after clearing the fault answers '{reset}'", out.endswith(reset), out)

def wait_prompt(proc, timeout):
    end = time.time() + timeout
    while time.time() < end and proc.poll() is None:
        with open(OUT, errors="replace") as f:
            if "demo> " in f.read():
                return True
        time.sleep(1)
    return False

def main():
    ports.require_free(DEMO_PORTS)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    env = dict(os.environ, PYTHONUNBUFFERED="1")
    with open(OUT, "w") as log:
        demo = subprocess.Popen([os.path.join(ROOT, "demo.sh"), "--no-browser"], stdin=subprocess.PIPE, stdout=log,
                                stderr=subprocess.STDOUT, env=env, cwd=ROOT)
    try:
        if not check("./demo.sh reaches its prompt", wait_prompt(demo, 220), "see " + OUT):
            return
        with open(OUT) as f:
            check("the modem came online (no warning)", "WARNING" not in f.read())

        second = subprocess.run([os.path.join(ROOT, "demo.sh"), "--no-browser"], stdin=subprocess.DEVNULL,
                                capture_output=True, text=True, timeout=60)
        check("a second ./demo.sh is refused and names the cause", second.returncode != 0 and
              "already in use" in second.stderr and "--stop" in second.stderr, second.stderr.splitlines()[0:1])
        check("the first demo still answers after that", motor()[0] == "IDLE", motor()[0])

        out = api("motor reset").strip()
        check("reset with nothing tripped says so", out.startswith("nothing to reset"), out)

        fault_cycle("phaseloss", "phase loss (supply)")
        fault_cycle("overvoltage", "over-voltage")
        fault_cycle("undervoltage", "under-voltage")
        fault_cycle("dryrun", "dry run", timeout=45)
        fault_cycle("currentimbalance", "current imbalance")
        fault_cycle("welded", "contactor fault", final_state="LOCKOUT")

        ok, why = start_motor()     # the seventh start of the run
        check("a seventh start within the hour is accepted", ok, why)
        api("motor stop")
        wait_state("IDLE", 20)

        r = api("sms STATUS")
        check("SMS from the admin is answered", r.startswith("reply: ") and "(none)" not in r, r)
        r = api("stranger STATUS")
        check("SMS from a stranger is ignored", "ignored" in r, r)
        r = api("ble STATUS")
        check("a BLE write is answered", r.startswith("answer: ") and len(r) > 12 and "ERR" not in r, r)
        r = api("cmd GET motor.flc")
        check("a signed MQTT command is answered", "OK: motor.flc = 100" in r, r)
        api("call")
        time.sleep(5)
        r = api("keys 4821#")
        check("voice call: the PIN opens the menu", "press 1" in r.lower(), r)
        r = api("key 3")
        check("voice call: key 3 speaks the status", "IDLE" in r.upper(), r)
        api("hangup")

        def node13():
            m = re.search(r"^\s*13\s+(\S+)", api("console lora nodes"), re.M)
            return m.group(1) if m else "?"

        def wait_node(state, timeout):
            end = time.time() + timeout
            while node13() != state and time.time() < end:
                time.sleep(5)
            return node13()

        s = wait_node("online", 90)
        check("LoRa node 13 is online", s == "online", s)
        api("lora off 13")
        s = wait_node("offline", 150)
        check("LoRa node 13 switched off shows offline", s == "offline", s)
        api("lora on 13")
        s = wait_node("online", 90)
        check("LoRa node 13 comes back", s == "online", s)

        # overload last: the thermal image then refuses a reset for many minutes
        fault_cycle("overload", "overload", timeout=120, reset="motor still hot")
    finally:
        demo.send_signal(signal.SIGTERM)     # as when the terminal is closed or `timeout` fires
        try:
            demo.wait(timeout=40)
        except subprocess.TimeoutExpired:
            demo.kill()
        time.sleep(2)
        left = ports.holders(DEMO_PORTS)
        check("after SIGTERM no simulator, broker or web server is left", not left,
              {p: v[1][:40] for p, v in left.items()})
        if left:
            ports.stop()

    sc = subprocess.run([os.path.join(ROOT, "demo.sh"), "--selfcheck", "--no-browser"], stdin=subprocess.DEVNULL,
                        capture_output=True, text=True, timeout=400)
    check("the dashboard shows live data from the firmware (--selfcheck)", sc.returncode == 0,
          " | ".join(x for x in sc.stdout.splitlines() if x.startswith("FAIL"))[:200])
    check("and it leaves nothing behind either", not ports.holders(DEMO_PORTS))

try:
    main()
except Exception as e:
    check("the test ran to the end", False, f"{type(e).__name__}: {e}")
print(f"{sum(results)}/{len(results)} checks passed")
sys.exit(0 if results and all(results) else 1)
