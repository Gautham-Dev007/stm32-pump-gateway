#!/usr/bin/env python3
import json
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "../../tools"))
import math  # noqa: E402
from sim import ROOT, Sim  # noqa: E402
from ec200u_bridge import Bridge  # noqa: E402
from ec200u_emu import EC200U  # noqa: E402
import mosq  # noqa: E402

LOGDIR = os.path.join(ROOT, "build/logs/simprofile")
os.makedirs(LOGDIR, exist_ok=True)
transcript = open(os.path.join(LOGDIR, "simprofile.log"), "w")
results = []
IMEI = "866000000000017"
ROOTT = f"ctx/{IMEI}"
KEY = "test-key-0123456789"
ADMIN, PIN = "+919800000001", "4821"
NORMAL_ICCID, IOT_ICCID = "8991000000000000001F", "8999990000000000001F"
V_CH, I_CH = (0, 1, 4), (5, 6, 7)
PERIOD = 10          # s, shortened for the test
NAT = 50             # s: IoT keep-alive must come out at 40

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

def mqtt_bytes(topic, payload):
    """Size of a QoS 1 PUBLISH on the wire (MQTT 3.1.1 fixed header + topic + packet id + payload) plus its 4-byte PUBACK."""
    rem = 2 + len(topic.encode()) + 2 + len(payload.encode())
    return 1 + (1 if rem < 128 else 2 if rem < 16384 else 3) + rem + 4

def scenario(name, iccid, imsi, iot, broker):
    emu = EC200U()
    emu.iccid, emu.imsi = iccid, imsi
    sub = mosq.Sub(f"{ROOTT}/#")
    out = {}
    with Sim("renode/gateway.resc", os.path.join(LOGDIR, f"renode_{name}.log"), before_start=supply_cmds() + load_cmds(8) + ["gpioPortB.contactors Enabled true"]) as sim:
        con = sim.uart(34567)
        con.strip_logs = True
        bridge = Bridge(emu, monitor=sim.monitor)
        bridge.start()
        try:
            wait_log(con, r"modem: online: ", 0, 150)
            tag = f"[{name}] "
            for k, v in (("admin1", ADMIN), ("sms.pin", PIN), ("sim.iot_match", "899999"), ("sim.nat", str(NAT)), ("mqtt.host", "127.0.0.1"), ("mqtt.port", str(mosq.PORT)),
                         ("mqtt.key", KEY), ("telemetry.period", str(PERIOD)), ("mqtt.keepalive", "120"), ("sim.whitelist", "broker.example.org"), ("mqtt.enable", "1")):
                run(con, f"config set {k} {v}")
            run(con, "config save")
            s = len(con.logs)
            log_from = len(emu.log)      # AT traffic of the first boot (defaults, normal profile) does not count
            con.send("reboot\r")
            time.sleep(1)
            wait_log(con, r"modem: online: ", s, 150)
            time.sleep(4)
            info = run(con, "sim")
            check(tag + "'sim' shows the profile chosen from the ICCID", f"profile   {'IoT' if iot else 'normal'} (" in info and iccid in info, info.replace("\r\n", " | ")[:200])
            if iot:
                check(tag + "IoT profile: SMS and voice off, telemetry compact, keep-alive shortened to 80 % of the NAT timeout",
                      "SMS       off" in info and "voice     off" in info and "telemetry compact" in info and f"keep-alive {NAT * 8 // 10} s" in info, info.replace("\r\n", " | ")[-260:])
                st = run(con, "mqtt")
                check(tag + "the broker is not in sim.whitelist: no connection, and the console says why",
                      "blocked   broker 127.0.0.1" in st and "state     idle" in st and not [m for m in sub.msgs if m[1].endswith("/telemetry")], st.replace("\r\n", " | ")[:200])
                time.sleep(12)
                live = [m for m in sub.msgs if not m[2]]      # a retained message left on the broker by the first scenario is not from this device now
                check(tag + "nothing was published while blocked", not live, str(len(live)))
                run(con, "config set sim.whitelist broker.example.org,127.0.0.1")
            else:
                check(tag + "normal profile: SMS and voice on, telemetry verbose, keep-alive as set",
                      "SMS       on" in info and "voice     on" in info and "telemetry verbose" in info and "keep-alive 120 s" in info, info.replace("\r\n", " | ")[-260:])
            ok = wait_for(lambda: len([m for m in sub.msgs if m[1] == f"{ROOTT}/telemetry"]) >= 6, 120)
            check(tag + "telemetry arrives at the independent subscriber", ok)
            tel = [m for m in sub.msgs if m[1] == f"{ROOTT}/telemetry"]
            j = json.loads(tel[0][4]) if tel else {}
            if iot:
                check(tag + "compact telemetry: short keys, whole volts, one decimal of amps, numeric state",
                      set(j) == {"t", "s", "h", "v", "i", "f", "r"} and j["s"] == 0 and all(abs(x - 415.7) < 4 for x in j["v"]) and all(x < 1 for x in j["i"]) and abs(j["f"] - 50) < 0.3, tel[0][4] if tel else "-")
            else:
                check(tag + "verbose telemetry: full key names", {"ts", "up", "st", "th", "v", "i", "f", "rly", "csq", "qd"} <= set(j), tel[0][4] if tel else "-")
            ka = emu.mqtt.cfg.get("keepalive")
            check(tag + f"the module was configured with keep-alive {NAT * 8 // 10 if iot else 120} s (AT+QMTCFG)", ka == (NAT * 8 // 10 if iot else 120), str(ka))
            # SMS: the module sees SMS commands only on the normal profile
            sms_cmds = [t for (_, d, t) in emu.log[log_from:] if d == "rx" and re.match(r"AT\+(CMGF|CNMI|CMGS|CMGR|CMGL|CPMS)", t.upper())]
            emu.inject_sms(ADMIN, f"{PIN} STATUS", bridge.now())
            if iot:
                time.sleep(15)
                sent = list(emu.sent_sms)
                sms_cmds = [t for (_, d, t) in emu.log[log_from:] if d == "rx" and re.match(r"AT\+(CMGF|CNMI|CMGS|CMGR|CMGL|CPMS|CMGD)", t.upper())]
                check(tag + "no SMS command ever reached the module, an SMS from an admin is ignored (it stays in the SIM)", not sms_cmds and not sent and len(emu.sms) == 1, f"{len(sms_cmds)} cmds {sms_cmds[:3]}, {len(sent)} sent")
            else:
                ok = wait_for(lambda: len(emu.sent_sms) >= 1, 40)
                check(tag + "SMS works: setup commands sent and an admin STATUS is answered", ok and any(t.upper().startswith("AT+CMGF=1") for t in sms_cmds), f"{len(sms_cmds)} cmds, {len(emu.sent_sms)} sent")
            # a signed command over MQTT works on both profiles (the fallback for data-only SIMs)
            n = len([m for m in sub.msgs if m[1] == f"{ROOTT}/cmd/resp"])
            mosq.pub(f"{ROOTT}/cmd", mosq.signed(1, KEY, "GET motor.flc"))
            check(tag + "a signed command by MQTT is answered", wait_for(lambda: len([m for m in sub.msgs if m[1] == f"{ROOTT}/cmd/resp"]) > n, 30))
            # bytes per day from what the subscriber saw
            time.sleep(PERIOD * 3)
            tel = [m for m in sub.msgs if m[1] == f"{ROOTT}/telemetry"]
            per = [mqtt_bytes(m[1], m[4]) for m in tel]
            avg = sum(per) / len(per)
            ka = emu.mqtt.cfg["keepalive"]
            day_tel = avg * 86400 / 300                 # telemetry every 5 minutes: 288 per day
            day_ping = 86400 / ka * 4                   # PINGREQ + PINGRESP, an upper bound (a publish also resets the timer)
            out.update(avg=avg, day=day_tel + day_ping, tel=day_tel, ping=day_ping, ka=ka, n=len(tel))
            m = re.search(r"data\s+(\d+) bytes published, (\d+) messages", run(con, "sim"))
            check(tag + "the firmware's own byte counter matches the payload bytes the broker delivered (published messages)",
                  bool(m) and abs(int(m.group(1)) - sum(len(x[4].encode()) for x in sub.msgs if not x[1].endswith("/status") or True)) <= 400, m.group(0) if m else "")
        finally:
            sub.stop()
            bridge.stop()
            bridge.join(timeout=3)
    return out

broker = mosq.Broker(logdir=LOGDIR).start()
try:
    nor = scenario("normal", NORMAL_ICCID, "404450123456789", False, broker)
    iot = scenario("iot", IOT_ICCID, "404450123456789", True, broker)
finally:
    broker.kill()
report = [
    "Bytes per day on the MQTT connection (QoS 1 PUBLISH + PUBACK, MQTT 3.1.1 framing; TCP/IP, TLS and the radio are NOT included),",
    "telemetry every 300 s (the product default), measured from the packets an independent mosquitto_sub received:",
    f"  normal SIM : {nor['avg']:.0f} B per packet x 288 = {nor['tel']:.0f} B + keep-alive {nor['ka']} s ({nor['ping']:.0f} B upper bound) = {nor['day']:.0f} B/day  ({nor['day'] * 30 / 1e6:.2f} MB/month)",
    f"  IoT SIM    : {iot['avg']:.0f} B per packet x 288 = {iot['tel']:.0f} B + keep-alive {iot['ka']} s ({iot['ping']:.0f} B upper bound) = {iot['day']:.0f} B/day  ({iot['day'] * 30 / 1e6:.2f} MB/month)",
    f"  IoT / normal = {iot['day'] / nor['day'] * 100:.0f} %",
]
open(os.path.join(LOGDIR, "bytes_per_day.txt"), "w").write("\n".join(report) + "\n")
print("\n".join(report))
check("the compact payload is smaller: bytes per telemetry packet IoT < 80 % of normal", iot["avg"] < 0.8 * nor["avg"], f"{iot['avg']:.0f} vs {nor['avg']:.0f}")
passed = sum(results)
print(f"\n{passed}/{len(results)} checks passed", flush=True)
transcript.write(f"\n{passed}/{len(results)} checks passed\n")
transcript.flush()
os._exit(0 if passed == len(results) else 1)
