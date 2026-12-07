#!/usr/bin/env python3
"""The dashboard page (tools/dashboard.html) in a real browser (headless Chromium) against a real mosquitto with a WebSocket"""
import atexit
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, HTTPServer

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import mosq  # noqa: E402
import ports  # noqa: E402
from sim import ROOT  # noqa: E402

results = []

def check(name, ok, detail=""):
    results.append(ok)
    print(("PASS  " if ok else "FAIL  ") + name + (f"  ({detail})" if detail else ""), flush=True)

WS = 18831
d = tempfile.mkdtemp(prefix="dash_")
conf = os.path.join(d, "m.conf")
open(conf, "w").write(f"listener {mosq.PORT} 127.0.0.1\nallow_anonymous true\nlistener {WS} 127.0.0.1\nprotocol websockets\nallow_anonymous true\npersistence false\n")
ports.require_free((mosq.PORT, WS))
broker = subprocess.Popen(["mosquitto", "-c", conf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
atexit.register(broker.terminate)
time.sleep(1)
IMEI = "866000000000017"
R = f"ctx/{IMEI}"
# retained status, then (after the page connects) live telemetry, an event and an answer
mosq.pub(f"{R}/status", json.dumps({"state": "online", "ts": "2026-12-06 10:00:00", "fw": "0.9.0", "oper": "TEST OPERATOR", "csq": 23, "ip": "10.64.12.34"}), retain=True)

def later():
    time.sleep(3)
    mosq.pub(f"{R}/telemetry", json.dumps({"ts": "2026-12-06 10:00:10", "up": 77, "st": "RUNNING", "th": 41, "v": [415.3, 415.9, 414.8], "i": [10.12, 9.98, 10.05], "f": 50.01, "rly": 5, "csq": 23, "qd": 0}))
    time.sleep(1)
    mosq.pub(f"{R}/telemetry", json.dumps({"t": "2026-12-06 10:00:20", "s": 4, "h": 55, "v": [410, 411, 412], "i": [1.5, 2.5, 3.5], "f": 49.9, "r": 0}))
    mosq.pub(f"{R}/events", json.dumps({"ts": "2026-12-06 10:00:12", "event": "trip", "cause": "dry run", "state": "TRIPPED", "th": 12, "v": 415.0, "i": 1.0}))
    mosq.pub(f"{R}/cmd/resp", "ctr=5 OK: motor.flc = 100")

threading.Thread(target=later, daemon=True).start()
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
url = f"file://{ROOT}/tools/dashboard.html?auto=1&url=ws://127.0.0.1:{WS}&imei={IMEI}&report=http://127.0.0.1:{srv.server_port}/&after=8000"
chrome = subprocess.Popen(["chromium", "--headless=new", "--no-sandbox", "--disable-gpu", f"--user-data-dir={d}/profile", "--allow-file-access-from-files", url],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
end = time.time() + 40
while "html" not in got and time.time() < end:
    time.sleep(0.3)
chrome.terminate()
broker.terminate()
out = got.get("html", "")
txt = lambda i: (re.search(rf'id="{i}"[^>]*>([^<]*)<', out) or [None, ""])[1]
check("the page connected to the broker over a WebSocket", txt("conn") == "connected", txt("conn"))
check("retained status: device online, firmware, operator and signal, address", txt("devstate") == "online" and txt("fw") == "0.9.0" and "TEST OPERATOR / CSQ 23" in txt("oper") and txt("ip") == "10.64.12.34",
      f"{txt('devstate')} {txt('fw')} {txt('oper')}")
check("the compact telemetry of the IoT profile is shown too (the last packet): state, thermal, volts, amps", txt("mstate") == "TRIPPED" and txt("th") == "55 %" and txt("v1") == "411.0 V" and txt("i2") == "3.50 A" and txt("f") == "49.90 Hz" and txt("rly") == "off / off / off", f"{txt('mstate')} {txt('th')} {txt('v1')} {txt('i2')}")
check("the trip event is listed", "trip (dry run)" in out and "TRIPPED" in out)
check("the command answer is listed", "ctr=5 OK: motor.flc = 100" in out)
print(f"\n{sum(results)}/{len(results)} checks passed", flush=True)
sys.exit(0 if all(results) else 1)
