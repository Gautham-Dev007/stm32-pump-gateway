#!/usr/bin/env python3
import json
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
import mosq  # noqa: E402

LOGDIR = os.path.join(ROOT, "build/logs/mqtt")
os.makedirs(LOGDIR, exist_ok=True)
transcript = open(os.path.join(LOGDIR, "mqtt.log"), "w")
results = []
IMEI = "866000000000017"
ROOTT = f"ctx/{IMEI}"
KEY = "test-key-0123456789"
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

def ts_secs(ts):
    h, m, s = (int(x) for x in ts[11:19].split(":"))
    return h * 3600 + m * 60 + s

broker = mosq.Broker(logdir=LOGDIR).start()
sub = mosq.Sub(f"{ROOTT}/#")

with Sim("renode/gateway.resc", os.path.join(LOGDIR, "renode_main.log"), before_start=supply_cmds() + load_cmds(8) + ["gpioPortB.contactors Enabled true"]) as sim:
    con = sim.uart(34567)
    con.strip_logs = True
    emu = EC200U()
    bridge = Bridge(emu, monitor=sim.monitor)
    bridge.start()
    try:
        wait_log(con, r"modem: online: ", 0, 150)
        out = run(con, "mqtt")
        check("default: MQTT is off (nothing leaves the device before it is switched on)", "enabled   no" in out and "state     idle" in out, out.replace("\r\n", " | ")[:120])
        check("default telemetry period is 300 s (one packet every 5 minutes)", "telemetry.period = 300" in run(con, "config get telemetry.period"))
        run(con, "rtc set 2026-12-06 10:00:30")
        for k, v in (("mqtt.host", "127.0.0.1"), ("mqtt.port", str(mosq.PORT)), ("mqtt.key", KEY), ("telemetry.period", "10"), ("mqtt.enable", "1")):
            run(con, f"config set {k} {v}")
        s = len(con.logs)
        m = wait_log(con, rf"mqtt: connected to 127.0.0.1:{mosq.PORT} as ctx-{IMEI}", s, 150)
        check("the firmware configures, opens, connects and subscribes (log line with broker and client id)", bool(m))
        st = sub.wait_for(lambda m: m[1] == f"{ROOTT}/status", 30)
        late = mosq.Sub(f"{ROOTT}/status")      # a subscriber that comes later gets the RETAINED message
        lt = late.wait_for(lambda m: True, 10)
        j = json.loads(lt[0][4]) if lt else {}
        check("mosquitto_sub: retained online status on ctx/<IMEI>/status with firmware version (seen by a late subscriber)",
              bool(st) and bool(lt) and lt[0][2] and j.get("state") == "online" and j.get("fw") == "0.9.0", lt[0][4] if lt else "nothing")
        late.stop()
        out = run(con, "mqtt")
        check("'mqtt' shows connected, downlink on", "state     connected" in out and "downlink on" in out, out.replace("\r\n", " | ")[:200])
        will = emu.mqtt.cfg["will"]
        check("the will (QoS 1, retained, ctx/<IMEI>/status, {\"state\":\"offline\"}) was set before the connect",
              will is not None and will["topic"] == f"{ROOTT}/status" and will["qos"] == 1 and will["retain"] == 1 and will["payload"] == b'{"state":"offline"}', str(will))

        # ---- telemetry aligned to the RTC
        tel = lambda: [m for m in sub.msgs if m[1] == f"{ROOTT}/telemetry"]
        ok = wait_for(lambda: len(tel()) >= 4, 90)
        js = [json.loads(m[4]) for m in tel()[:4]] if ok else []
        check("telemetry arrives as JSON with time, state, V L-L, currents, frequency, relays, signal",
              ok and all(k in js[0] for k in ("ts", "up", "st", "th", "v", "i", "f", "rly", "csq")) and js[0]["st"] == "IDLE" and abs(js[0]["v"][0] - 415.7) < 4,
              json.dumps(js[0]) if js else "no telemetry")
        secs = [ts_secs(x["ts"]) for x in js]
        check("telemetry is aligned to the RTC: every packet falls in the first second(s) of a 10 s slot, one per slot",
              ok and all(s % 10 in (0, 1) for s in secs) and all(b - a == 10 for a, b in zip(secs, secs[1:])), str(secs))
        arr = [m[0] for m in tel()[:4]]
        gaps = [b - a for a, b in zip(arr, arr[1:])]
        check("the packets reach the independent subscriber about 10 s apart (wall clock)", ok and all(7 < g < 13 for g in gaps), str([round(g, 1) for g in gaps]))

        # ---- downlink round trip
        rsp = lambda: [m for m in sub.msgs if m[1] == f"{ROOTT}/cmd/resp"]
        mosq.pub(f"{ROOTT}/cmd", mosq.signed(1, KEY, "GET motor.dry_delay"))
        ok = wait_for(lambda: len(rsp()) >= 1, 30)
        check("downlink: a signed command on ctx/<IMEI>/cmd is executed and the answer comes back on cmd/resp",
              ok and rsp()[0][4] == "ctr=1 OK: motor.dry_delay = 10", rsp()[0][4] if ok else "no answer")
        mosq.pub(f"{ROOTT}/cmd", mosq.signed(2, KEY, "SET motor.dry_delay 7"))
        wait_for(lambda: len(rsp()) >= 2, 30)
        mosq.pub(f"{ROOTT}/cmd", mosq.signed(3, KEY, "GET motor.dry_delay"))
        ok = wait_for(lambda: len(rsp()) >= 3, 30)
        check("a SET by MQTT changes the setting (the next GET shows it)", ok and rsp()[2][4] == "ctr=3 OK: motor.dry_delay = 7", [m[4] for m in rsp()])
        n = len(rsp())
        mosq.pub(f"{ROOTT}/cmd", mosq.signed(3, KEY, "GET motor.dry_delay"))                       # the same message again
        mosq.pub(f"{ROOTT}/cmd", mosq.signed(9, "wrong-key", "STOP"))                             # signed with another key
        sig = mosq.signed(10, KEY, "STOP")
        mosq.pub(f"{ROOTT}/cmd", sig.replace("STOP", "START"))                                    # command changed after signing
        mosq.pub(f"{ROOTT}/cmd", "10 deadbeef START")
        time.sleep(8)
        out = run(con, "mqtt")
        check("replay, wrong key, changed command, bad format: no answer, no action, all counted",
              len(rsp()) == n and "1 replay" in out and "1 bad signature" not in out and re.search(r"(\d+) bad signature", out) and int(re.search(r"(\d+) bad signature", out).group(1)) == 2
              and "1 bad format" in out, out.replace("\r\n", " | ")[-260:])
        mosq.pub(f"{ROOTT}/cmd", mosq.signed(11, KEY, "SET mqtt.host evil.example"))
        ok = wait_for(lambda: len(rsp()) >= n + 1, 30)
        out = run(con, "config get mqtt.host")
        check("broker settings cannot be changed by MQTT", ok and "not allowed" in rsp()[n][4] and "127.0.0.1" in out, rsp()[n][4] if ok else "no answer")
        out = run(con, "mqtt")
        mc = re.search(r"counter (\d+)", out)
        check("the command counter is stored (EEPROM) before the command runs", bool(mc) and int(mc.group(1)) == 11, mc.group(0) if mc else out)

        # ---- motor start by MQTT and the event on the events topic
        run(con, "config set motor.restart 0")
        run(con, "config set motor.flc 100")
        run(con, "config set motor.dry_delay 2")
        mosq.pub(f"{ROOTT}/cmd", mosq.signed(12, KEY, "START"))
        ok = wait_for(lambda: "state     RUNNING" in run(con, "motor"), 40)
        check("START by MQTT starts the motor", ok)
        ev = lambda: [json.loads(m[4]) for m in sub.msgs if m[1] == f"{ROOTT}/events"]
        check("the start is published on ctx/<IMEI>/events", wait_for(lambda: any(e["event"] == "start" for e in ev()), 30), str(ev()[:2]))
        for c in load_cmds(1):
            sim.monitor(c, 0.05)
        ok = wait_for(lambda: any(e["event"] == "trip" for e in ev()), 60)
        trips = [e for e in ev() if e["event"] == "trip"]
        check("a dry-run trip is published as an event with its cause", ok and trips[0]["cause"] == "dry run" and trips[0]["state"] in ("TRIPPED", "RUNNING"), str(trips[:1]))
        run(con, "motor reset")
        for c in load_cmds(8):
            sim.monitor(c, 0.05)

        # ---- the connection breaks without a DISCONNECT: the broker publishes the will, the firmware reconnects
        n_status = len([m for m in sub.msgs if m[1] == f"{ROOTT}/status"])
        emu.mqtt.drop()
        ok = wait_for(lambda: any(m[1] == f"{ROOTT}/status" and '"offline"' in m[4] for m in sub.msgs), 30)
        check("a broken connection makes the BROKER publish the will: retained {\"state\":\"offline\"}", ok)
        ok = wait_for(lambda: [m for m in sub.msgs if m[1] == f"{ROOTT}/status"][-1][4].find('"online"') >= 0 and len([m for m in sub.msgs if m[1] == f"{ROOTT}/status"]) >= n_status + 2, 90)
        out = run(con, "mqtt")
        check("the firmware reconnects by itself and publishes online again", ok and "state     connected" in out and re.search(r"(\d+) lost", out) and int(re.search(r"(\d+) lost", out).group(1)) >= 1,
              out.replace("\r\n", " | ")[:260])

        # ---- the broker is killed: telemetry waits in the queue, then arrives in order with its original time stamps
        before = len(tel())
        last_ts = json.loads(tel()[-1][4])["ts"]
        broker.kill()
        sub.stop()
        ok = wait_for(lambda: "state     connected" not in run(con, "mqtt"), 30)
        check("the broker goes away: the firmware notices (not connected)", ok)
        time.sleep(40)
        out = run(con, "mqtt")
        q = re.search(r"queue     (\d+) of", out)
        check("telemetry keeps being produced and waits in the queue (store-and-forward)", bool(q) and int(q.group(1)) >= 3, out.replace("\r\n", " | ")[:260])
        broker.start()
        sub2 = mosq.Sub(f"{ROOTT}/#")
        tel2 = lambda: [m for m in sub2.msgs if m[1] == f"{ROOTT}/telemetry"]
        ok = wait_for(lambda: len(tel2()) >= 4, 120)
        js2 = [json.loads(m[4]) for m in tel2()]
        secs2 = [ts_secs(x["ts"]) for x in js2]
        check("after the broker is back the queued telemetry arrives, oldest first, no gaps in the time stamps",
              ok and secs2 == sorted(secs2) and all(b - a == 10 for a, b in zip(secs2[:4], secs2[1:4])) and secs2[0] - ts_secs(last_ts) == 10, f"{secs2[:6]} after {last_ts}")
        wait_for(lambda: int((re.search(r"queue     (\d+) of", run(con, "mqtt")) or [0, 99])[1]) <= 1, 60)   # the backlog drains one message at a time
        out = run(con, "mqtt")
        q = re.search(r"queue     (\d+) of", out)
        check("the queue is empty again and the status went out first", bool(q) and int(q.group(1)) <= 1 and sub2.msgs and sub2.msgs[0][1] == f"{ROOTT}/status",
              (sub2.msgs[0][1] if sub2.msgs else "-") + " | " + (re.search(r"queue .*", out).group(0) if q else out))
        mm = re.search(r"(\d+) commands, (\d+) ok, (\d+) errors, (\d+) timeouts", run(con, "modem"))
        check("no AT timeouts during all of this", bool(mm) and mm.group(4) == "0", mm.group(0) if mm else "")
        sub2.stop()
    finally:
        bridge.stop()
        bridge.join(timeout=3)
        broker.kill()

passed = sum(1 for _, ok in results if ok)
print(f"\n{passed}/{len(results)} checks passed", flush=True)
transcript.write(f"\n{passed}/{len(results)} checks passed\n")
transcript.flush()
os._exit(0 if passed == len(results) else 1)
