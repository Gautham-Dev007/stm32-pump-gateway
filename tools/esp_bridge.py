#!/usr/bin/env python3
"""Connects the ESP-AT emulator (tools/esp_at_emu.py) to Renode."""
import os
import re
import socket
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from esp_at_emu import EspAt  # noqa: E402

class EspBridge(threading.Thread):
    def __init__(self, emu=None, uart_port=34570, monitor=None):
        super().__init__(daemon=True)
        self.emu = emu or EspAt()
        self.uart_port = uart_port
        self.mon = monitor
        self.stop_flag = False
        self.t0 = time.monotonic()
        self.seen_boots = 0
        self.pins = None
        self.lock = threading.Lock()
        self.todo = []                 # actions from the test thread, run in the bridge thread

    def now(self):
        return int((time.monotonic() - self.t0) * 1000)

    def _poller(self):
        """A monitor call takes about 0.25 s: it lives in its own thread so the UART never waits for it."""
        while not self.stop_flag:
            out = self.mon("gpioPortD.esp State", 0.25)
            m = re.search(r"boots=(\d+) en=(\d) io0=(\d) download=(\d+)", out)
            if m:
                self.pins = tuple(int(x) for x in m.groups())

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
        while not self.stop_flag:
            now = self.now()
            st = self.pins
            if st:
                boots, en, io0, download = st
                if boots != self.seen_boots:
                    self.seen_boots = boots
                    self.emu.boot(now)
                elif not en and self.emu.on:
                    self.emu.power_off()
            with self.lock:
                todo, self.todo = self.todo, []
            for fn in todo:
                fn(now)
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

    # ---- what a phone does (callable from the test thread) ----
    def _later(self, fn):
        with self.lock:
            self.todo.append(fn)

    def connect_phone(self, addr="60:51:42:fe:98:aa"):
        self._later(lambda now: self.emu.connect(addr, now))

    def disconnect_phone(self):
        self._later(lambda now: self.emu.disconnect(now))

    def phone_write(self, text, srv=1, char=3):
        self._later(lambda now: self.emu.client_write(srv, char, text, now))

    def phone_read(self, srv=1, char=2):
        return self.emu.client_read(srv, char)

    def stop(self):
        self.stop_flag = True
