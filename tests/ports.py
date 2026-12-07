#!/usr/bin/env python3
"""The TCP ports the simulation uses, and how to deal with processes left over on them."""
import os
import re
import signal
import socket
import subprocess
import sys
import time

SIM_PORTS = (12345, 34567, 34568, 34569, 34570)   # Renode monitor, console, RS-485, modem, ESP32
BROKER_PORTS = (18830, 9001)                      # mosquitto (TCP, WebSocket)
WEB_PORTS = (8080,)                               # the demo's web server
ALL_PORTS = SIM_PORTS + BROKER_PORTS + (18831,) + WEB_PORTS

def busy(port):
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)   # a closed connection in TIME_WAIT is not "busy"
    try:
        s.bind(("127.0.0.1", port))
        return False
    except OSError:
        return True
    finally:
        s.close()

def holders(ports):
    """{port: (pid or None, command line)} for every busy port."""
    taken = [p for p in ports if busy(p)]
    if not taken:
        return {}
    try:
        listing = subprocess.run(["ss", "-ltnpH"], capture_output=True, text=True, timeout=10).stdout
    except (OSError, subprocess.TimeoutExpired):
        listing = ""
    out = {}
    for port in taken:
        pid, cmd = None, "(unknown process)"
        for line in listing.splitlines():
            f = line.split()
            m = re.search(r"pid=(\d+)", line)
            if len(f) > 3 and f[3].rsplit(":", 1)[-1] == str(port) and m:
                pid = int(m.group(1))
                try:
                    with open(f"/proc/{pid}/cmdline", "rb") as fh:
                        cmd = fh.read().replace(b"\0", b" ").decode(errors="replace").strip()
                except OSError:
                    pass
        out[port] = (pid, cmd)
    return out

def require_free(ports, wait=5.0):
    """Raise with the culprit named if any of the ports stays busy (a process that is just exiting gets `wait` seconds)."""
    end = time.time() + wait
    while any(busy(p) for p in ports):
        if time.time() > end:
            lines = [f"  port {p}: pid {pid}  {cmd[:90]}" for p, (pid, cmd) in holders(ports).items()]
            raise RuntimeError("ports already in use, probably left over from an earlier run:\n" + "\n".join(lines) +
                               "\nStop them with:  python3 tests/ports.py --stop")
        time.sleep(0.2)

def ours(cmd):
    """True only for processes this project starts, so --stop never kills anything else."""
    return (("Renode" in cmd and "--port 12345" in cmd)
            or re.search(r"mosquitto -c \S*/(demo_|mosq_|dash)\S*", cmd) is not None
            or "tools/demo.py" in cmd)

def stop():
    found = {pid: cmd for pid, cmd in holders(ALL_PORTS).values() if pid}
    for pid, cmd in found.items():
        if ours(cmd):
            print(f"stopping pid {pid}: {cmd[:90]}")
            os.kill(pid, signal.SIGTERM)
        else:
            print(f"NOT stopping pid {pid} (not part of this project): {cmd[:90]}")
    end = time.time() + 8
    while time.time() < end and any(ours(c) for _, c in holders(ALL_PORTS).values()):
        time.sleep(0.2)
    for pid, cmd in holders(ALL_PORTS).values():
        if pid and ours(cmd):
            os.kill(pid, signal.SIGKILL)
    time.sleep(0.5)
    left = holders(ALL_PORTS)
    print("all ports free" if not left else f"still busy: {sorted(left)}")
    return 0 if not left else 1

if __name__ == "__main__":
    if "--stop" in sys.argv:
        sys.exit(stop())
    h = holders(ALL_PORTS)
    for p, (pid, cmd) in h.items():
        print(f"port {p}: pid {pid}  {cmd[:120]}")
    print("all ports free" if not h else "")
