#!/usr/bin/env python3
"""One-command demo of the whole gateway: `./demo.sh`."""
import atexit
import json
import math
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, HTTPServer, SimpleHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from sim import Sim  # noqa: E402
from ec200u_bridge import Bridge  # noqa: E402
from ec200u_emu import EC200U  # noqa: E402
from esp_bridge import EspBridge  # noqa: E402
import mosq  # noqa: E402
import ports  # noqa: E402

IMEI = "866000000000017"
KEY = "demo-key-0123456789"
PIN = "4821"
ADMIN = "+919800000001"
LORA = "sysbus.spi1.lora"
HTTP_PORT = 8080
V_CH, I_CH = (0, 1, 4), (5, 6, 7)    # ADC channels of the three phase voltages and currents
CT = "gpioPortB.contactors"
API = [None]                         # set to the command handler once the board is up (the panel posts to it)
PANEL_URL = f"http://127.0.0.1:{HTTP_PORT}/control.html"
FAULTS = {
    "normal": ((230, 230, 230), (10, 10, 10), False),
    "overvoltage": ((277, 277, 277), (10, 10, 10), False),            # 480 V line-to-line > 457 V for 2 s
    "undervoltage": ((190, 190, 190), (10, 10, 10), False),           # 329 V line-to-line < 353 V for 3 s
    "phaseloss": ((0, 240, 240), (10, 10, 10), False),                # L1 gone, 1 s
    "dryrun": ((230, 230, 230), (1, 1, 1), False),                    # below motor.dryrun (3 A) for motor.dry_delay
    "overload": ((230, 230, 230), (30, 30, 30), False),               # far above motor.flc: inverse-time trip
    "currentimbalance": ((230, 230, 230), (14, 10, 6), False),        # > 25 % for 5 s
    "welded": ((230, 230, 230), (10, 10, 10), True),                  # current flows after a stop: LOCKOUT
}
WS_PORT = 9001
HELP = """commands:
  status                  motor state, modem, MQTT, LoRa and BLE in one go
  motor start | stop | reset
  sms <text>              an SMS from the admin phone: the text after the PIN, e.g.  sms STATUS   or   sms SET motor.flc 120
  stranger <text>         an SMS from an unknown number (ignored, no reply)
  call                    the admin phones the board; then  keys 4821#  and  key 3  (IVRS), hangup
  keys <digits> | key <d> | hangup
  ble <text>              a phone writes "<PIN> <text>" to the BLE command characteristic; the answer is printed
  cmd <text>              a signed MQTT command, e.g.  cmd GET motor.flc
  lora off <n> | lora on <n> | lora send <n> <text>
  fault <name>            inject a supply/load fault: normal overvoltage undervoltage phaseloss dryrun
                          overload currentimbalance welded   (start the motor first; most trip while it runs)
  console <line>          any firmware console command
  help | quit"""

def selfcheck():
    """Opens the dashboard in headless Chromium against the running demo and checks that live data from the firmware is in the page"""
    got = {}

    class H(BaseHTTPRequestHandler):
        def do_POST(self):
            got["html"] = self.rfile.read(int(self.headers["Content-Length"])).decode()
            self.send_response(200)
            self.send_header("Access-Control-Allow-Origin", "*")
            self.end_headers()

        def do_OPTIONS(self):
            self.send_response(200)
            self.send_header("Access-Control-Allow-Origin", "*")
            self.send_header("Access-Control-Allow-Headers", "*")
            self.end_headers()

        def log_message(self, *a):
            pass

    srv = HTTPServer(("127.0.0.1", 0), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    prof = tempfile.mkdtemp(prefix="dashprof_")
    url = (f"http://127.0.0.1:{HTTP_PORT}/dashboard.html?auto=1&url=ws://127.0.0.1:{WS_PORT}&imei={IMEI}"
           f"&report=http://127.0.0.1:{srv.server_port}/&after=25000")
    chrome = subprocess.Popen(["chromium", "--headless=new", "--no-sandbox", "--disable-gpu", f"--user-data-dir={prof}/p", url],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    end = time.time() + 80
    while "html" not in got and time.time() < end:
        time.sleep(0.3)
    chrome.terminate()
    srv.shutdown()
    out = got.get("html", "")
    txt = lambda i: (re.search(rf'id="{i}"[^>]*>([^<]*)<', out) or [None, ""])[1]
    v1 = re.match(r"(\d+(?:\.\d+)?) V", txt("v1"))
    checks = [("the page connected to the broker", txt("conn") == "connected", txt("conn")),
              ("the device shows online (retained status from the firmware)", txt("devstate") == "online", txt("devstate")),
              ("live telemetry: motor state shown", txt("mstate") in ("IDLE", "RUNNING", "STARTING", "STOPPING", "TRIPPED", "LOCKOUT"), txt("mstate")),
              ("live telemetry: a line-to-line voltage of about 398 V", bool(v1) and 380 < float(v1.group(1)) < 420, txt("v1"))]
    for name, ok, detail in checks:
        print(("PASS  " if ok else "FAIL  ") + name + f"  ({detail})", flush=True)
    return all(ok for _, ok, _ in checks)

def main():
    os.makedirs(os.path.join(ROOT, "build/logs/demo"), exist_ok=True)
    if "--stop" in sys.argv:
        sys.exit(ports.stop())
    try:
        ports.require_free(ports.SIM_PORTS + ports.BROKER_PORTS + ports.WEB_PORTS)
    except RuntimeError as e:
        sys.exit(str(e).replace("python3 tests/ports.py --stop", "./demo.sh --stop"))
    d = tempfile.mkdtemp(prefix="demo_")
    conf = os.path.join(d, "m.conf")
    open(conf, "w").write(f"listener {mosq.PORT} 127.0.0.1\nallow_anonymous true\nlistener {WS_PORT} 127.0.0.1\nprotocol websockets\nallow_anonymous true\npersistence false\n")
    broker = subprocess.Popen(["mosquitto", "-c", conf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    atexit.register(broker.terminate)      # also after an error half-way through start-up
    time.sleep(1)
    if broker.poll() is not None:
        sys.exit("mosquitto did not start (is port 18830 or 9001 in use?)")

    class Q(SimpleHTTPRequestHandler):
        def __init__(self, *a, **k):
            super().__init__(*a, directory=os.path.join(ROOT, "tools"), **k)

        def do_POST(self):
            if self.path != "/api" or API[0] is None:
                self.send_response(404)
                self.end_headers()
                return
            line = json.loads(self.rfile.read(int(self.headers["Content-Length"]))).get("cmd", "")
            body = json.dumps({"out": API[0](line)}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *a):
            pass

    web = ThreadingHTTPServer(("127.0.0.1", HTTP_PORT), Q)
    threading.Thread(target=web.serve_forever, daemon=True).start()

    sub = mosq.Sub(f"ctx/{IMEI}/#")
    atexit.register(sub.stop)
    setup = ["include @renode/signals.resc", f"{LORA} NodesEnable true", f"{LORA} NodeSeed 7"] + \
            [f"{LORA} NodeSet {n} 1 20 20" for n in range(1, 21)]
    with Sim("renode/gateway.resc", os.path.join(ROOT, "build/logs/demo/renode.log"), before_start=setup) as sim:
        con = sim.uart(34567)
        con.strip_logs = True
        emu = EC200U()
        emu.iccid = "8991000000000000001F"
        modem = Bridge(emu, monitor=sim.monitor)
        modem.start()
        esp = EspBridge(monitor=sim.monitor)
        esp.start()
        con.expect(r"for commands", 30)
        time.sleep(4)

        def c(line, t=15):
            return con.cmd(line, timeout=t).strip()

        for k, v in (("mqtt.host", "127.0.0.1"), ("mqtt.port", str(mosq.PORT)), ("mqtt.key", KEY), ("mqtt.enable", "1"),
                     ("telemetry.period", "10"), ("sms.pin", PIN), ("admin1", ADMIN), ("ble.enable", "1"), ("ble.name", "Pump-GW"),
                     ("lora.poll", "20"), ("motor.restart", "10"),
                     ("motor.max_starts", "30")):    # every fault shown needs a start; the product default is 6 an hour
            c(f"config set {k} {v}")
        c("config save")
        c("rtc set 2026-12-06 10:00:00")
        seen = len(con.logs)
        con.send("reboot\r")
        print("configured; waiting for the modem to come online (about a minute) ...", flush=True)
        end = time.time() + 150
        online = False
        while not online and time.time() < end:
            con._pump()
            online = any("modem: online" in x for x in con.logs[seen:])
            time.sleep(0.5)
        if not online:
            print("WARNING: the modem did not come online within 150 s. SMS, calls and MQTT will not work.\n"
                  "         Quit, run ./demo.sh --stop, and start again. Last log lines:\n         " +
                  "\n         ".join(con.logs[-5:]), flush=True)
        c("rtc set 2026-12-06 10:00:00")
        print(f"""
Dashboard:   http://127.0.0.1:{HTTP_PORT}/dashboard.html?auto=1&url=ws://127.0.0.1:{WS_PORT}&imei={IMEI}
Watch MQTT:  mosquitto_sub -h 127.0.0.1 -p {mosq.PORT} -t 'ctx/#' -v
Control panel (GUI): {PANEL_URL}   (opens by itself; --no-browser to stop that)
Console:     python3 tools/console.py
Telemetry every 10 s (the product default is 5 minutes), LoRa nodes every 20 s, 20 % radio loss, BLE name Pump-GW.
Admin phone {ADMIN}, PIN {PIN}.
{HELP}
""", flush=True)
        if "--selfcheck" in sys.argv:
            ok = selfcheck()
            modem.stop()
            esp.stop()
            broker.terminate()
            web.shutdown()
            sys.exit(0 if ok else 1)
        ctr = [int(time.time())]       # the device accepts only a counter higher than the last one
        lock = threading.Lock()        # the prompt and the browser panel share one Renode monitor and one console

        def supply(vph):
            for p in range(3):
                if vph[p]:
                    sim.monitor(f"adc SetChannelSine {V_CH[p]} 1.65 {vph[p] / 300.0 * math.sqrt(2):.6f} 50 {-120 * p}", 0.05)
                else:
                    sim.monitor(f"adc SetChannelVoltage {V_CH[p]} 1.65", 0.05)

        def load(amps):
            for p in range(3):
                sim.monitor(f"adc SetChannelSine {I_CH[p]} 1.65 {amps[p] / 50.0 * math.sqrt(2):.6f} 50 {-120 * p - 30}", 0.05)

        def fault(name):
            """Fault injection on the simulated supply and load."""
            if name not in FAULTS:
                return "unknown fault; one of: " + ", ".join(FAULTS)
            v, i, welded = FAULTS[name]
            supply(v)
            load(i)
            sim.monitor(f"{CT} Welded {'true' if welded else 'false'}", 0.2)
            return f"injected: {name} (supply {v} V per phase, load {i} A)" + (", contactor welded" if welded else "")

        def handle(line):
            """One demo command -> its output text (used by the prompt and by the browser panel)."""
            w = line.split()
            if not w:
                return ""
            now = modem.now()
            if w[0] == "help":
                return HELP
            if w[0] == "status":
                return "\n".join(c(x) for x in ("motor", "modem", "mqtt", "lora", "esp"))
            if w[0] == "motor":
                return c("motor " + " ".join(w[1:]))
            if w[0] == "fault":
                return fault(w[1] if len(w) > 1 else "")
            if w[0] == "sms":
                n = len(emu.sent_sms)
                emu.inject_sms(ADMIN, f"{PIN} " + " ".join(w[1:]), now)
                t0 = time.time()
                while len(emu.sent_sms) == n and time.time() - t0 < 15:
                    time.sleep(0.2)
                return "reply: " + (emu.sent_sms[-1][2] if len(emu.sent_sms) > n else "(none)")
            if w[0] == "stranger":
                n = len(emu.sent_sms)
                emu.inject_sms("+14155550123", f"{PIN} " + " ".join(w[1:]), now)
                time.sleep(6)
                return "reply: " + (emu.sent_sms[-1][2] if len(emu.sent_sms) > n else "(none: ignored, as designed)")
            if w[0] == "call":
                return "ringing" if emu.voice.incoming(ADMIN, now) else "a call is already up"
            if w[0] in ("key", "keys") and len(w) > 1:
                for ch in w[1]:
                    emu.voice.dtmf(ch, modem.now())
                    time.sleep(0.4)
                time.sleep(3)
                return "\n".join("  said: " + text for t, text in emu.voice.spoken[-3:])
            if w[0] == "hangup":
                emu.voice.remote_hangup(now)
                return "hung up"
            if w[0] == "ble":
                if not esp.emu.advertising and esp.emu.conn is None:
                    return "the module is not advertising yet"
                if esp.emu.conn is None:
                    esp.connect_phone()
                    time.sleep(2)
                old = esp.phone_read()
                esp.phone_write(f"{PIN} " + " ".join(w[1:]))
                t0 = time.time()
                while esp.phone_read() == old and time.time() - t0 < 8:
                    time.sleep(0.2)
                return "answer: " + (esp.phone_read() or b"").decode(errors="replace")
            if w[0] == "cmd":
                ctr[0] += 1
                mosq.pub(f"ctx/{IMEI}/cmd", mosq.signed(ctr[0], KEY, " ".join(w[1:])))
                end = time.time() + 15
                while time.time() < end:
                    hit = [m for m in list(sub.msgs) if m[1].endswith("/cmd/resp") and f"ctr={ctr[0]}" in m[4]]
                    if hit:
                        return "answer: " + hit[-1][4]
                    time.sleep(0.3)
                return "(no answer within 15 s)"
            if w[0] == "lora" and len(w) > 2 and w[1] in ("off", "on"):
                n = int(w[2])
                sim.monitor(f"{LORA} NodeSet {n} {1 if w[1] == 'on' else 0} 20 20", 0.5)
                return f"node {n} {w[1]}"
            if w[0] == "lora" and len(w) > 1 and w[1] == "send":
                return c("lora " + " ".join(w[1:]))
            if w[0] == "console":
                return c(" ".join(w[1:]))
            return "? (help)"

        def api(line):
            with lock:
                try:
                    return handle(line)
                except Exception as e:
                    return f"error: {e}"

        API[0] = api
        if "--no-browser" not in sys.argv and (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")):
            subprocess.Popen(["xdg-open", PANEL_URL], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            while True:
                try:
                    line = input("demo> ").strip()
                except EOFError:
                    break
                if line in ("quit", "exit"):
                    break
                print(api(line))
        finally:
            modem.stop()
            esp.stop()
    broker.terminate()
    web.shutdown()

if __name__ == "__main__":
    main()
