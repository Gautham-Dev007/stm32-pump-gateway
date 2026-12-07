"""Helpers for tests that need a real MQTT broker: a local mosquitto, an independent subscriber (mosquitto_sub) and"""
import hashlib
import hmac
import os
import re
import signal
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ports  # noqa: E402

PORT = 18830

class Broker:
    """A mosquitto process on 127.0.0.1:PORT. kill() stops it like a power cut of the broker; start() brings it back."""

    def __init__(self, port=PORT, logdir=None):
        self.port = port
        self.proc = None
        self.dir = tempfile.mkdtemp(prefix="mosq_")
        self.conf = os.path.join(self.dir, "mosquitto.conf")
        with open(self.conf, "w") as f:
            f.write(f"listener {port} 127.0.0.1\nallow_anonymous true\npersistence false\nlog_dest file {os.path.join(logdir or self.dir, 'mosquitto.log')}\nlog_type all\n")

    def start(self):
        ports.require_free((self.port,))     # otherwise the connect below could reach an old broker and look fine
        self.proc = subprocess.Popen(["mosquitto", "-c", self.conf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        end = time.time() + 10
        while time.time() < end:
            try:
                import socket
                socket.create_connection(("127.0.0.1", self.port), timeout=0.5).close()
                if self.proc.poll() is not None:
                    break
                return self
            except OSError:
                time.sleep(0.1)
        self.kill()
        raise RuntimeError("mosquitto did not start")

    def kill(self):
        if self.proc:
            self.proc.send_signal(signal.SIGKILL)
            self.proc.wait()
            self.proc = None

    stop = kill

class Sub(threading.Thread):
    """mosquitto_sub as an independent receiver: every message with the time it arrived."""

    def __init__(self, topic, port=PORT, qos=1, host="127.0.0.1"):
        super().__init__(daemon=True)
        self.msgs = []     # (wall time, topic, retained, qos, payload)
        self.proc = subprocess.Popen(["mosquitto_sub", "-h", host, "-p", str(port), "-t", topic, "-q", str(qos), "-F", "%r|%q|%t|%p", "--retained-only" if False else "-v"][:-1] + ["-F", "%r|%q|%t|%p"],
                                     stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        self.start()

    def run(self):
        for line in self.proc.stdout:
            m = re.match(r"(\d)\|(\d)\|([^|]*)\|(.*)", line.rstrip("\n"))
            if m:
                self.msgs.append((time.time(), m.group(3), m.group(1) == "1", int(m.group(2)), m.group(4)))

    def stop(self):
        self.proc.terminate()

    def wait_for(self, pred, timeout=30):
        end = time.time() + timeout
        while time.time() < end:
            hit = [m for m in list(self.msgs) if pred(m)]
            if hit:
                return hit
            time.sleep(0.1)
        return []

def pub(topic, payload, port=PORT, qos=1, retain=False, host="127.0.0.1"):
    cmd = ["mosquitto_pub", "-h", host, "-p", str(port), "-t", topic, "-m", payload, "-q", str(qos)]
    if retain:
        cmd.append("-r")
    subprocess.run(cmd, check=True, timeout=20)

def signed(ctr, key, command):
    """The payload of a downlink command: '<counter> <hmac-sha256 hex of "<counter> <command>"> <command>'."""
    mac = hmac.new(key.encode(), f"{ctr} {command}".encode(), hashlib.sha256).hexdigest()
    return f"{ctr} {mac} {command}"
