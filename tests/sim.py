"""Helpers for tests that run the firmware in Renode."""
import os
import re
import signal
import socket
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ports  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
for d in "console config adc motor modbus modem sms mqtt simprofile ivrs lora ble integration demo".split():
    os.makedirs(os.path.join(ROOT, "build/logs", d), exist_ok=True)
MONITOR_PORT = 12345

def _exit_on_signal(signum, _frame):
    sys.exit(128 + signum)      # unwinds the "with" blocks, so Renode and the broker are stopped

if threading.current_thread() is threading.main_thread():
    for _sig in (signal.SIGTERM, signal.SIGHUP):     # `timeout`, a closed terminal
        signal.signal(_sig, _exit_on_signal)

LOG_LINE = re.compile(r"\[\s*\d+\.\d{3}\] [EWID] [\w-]+: [^\r\n]*\r\n")

class Uart:
    def __init__(self, port, timeout=20):
        end = time.time() + timeout
        while True:
            try:
                self.s = socket.create_connection(("127.0.0.1", port), timeout=1)
                break
            except OSError:
                if time.time() > end:
                    raise
                time.sleep(0.2)
        self.s.settimeout(0.1)
        self.buf = ""
        self.strip_logs = False
        self.logs = []

    def _pump(self):
        try:
            data = self.s.recv(65536)
            if data:
                self.buf += data.decode(errors="replace")
                if self.strip_logs:
                    def keep(m):
                        self.logs.append(m.group(0).strip())
                        return ""
                    self.buf = LOG_LINE.sub(keep, self.buf)
        except socket.timeout:
            pass

    def expect(self, pattern, timeout=10):
        """Wait for a regex in the received text; consume up to the end of the match."""
        end = time.time() + timeout
        rx = re.compile(pattern)
        while True:
            m = rx.search(self.buf)
            if m:
                text = self.buf[: m.end()]
                self.buf = self.buf[m.end():]
                return m, text
            if time.time() > end:
                raise TimeoutError(f"no {pattern!r} within {timeout}s; got: {self.buf[-500:]!r}")
            self._pump()

    def send(self, text):
        self.s.sendall(text.encode())

    def cmd(self, line, prompt=r"\r\n> ", timeout=10):
        """Send a console command and return its output (without the echo and the prompt)."""
        self.buf = ""
        self.send(line + "\r")
        _, text = self.expect(re.escape(line) + r"\r\n([\s\S]*?)" + prompt, timeout)
        return text[len(line) + 2: -len("\r\n> ")] if text.endswith("\r\n> ") else text

    def drain(self, seconds):
        end = time.time() + seconds
        while time.time() < end:
            self._pump()
        out, self.buf = self.buf, ""
        return out

class Sim:
    def __init__(self, resc, log_path, before_start=()):
        self.resc = resc
        self.log_path = log_path
        self.before_start = list(before_start)   # monitor commands run before "start"
        self.mon_lock = threading.Lock()          # Renode accepts one monitor client: threads share it

    def __enter__(self):
        ports.require_free(ports.SIM_PORTS)
        self.log = open(self.log_path, "w")
        self.proc = subprocess.Popen(
            ["renode", "--disable-gui", "--plain", "--port", str(MONITOR_PORT),
             "-e", "; ".join([f"include @{self.resc}"] + self.before_start + ["start"])],
            cwd=ROOT, stdout=self.log, stderr=subprocess.STDOUT,
            start_new_session=True)    # `renode` is a wrapper script: its process group is what has to be stopped
        try:
            self._connect_monitor()
        except BaseException:
            self._kill()
            raise
        return self

    def _connect_monitor(self):
        end = time.time() + 30
        while True:
            try:
                self.mon = socket.create_connection(("127.0.0.1", MONITOR_PORT), timeout=1)
                break
            except OSError:
                if time.time() > end or self.proc.poll() is not None:
                    raise RuntimeError("Renode monitor did not start; see " + self.log_path)
                time.sleep(0.3)
        self.mon.settimeout(0.2)
        self._mon_read(1.0)
        if self.proc.poll() is not None:
            raise RuntimeError("Renode exited during start-up; see " + self.log_path)

    def _kill(self):
        try:
            os.killpg(self.proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        self.proc.wait()
        if not self.log.closed:
            self.log.close()

    def _mon_read(self, wait):
        end = time.time() + wait
        out = b""
        while time.time() < end:
            try:
                d = self.mon.recv(65536)
                if d:
                    out += d
            except socket.timeout:
                pass
        return out.decode(errors="replace")

    def monitor(self, command, wait=1.0):
        with self.mon_lock:
            self.mon.sendall(command.encode() + b"\n")
            return self._mon_read(wait)

    def read32(self, addr):
        out = self.monitor(f"sysbus ReadDoubleWord 0x{addr:08X}", 0.6)
        m = re.findall(r"0x([0-9A-Fa-f]{8})", out)
        if not m:
            raise RuntimeError("no value from monitor: " + out)
        return int(m[-1], 16)

    def uart(self, port):
        return Uart(port)

    def __exit__(self, *exc):
        try:
            self.monitor("quit", 0.5)
        except Exception:
            pass
        try:
            self.proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            pass
        self._kill()                    # also catches a simulator that ignored "quit"
