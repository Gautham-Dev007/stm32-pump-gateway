#!/usr/bin/env python3
"""Connects the EC200U emulator (tools/ec200u_emu.py) to the gateway running in Renode."""
import os
import re
import socket
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ec200u_emu import EC200U  # noqa: E402

class Monitor:
    def __init__(self, port=12345):
        end = time.time() + 30
        while True:
            try:
                self.s = socket.create_connection(("127.0.0.1", port), timeout=1)
                break
            except OSError:
                if time.time() > end:
                    raise
                time.sleep(0.3)
        self.s.settimeout(0.1)
        self.lock = threading.Lock()
        self.cmd("", 0.3)

    def cmd(self, text, wait=0.25):
        with self.lock:
            self.s.sendall(text.encode() + b"\n")
            out = b""
            end = time.time() + wait
            while time.time() < end:
                try:
                    d = self.s.recv(65536)
                    if d:
                        out += d
                except socket.timeout:
                    pass
            return out.decode(errors="replace")

class Bridge(threading.Thread):
    def __init__(self, emu=None, uart_port=34569, monitor_port=12345, monitor=None):
        """monitor: an object with .cmd(text, wait) or a callable (text, wait) when the caller already holds"""
        super().__init__(daemon=True)
        self.emu = emu or EC200U()
        self.uart_port = uart_port
        if monitor is None:
            self.mon = Monitor(monitor_port)
        else:
            self.mon = type("M", (), {"cmd": staticmethod(monitor)})()
        self.stop_flag = False
        self.t0 = time.monotonic()
        self.seen_boots = 0
        self.log = []
        self.latest = None
        self.to_set = []
        self.emu.status_cb = self._status_cb
        self._setting = False

    def now(self):
        return int((time.monotonic() - self.t0) * 1000)

    def _status_cb(self, on):
        if self._setting:
            return
        self.to_set.append(on)   # the poller thread tells the pin model (a monitor call takes ~0.2 s)

    def _read_state(self):
        out = self.mon.cmd("gpioPortD.modem State", 0.25)
        m = re.search(r"boot=(\d+) on=(\d) off=(\d+) restart=(\d+)", out)
        return tuple(int(x) for x in m.groups()) if m else None

    def _poller(self):
        """Monitor access is slow (~0.25 s a call): it lives in its own thread so that the UART is never kept waiting."""
        while not self.stop_flag:
            while self.to_set:
                on = self.to_set.pop(0)
                self.mon.cmd("gpioPortD.modem ModuleOn " + ("true" if on else "false"), 0.2)
            st = self._read_state()
            if st:
                self.latest = st

    def run(self):
        threading.Thread(target=self._poller, daemon=True).start()
        end = time.time() + 40
        while True:
            try:
                u = socket.create_connection(("127.0.0.1", self.uart_port), timeout=1)
                break
            except OSError:
                if time.time() > end or self.stop_flag:
                    return
                time.sleep(0.3)
        u.settimeout(0.01)
        last_poll = 0.0
        while not self.stop_flag:
            now = self.now()
            if True:
                st = self.latest
                if st:
                    boots, on, offs, restarts = st
                    self._setting = True
                    if on and boots != self.seen_boots:
                        self.seen_boots = boots
                        self.emu.power_event(now, "boot")
                        self.log.append((now, "boot"))
                    elif not on and self.emu.on:
                        self.emu.power_event(now, "off")
                        self.log.append((now, "off"))
                    self._setting = False
            try:
                d = u.recv(4096)
                if d:
                    self.emu.feed(d, now)
                elif d == b"":
                    break
            except socket.timeout:
                pass
            except OSError:
                break
            out = self.emu.poll(now)
            if out:
                try:
                    u.sendall(out)
                except OSError:
                    break

    def stop(self):
        self.stop_flag = True

def main(argv):
    emu = EC200U()
    it = iter(argv)
    for a in it:
        if a == "--sim":
            emu.sim = next(it)
        elif a == "--reg":
            emu.registration = next(it)
        elif a == "--iccid":
            emu.iccid = next(it)
        elif a == "--imsi":
            emu.imsi = next(it)
        elif a == "--reg-ms":
            emu.reg_ms = int(next(it))
        elif a == "--mqtt-map":      # broker.hivemq.com=127.0.0.1:1883 : the emulated module reaches that name at another address (offline fallback)
            name, addr = next(it).split("=")
            host, port = addr.rsplit(":", 1)
            emu.mqtt.host_map[name] = (host, int(port))
        else:
            print(__doc__)
            return
    b = Bridge(emu)
    b.start()
    print("EC200U emulator connected to the simulator (Ctrl-C to stop)")
    print("type here:  call +919800000001 | key 4 | keys 4821# | hangup | sms +919800000001 4821 STATUS | spoken | dtmf ascii|char | dtmf off|on")
    import threading

    def control():
        for raw in sys.stdin:
            w = raw.split()
            if not w:
                continue
            try:
                if w[0] == "call":
                    print("ringing" if emu.voice.incoming(w[1], b.now()) else "a call is already up")
                elif w[0] in ("key", "keys"):
                    for ch in w[1]:
                        emu.voice.dtmf(ch, b.now())
                        time.sleep(0.3)
                elif w[0] == "hangup":
                    emu.voice.remote_hangup(b.now())
                elif w[0] == "sms":
                    emu.inject_sms(w[1], " ".join(w[2:]), b.now())
                elif w[0] == "spoken":
                    for t, text in emu.voice.spoken:
                        print(f"  said: {text}")
                elif w[0] == "dtmf" and w[1] in ("ascii", "char"):
                    emu.voice.dtmf_format = w[1]
                elif w[0] == "dtmf" and w[1] in ("on", "off"):
                    emu.voice.dtmf_support = w[1] == "on"
                else:
                    print("?")
            except Exception as e:
                print("error:", e)

    threading.Thread(target=control, daemon=True).start()
    try:
        while b.is_alive():
            time.sleep(1)
    except KeyboardInterrupt:
        pass

if __name__ == "__main__":
    main(sys.argv[1:])
