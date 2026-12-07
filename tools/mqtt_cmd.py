#!/usr/bin/env python3
"""Sends one signed command to a gateway over MQTT.

  python3 tools/mqtt_cmd.py --imei 866000000000017 --key SECRET --ctr 5 START
"""
import argparse
import hashlib
import hmac
import subprocess
import sys
import time

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=1883)
    ap.add_argument("--imei", required=True)
    ap.add_argument("--key", required=True)
    ap.add_argument("--ctr", type=int, required=True)
    ap.add_argument("--wait", type=float, default=15, help="seconds to wait for the answer")
    ap.add_argument("command", nargs="+")
    a = ap.parse_args()
    cmd = " ".join(a.command)
    mac = hmac.new(a.key.encode(), f"{a.ctr} {cmd}".encode(), hashlib.sha256).hexdigest()
    root = f"ctx/{a.imei}"
    sub = subprocess.Popen(["mosquitto_sub", "-h", a.host, "-p", str(a.port), "-t", f"{root}/cmd/resp", "-q", "1", "-C", "1", "-W", str(int(a.wait))],
                           stdout=subprocess.PIPE, text=True)
    time.sleep(0.5)
    subprocess.run(["mosquitto_pub", "-h", a.host, "-p", str(a.port), "-t", f"{root}/cmd", "-q", "1", "-m", f"{a.ctr} {mac} {cmd}"], check=True)
    out, _ = sub.communicate()
    print(out.strip() or "no answer (counter too low, wrong key, device offline, or commands disabled)")
    return 0 if out.strip() else 1

if __name__ == "__main__":
    sys.exit(main())
