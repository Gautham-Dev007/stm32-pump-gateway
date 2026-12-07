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
from esp_bridge import EspBridge  # noqa: E402
import mosq  # noqa: E402

LOGDIR = os.path.join(ROOT, "build/logs/integration")
os.makedirs(LOGDIR, exist_ok=True)
transcript = open(os.path.join(LOGDIR, "integration.log"), "w")
results = []
IMEI = "866000000000017"
R = f"ctx/{IMEI}"
KEY = "test-key-0123456789"
PIN = "4821"
ADMIN = "+919800000001"
LORA = "sysbus.spi1.lora"
STRANGER = "+14155550123"

def check(name, ok, detail=""):
    results.append(ok)
    line = f"{'PASS' if ok else 'FAIL'}  {name}" + (f"  ({detail})" if detail else "")
    print(line, flush=True)
    transcript.write(line + "\n")
    transcript.flush()

def run(con, line, timeout=15):
    out = con.cmd(line, timeout=timeout)
    transcript.write(f"> {line}\n{out}\n")
    return out

def wait_for(cond, timeout=40):
    end = time.time() + timeout
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.3)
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

def topic_msgs(sub, suffix):
    out = []
    for m in list(sub.msgs):
        if m[1] == f"{R}/{suffix}":
            try:
                out.append((m[0], json.loads(m[4])))
            except ValueError:
                out.append((m[0], m[4]))
    return out

def lora_samples(sub):
    res = {}
    for m in list(sub.msgs):
        mm = re.fullmatch(re.escape(R) + r"/lora/(\d+)", m[1])
        if mm:
            res.setdefault(int(mm.group(1)), []).append(json.loads(m[4])["seq"])
    return res

broker = mosq.Broker(logdir=LOGDIR).start()
sub = mosq.Sub(f"{R}/#")
emu = EC200U()
signals = ["include @renode/signals.resc", "gpioPortB.contactors Enabled true", f"{LORA} NodesEnable true", f"{LORA} NodeSeed 99"] + \
          [f"{LORA} NodeSet {n} 1 20 20" for n in range(1, 21)]
try:
    with Sim("renode/gateway.resc", os.path.join(LOGDIR, "renode.log"), before_start=signals) as sim:
        con = sim.uart(34567)
        con.strip_logs = True
        modem = Bridge(emu, monitor=sim.monitor)
        modem.start()
        esp = EspBridge(monitor=sim.monitor)
        esp.start()
        try:
            con.expect(r"for commands", 30)
            time.sleep(4)
            for k, v in (("mqtt.host", "127.0.0.1"), ("mqtt.port", str(mosq.PORT)), ("mqtt.key", KEY), ("mqtt.keepalive", "120"),
                         ("mqtt.enable", "1"), ("telemetry.period", "10"), ("sms.pin", PIN), ("admin1", ADMIN), ("ble.enable", "1"),
                         ("ble.name", "Pump-GW"), ("lora.poll", "20"), ("motor.restart", "0"), ("motor.dry_delay", "2"),
                         ("motor.flc", "100"), ("motor.dryrun", "30")):
                run(con, f"config set {k} {v}")
            run(con, "config save")
            run(con, "rtc set 2026-12-06 10:00:00")
            s = len(con.logs)
            con.send("reboot\r")
            time.sleep(1)
            t0 = time.time()
            ok_modem = wait_log(con, r"modem: online: ", s, 150) is not None
            run(con, "rtc set 2026-12-06 10:00:00")
            ok_ble = wait_for(lambda: esp.emu.advertising, 60)
            ok_mqtt = wait_for(lambda: any(isinstance(j, dict) and j.get("state") == "online" for _, j in topic_msgs(sub, "status")), 90)
            check("everything starts together: modem online, MQTT connected (status online), BLE advertising", ok_modem and ok_mqtt and ok_ble,
                  f"modem {ok_modem} mqtt {ok_mqtt} ble {ok_ble}, {time.time() - t0:.0f} s")

            # --- up: telemetry on the clock, LoRa samples from 20 nodes ---
            ok = wait_for(lambda: len(topic_msgs(sub, "telemetry")) >= 4, 90)
            tel = topic_msgs(sub, "telemetry")
            ts = [j["ts"] for _, j in tel if isinstance(j, dict) and "ts" in j]
            secs = [int(t[-2:]) for t in ts]
            check("telemetry arrives every 10 s on the clock (time stamps on a 10 s grid, 10 s apart)", ok and len(ts) >= 4 and all(x % 10 == 0 for x in secs) and
                  all(int(re.sub(r"\D", "", b[-8:])) != int(re.sub(r"\D", "", a[-8:])) for a, b in zip(ts, ts[1:])), str(ts[:5]))
            ok = wait_for(lambda: len(lora_samples(sub)) == 20, 200)
            check("all 20 LoRa nodes reach the broker through the same run (20 % loss each way)", ok, f"{len(lora_samples(sub))} nodes")

            # --- SMS in and out ---
            n = len(emu.sent_sms)
            emu.inject_sms(STRANGER, f"{PIN} STATUS", modem.now())
            time.sleep(6)
            check("an SMS from a stranger is ignored: no reply", len(emu.sent_sms) == n)
            emu.inject_sms(ADMIN, f"{PIN} STATUS", modem.now())
            ok = wait_for(lambda: len(emu.sent_sms) > n, 40)
            check("an admin SMS STATUS is answered", ok and emu.sent_sms[-1][1] == ADMIN and "IDLE" in emu.sent_sms[-1][2], str(emu.sent_sms[-1:] if ok else ""))

            # --- start the motor by SMS; running data goes up ---
            n = len(emu.sent_sms)
            emu.inject_sms(ADMIN, f"{PIN} START", modem.now())
            ok = wait_for(lambda: "state     RUNNING" in run(con, "motor"), 60)
            check("SMS START: the motor runs (relays, contactors, current in the ADC)", ok)
            ok = wait_for(lambda: any(isinstance(j, dict) and j.get("st") == "RUNNING" and j.get("i", [0])[0] > 5 for _, j in topic_msgs(sub, "telemetry")), 60)
            tel = [j for _, j in topic_msgs(sub, "telemetry") if isinstance(j, dict) and j.get("st") == "RUNNING"]
            check("telemetry shows RUNNING with the measured current (about 10 A) and voltage (about 400 V)",
                  ok and 8 < tel[-1]["i"][0] < 12 and 380 < tel[-1]["v"][0] < 420, str(tel[-1:] ))
            ev = [j.get("event") for _, j in topic_msgs(sub, "events") if isinstance(j, dict)]
            check("the motor events (start, running) are published on the events topic", "start" in ev and "running" in ev, str(ev))

            # --- down: signed MQTT command, BLE write, LoRa downlink, voice ---
            ctr = int(time.time())
            mosq.pub(f"{R}/cmd", mosq.signed(ctr, KEY, "GET motor.flc"))
            ok = wait_for(lambda: any(isinstance(m, str) and m.startswith(f"ctr={ctr} OK") for _, m in topic_msgs(sub, "cmd/resp")), 30)
            check("a signed MQTT command is answered while everything else runs", ok)
            esp.connect_phone()
            wait_for(lambda: esp.emu.conn == 0, 15)
            old = esp.phone_read()
            esp.phone_write(f"{PIN} SET apn ble.example.net")
            wait_for(lambda: esp.phone_read() != old, 15)
            a = (esp.phone_read() or b"").decode()
            check("a BLE write changes a setting while the motor runs", a.startswith("OK") and "ble.example.net" in run(con, "config get apn"), a)
            ctr += 1
            mosq.pub(f"{R}/cmd", mosq.signed(ctr, KEY, "LORA 7 PUMP OFF"))
            ok = wait_for(lambda: "PUMP OFF" in sim.monitor(f"{LORA} NodeCmds 7", 0.8), 90)
            check("a LoRa downlink (signed MQTT 'LORA 7 PUMP OFF') reaches node 7", ok)
            emu.voice.incoming(ADMIN, modem.now())
            time.sleep(4)
            for ch in PIN + "#":
                emu.voice.dtmf(ch, modem.now())
                time.sleep(0.4)
            time.sleep(3)
            emu.voice.dtmf("3", modem.now())
            ok = wait_for(lambda: any("RUNNING" in t for _, t in emu.voice.spoken), 30)
            check("a voice call: PIN by DTMF, key 3 speaks the status (RUNNING)", ok, str([t for _, t in emu.voice.spoken][-1:]))
            emu.voice.remote_hangup(modem.now())

            # --- a trip: the alarm goes out on every channel ---
            n = len(emu.sent_sms)
            for ch in (5, 6, 7):
                sim.monitor(f"sysbus.adc SetChannelSine {ch} 1.65 0.0283 50 {-30 - 120 * (ch - 5)}", 0.1)     # about 1 A: dry run
            ok = wait_for(lambda: any("ALARM" in m[2] for m in emu.sent_sms[n:]), 90)
            check("a dry-run trip sends an alarm SMS to the admin", ok, str([m[2] for m in emu.sent_sms[n:]][:1]))
            ok = wait_for(lambda: any(isinstance(j, dict) and j.get("event") == "trip" for _, j in topic_msgs(sub, "events")), 30)
            check("and a trip event on MQTT", ok)
            run(con, "motor reset")
            for ch in (5, 6, 7):
                sim.monitor(f"sysbus.adc SetChannelSine {ch} 1.65 0.28284 50 {-30 - 120 * (ch - 5)}", 0.1)

            # --- LoRa health over the whole run ---
            time.sleep(30)
            samples = lora_samples(sub)
            gaps = {}
            for n_, seqs in samples.items():
                after = seqs[seqs.index(min(seqs)):]
                if any(b - a_ != 1 for a_, b in zip(after, after[1:])):
                    gaps[n_] = after
            dup = {n_: s_ for n_, s_ in samples.items() if len(s_) != len(set(s_))}
            check("no LoRa sample lost after the first received and none published twice", not gaps and not dup, f"gaps {gaps} dups {dup}")

            # --- faults over the whole run ---
            out = run(con, "lora")
            m = re.search(r"(\d+) BUSY time-outs", out)
            info = sim.monitor(f"{LORA} Info", 0.8)
            bad = {k: v for k, v in re.findall(r"(busyViolations|unknownOpcodes|paramErrors|modeViolations|missed|late)=(\d+)", info) if v != "0"}
            check("the radio model saw no protocol violation and nothing was missed", not bad and m and m.group(1) == "0", f"{bad} {info.strip()[:100]}")
            modem_out, sms_out, mqtt_out, esp_out = run(con, "modem"), run(con, "sms"), run(con, "mqtt"), run(con, "esp")
            ats = re.findall(r"(\d+) time-?outs?", modem_out + mqtt_out)
            check("no AT command timed out (modem, SMS, MQTT, ESP32)", not re.search(r"[1-9]\d* AT time-outs", esp_out) and all(a == "0" for a in ats), f"{ats}")
            status = run(con, "status")
            drops = re.findall(r"uart (\w+)\s+rx (\d+) tx (\d+) drop (\d+)/(\d+) err (\d+)", status)
            bad_uart = [d for d in drops if d[3] != "0" or d[4] != "0"]
            check("no UART lost a byte in either direction (ring overflow) during the whole run", len(drops) == 4 and not bad_uart, str(drops))
            check("the log did not drop lines", re.search(r"log drop  0 lines", status) is not None)

            # --- the timing budget ---
            tasks = run(con, "tasks")
            loop = re.search(r"loop max\s+(\d+) us", status)
            rows = {r[0]: int(r[3]) for r in re.findall(r"^(\w+)\s+(\d+|0)ms\s+(\d+)\s+(\d+)", tasks.replace("\r", ""), re.M)} if False else {}
            for line in tasks.replace("\r", "").splitlines():
                mm = re.match(r"(\w+)\s+(\d+)ms\s+(\d+)\s+(\d+)", line)
                if mm:
                    rows[mm.group(1)] = int(mm.group(4))
            with open(os.path.join(LOGDIR, "timing.txt"), "w") as f:
                f.write("Scheduler worst-case execution time per task, in microseconds, in this run (Renode, virtual time at 64 MHz):\n")
                for k, v in sorted(rows.items(), key=lambda x: -x[1]):
                    f.write(f"  {k:10s} {v:8d} us\n")
                f.write(f"  whole loop pass {loop.group(1) if loop else '?'} us\n")
            budget_task = 5000      # us: a task that runs every 10 ms must leave room; no single task above 5 ms
            budget_loop = 20000     # us: a UART ring (512 B at 115200 baud) fills in 44 ms; half of it is the limit for one pass
            worst_task = max(rows.values()) if rows else 0
            check(f"timing budget: no task above {budget_task} us and no loop pass above {budget_loop} us", rows and loop and worst_task <= budget_task and int(loop.group(1)) <= budget_loop,
                  f"worst task {worst_task} us, loop {loop.group(1) if loop else '?'} us; see build/logs/integration/timing.txt")
            run(con, "motor stop")
        finally:
            modem.stop()
            esp.stop()
finally:
    sub.stop()
    broker.kill()

failed = results.count(False)
summary = f"\n{len(results) - failed}/{len(results)} checks passed"
print(summary)
transcript.write(summary + "\n")
sys.exit(1 if failed else 0)
