#!/usr/bin/env python3
"""ESP32 / ESP-AT emulator for the gateway tests: the BLE GATT server side of ESP-AT."""
import heapq
import re

class EspAt:
    def __init__(self):
        self.ready_ms = 300           # "ready" this long after the start
        self.no_ready = False         # the module boots but does not print "ready"
        self.mute = False             # does not answer anything
        self.errors = {}              # command prefix -> number of times to answer ERROR
        self.cmd_ms = 10
        self.on = False
        self.reset_state()
        self.log = []                 # every command received, in order
        self.out = []
        self.seq = 0
        self.boots = 0
        self.name = "ESP-AT"
        self.write_log = []           # (conn, srv, char, text) the module reported to the firmware

    def reset_state(self):
        self.echo = True
        self.role = 0
        self.service_created = False
        self.service_started = False
        self.advertising = False
        self.conn = None
        self.addr = None
        self.attr = {(1, 2): b"", (1, 3): b""}   # characteristic values by (service, characteristic)
        self.rx = b""
        self.data_wait = 0
        self.data = b""
        self.data_target = None

    # ---- output ----
    def _emit(self, now, text):
        self.seq += 1
        heapq.heappush(self.out, (now, self.seq, text.encode() if isinstance(text, str) else text))

    def poll(self, now):
        out = b""
        while self.out and self.out[0][0] <= now:
            out += heapq.heappop(self.out)[2]
        return out

    # ---- power ----
    def boot(self, now):
        self.boots += 1
        self.on = True
        self.reset_state()
        self.out = []
        self._emit(now, "\r\nets Jun  8 2016 00:22:57\r\n\r\nrst:0x1 (POWERON_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)\r\n")
        if not self.no_ready:
            self._emit(now + self.ready_ms, "\r\nready\r\n")

    def power_off(self):
        self.on = False
        self.out = []

    # ---- the phone ----
    def connect(self, addr, now):
        if not self.advertising:
            return False
        self.conn = 0
        self.addr = addr
        self.advertising = False                       # advertising ends by itself on a connection (manual)
        self._emit(now, '\r\n+BLECONN:0,"%s"\r\n' % addr)
        return True

    def disconnect(self, now):
        if self.conn is None:
            return
        self._emit(now, '\r\n+BLEDISCONN:0,"%s"\r\n' % self.addr)
        self.conn = None
        self.addr = None

    def client_write(self, srv, char, text, now):
        """A client writes a characteristic; the module reports it as the manual's +WRITE line."""
        if self.conn is None or not self.service_started or (srv, char) not in self.attr:
            return False
        data = text.encode() if isinstance(text, str) else text
        self.write_log.append((self.conn, srv, char, data))
        self._emit(now, b"\r\n+WRITE:%d,%d,%d,,%d,%s\r\n" % (self.conn, srv, char, len(data), data))
        return True

    def client_read(self, srv, char):
        return self.attr.get((srv, char))

    # ---- the firmware's bytes ----
    def feed(self, data, now):
        if not self.on or self.mute:
            return
        for b in data:
            if self.data_wait:
                self.data += bytes([b])
                if len(self.data) == self.data_wait:
                    self.attr[self.data_target] = self.data
                    self.data_wait = 0
                    self._emit(now + self.cmd_ms, "\r\nOK\r\n")
                continue
            if b == 13:
                line = self.rx.decode(errors="replace")
                self.rx = b""
                if line:
                    self._command(line, now)
            elif b != 10:
                self.rx += bytes([b])

    def _reply(self, now, text="OK"):
        self._emit(now + self.cmd_ms, "\r\n%s\r\n" % text)

    def _command(self, line, now):
        self.log.append(line)
        if self.echo:
            self._emit(now, line + "\r\n")
        for pre in list(self.errors):
            if line.startswith(pre) and self.errors[pre] > 0:
                self.errors[pre] -= 1
                self._reply(now, "ERROR")
                return
        if line == "AT":
            return self._reply(now)
        if line == "ATE0":
            self.echo = False
            return self._reply(now)
        if line == "ATE1":
            self.echo = True
            return self._reply(now)
        if line == "AT+BLEINIT=2":
            if self.role:
                return self._reply(now, "ERROR")
            self.role = 2
            return self._reply(now)
        m = re.fullmatch(r'AT\+BLENAME="([^"]{1,32})"', line)
        if m:
            if not self.role:
                return self._reply(now, "ERROR")
            self.name = m.group(1)
            return self._reply(now)
        if line == "AT+BLEGATTSSRVCRE":
            if self.role != 2 or self.conn is not None or self.service_created:
                return self._reply(now, "ERROR")      # manual: right after init, before any connection
            self.service_created = True
            return self._reply(now)
        if line == "AT+BLEGATTSSRVSTART":
            if not self.service_created:
                return self._reply(now, "ERROR")
            self.service_started = True
            return self._reply(now)
        if line == "AT+BLEADVSTART":
            if self.role not in (2, 3):
                return self._reply(now, "ERROR")
            self.advertising = self.conn is None
            return self._reply(now)
        m = re.fullmatch(r"AT\+BLEGATTSSETATTR=(\d+),(\d+),,(\d+)", line)
        if m:
            srv, char, n = int(m.group(1)), int(m.group(2)), int(m.group(3))
            if not self.service_started or (srv, char) not in self.attr or n < 1 or n > 512:
                return self._reply(now, "ERROR")
            self.data_wait, self.data, self.data_target = n, b"", (srv, char)
            return self._emit(now + self.cmd_ms, "\r\n>")
        self._reply(now, "ERROR")
