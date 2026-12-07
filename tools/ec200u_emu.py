#!/usr/bin/env python3
"""Quectel EC200U emulator for the gateway tests."""
import heapq
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

class EC200U:
    def __init__(self, **kw):
        # timing, ms after the module started
        self.rdy_ms = 2000
        self.sim_ms = 3000
        self.reg_ms = 8000
        self.act_ms = 2000
        self.cmd_ms = 20
        # identity
        self.imei = "866000000000017"
        self.imsi = "404450123456789"
        self.iccid = "8991000000000000001F"
        self.fw = "EC200UCNAAR03A15M08"
        self.oper = "TEST OPERATOR"
        # behaviour switches (change at any time)
        self.sim = "ready"            # ready | absent | pin | puk
        self.registration = "ok"      # ok | denied | never | roaming
        self.send_rdy = False         # "RDY" is not documented for the EC200U; some firmware revisions print it
        self.no_boot = False          # powers on, STATUS low, but never answers AT
        self.silent = {}              # command prefix -> number of requests to ignore
        self.errors = {}              # command prefix -> [count, "ERROR" | "+CME ERROR: n"]
        self.garbage_before = 0       # prefix the next response with line noise (count)
        self.apn_expected = None      # if set, QIACT fails unless QICSGP used this APN
        self.status_cb = None         # called with the new STATUS (True = module on) when the module decides
        # state
        self.on = False
        self.rail = False
        self.echo = True
        self.out = []                 # heap of (due, seq, bytes)
        self.seq = 0
        self.buf = b""
        self.boot_at = 0
        self.busy_until = 0
        self.ctx_apn = ""
        self.ctx_active = False
        self.cereg_n = 0
        self.creg_n = 0
        self.attached = False
        self.log = []                 # (now, "rx"|"tx", text)
        self.boots = 0
        self.last_key = None
        self.key_t0 = None
        self.reset_t0 = None
        self.pend_urc = []
        self.act_done_at = None
        self.reg_notified = False
        self._pending_off = None
        # SMS
        self.sms = {}                 # index -> {"stat", "oa", "text", "scts"}
        self.sent_sms = []            # (now, destination, text) of every message the firmware sent
        self.sms_mode = None          # {"to", "buf"} between the "> " prompt and Ctrl-Z
        self.cmgf = 0                 # 0 PDU (the module's default after power-up), 1 text
        self.cnmi_mt = 0
        self.mr = 0
        self.sms_send_ms = 500
        self.sms_fail = 0             # fail this many AT+CMGS with +CMS ERROR: 330
        self.data_mode = None         # {"need": n, "buf": b"", "done": fn(data, now)}: raw bytes after a ">" prompt (MQTT, will)
        from ec200u_mqtt import Mqtt
        from ec200u_voice import Voice
        self.mqtt = Mqtt(self)
        self.voice = Voice(self)

    # ---- power -------------------------------------------------------------------------------
    def _status(self, v):
        if self.status_cb:
            self.status_cb(v)

    def boot(self, now):
        self.on = True
        self.boots += 1
        self.boot_at = now
        self.echo = True
        self.buf = b""
        self.out = []
        self.ctx_active = False
        self.attached = False
        self.act_done_at = None
        self.reg_notified = False
        self.cereg_n = self.creg_n = 0
        self.cmgf = 0
        self.cnmi_mt = 0
        self.sms_mode = None
        self.data_mode = None
        self.mqtt.reset()   # the module forgets every QMTCFG when it restarts
        self.voice.reset()
        self._status(True)
        if not self.no_boot and self.send_rdy:
            self._send(self.boot_at + self.rdy_ms, "RDY")

    def shutdown(self, now, urc=True):
        if urc and self.on:
            self._send(now, "POWERED DOWN")
        self.on = False
        self.out = [] if not urc else self.out
        self.mqtt.reset()
        self.voice.reset()
        self.ctx_active = False
        self._status(False)

    def pins(self, now, pwr_en, pwrkey_low, reset_low):
        """Host-test pin logic (in Renode the C# model does this and calls power_event)."""
        if not pwr_en:
            if self.rail:
                self.rail = False
                if self.on:
                    self.shutdown(now, urc=False)
            return
        self.rail = True
        if pwrkey_low and self.key_t0 is None:
            self.key_t0 = now
        if not pwrkey_low and self.key_t0 is not None:
            held, self.key_t0 = now - self.key_t0, None
            if not self.on and held >= 2000:
                self.boot(now)
            elif self.on and held >= 3000:
                self.shutdown(now, urc=False)
        if reset_low and self.reset_t0 is None:
            self.reset_t0 = now
        if not reset_low and self.reset_t0 is not None:
            held, self.reset_t0 = now - self.reset_t0, None
            if self.on and held >= 100:
                self.boot(now)

    def power_event(self, now, kind):
        """Renode path: the C# pin model decided; kind = 'boot' | 'off'."""
        if kind == "boot":
            self.boot(now)
        elif kind == "off":
            self.shutdown(now, urc=False)

    @property
    def status_on(self):
        return self.on

    # ---- UART --------------------------------------------------------------------------------
    def _send(self, due, text, raw=False):
        data = text if isinstance(text, bytes) else (text if raw else "\r\n" + text + "\r\n").encode()
        self.seq += 1
        heapq.heappush(self.out, (due, self.seq, data))

    def poll(self, now):
        self._tick(now)
        data = b""
        while self.out and self.out[0][0] <= now:
            data += heapq.heappop(self.out)[2]
        if data:
            self.log.append((now, "tx", data.decode(errors="replace")))
        return data

    def feed(self, data, now):
        if not self.on:
            return
        for b in data:
            if self.data_mode is not None:
                dm = self.data_mode
                dm["buf"] += bytes([b])
                if len(dm["buf"]) >= dm["need"]:
                    self.data_mode = None
                    dm["done"](dm["buf"][:dm["need"]], now)
                continue
            if self.sms_mode is not None:
                if b == 0x1A:
                    self._sms_done(now, cancel=False)
                elif b == 0x1B:
                    self._sms_done(now, cancel=True)
                else:
                    self.sms_mode["buf"] += bytes([b])
                continue
            if b in (0x0D,):
                line, self.buf = self.buf.decode(errors="replace"), b""
                if line.strip():
                    self.log.append((now, "rx", line))
                    self._command(line.strip(), now)
            elif b != 0x0A:
                self.buf += bytes([b])

    # ---- time based events -------------------------------------------------------------------
    def _tick(self, now):
        if not self.on:
            return
        if self._pending_off is not None and now >= self._pending_off:
            self._pending_off = None
            self.shutdown(now, urc=False)
            return
        self.mqtt.tick(now)
        self.voice.tick(now)
        if not self.reg_notified and self._registered(now) and self.creg_n >= 2:
            self.reg_notified = True
            self._send(now, f'+CEREG: {self._cereg_stat(now)}')
        if self.act_done_at is not None and now >= self.act_done_at:
            self.act_done_at = None
            self.ctx_active = True

    def _registered(self, now):
        return self.registration in ("ok", "roaming") and now - self.boot_at >= self.reg_ms

    def _cereg_stat(self, now):
        if self.registration == "denied":
            return 3
        if self.registration == "never":
            return 2
        if self._registered(now):
            return 5 if self.registration == "roaming" else 1
        return 2

    # ---- commands ----------------------------------------------------------------------------
    def _command(self, line, now):
        if self.no_boot:
            return
        for pref in list(self.silent):
            if line.upper().startswith(pref.upper()) and self.silent[pref] > 0:
                self.silent[pref] -= 1
                return
        due = max(now, self.busy_until) + self.cmd_ms
        self.busy_until = due
        if self.echo:
            self._send(now, line + "\r", raw=True)
        for pref, ent in list(self.errors.items()):
            if line.upper().startswith(pref.upper()) and ent[0] > 0:
                ent[0] -= 1
                self._send(due, ent[1])
                return
        if self.garbage_before > 0:
            self.garbage_before -= 1
            self._send(due, b"\xff\xfe~~\x00junk\r\n", raw=True)
        up = line.upper()
        rsp = self._dispatch(line, up, now, due)
        if rsp is None:
            return
        body, delay = rsp
        lines = [x for x in body if x is not None]
        text = "".join("\r\n" + x + "\r\n" for x in lines)
        self.seq += 1
        heapq.heappush(self.out, (due + delay, self.seq, text.encode()))
        self.busy_until = due + delay

    def _ok(self, *body, delay=0):
        return list(body) + ["OK"], delay

    def _err(self, text="ERROR"):
        return [text], 0

    def _dispatch(self, line, up, now, due):
        t = now - self.boot_at
        if up == "AT":
            return self._ok()
        if up == "ATE0":
            self.echo = False
            return self._ok()
        if up == "ATE1":
            self.echo = True
            return self._ok()
        if up == "ATI":
            return self._ok("Quectel", "EC200U", "Revision: " + self.fw)
        if up.startswith("AT+CMEE="):
            return self._ok()
        if up.startswith("AT+IFC="):
            return self._ok() if re.fullmatch(r"AT\+IFC=[0-2],[0-2]", up) else self._err()
        if up in ("AT+GSN", "AT+CGSN"):
            return self._ok(self.imei)
        if up == "AT+CGMR":
            return self._ok(self.fw)
        if up == "AT+CPIN?":
            if self.sim == "absent":
                return self._err("+CME ERROR: 10")
            if t < self.sim_ms:
                return self._err("+CME ERROR: 14")
            return self._ok("+CPIN: " + {"ready": "READY", "pin": "SIM PIN", "puk": "SIM PUK"}[self.sim])
        if up == "AT+QCCID":
            return self._ok("+QCCID: " + self.iccid) if self._sim_ok(t) else self._err("+CME ERROR: 10")
        if up == "AT+CIMI":
            return self._ok(self.imsi) if self._sim_ok(t) else self._err("+CME ERROR: 10")
        m = re.fullmatch(r"AT\+(CREG|CEREG|CGREG)=(\d)", up)
        if m:
            if m.group(1) == "CEREG":
                self.cereg_n = int(m.group(2))
            else:
                self.creg_n = int(m.group(2))
            return self._ok()
        m = re.fullmatch(r"AT\+(CREG|CEREG|CGREG)\?", up)
        if m:
            if not self._sim_ok(t):
                return self._err("+CME ERROR: 10")
            n = self.cereg_n if m.group(1) == "CEREG" else self.creg_n
            stat = self._cereg_stat(now)
            if m.group(1) == "CREG":
                stat = 0 if stat != 1 and stat != 5 else stat
            if self._registered(now) and n >= 2:
                return self._ok(f'+{m.group(1)}: {n},{stat},"1A2B","0123ABCD",7')
            return self._ok(f"+{m.group(1)}: {n},{stat}")
        if up == "AT+CSQ":
            return self._ok("+CSQ: 23,99" if self._registered(now) else "+CSQ: 99,99")
        if up == "AT+COPS?":
            if self._registered(now):
                return self._ok(f'+COPS: 0,0,"{self.oper}",7')
            return self._ok("+COPS: 0")
        if up == "AT+CGATT?":
            return self._ok(f"+CGATT: {1 if self.attached or self._registered(now) else 0}")
        if up == "AT+CGATT=1":
            self.attached = self._registered(now)
            return self._ok(delay=300) if self.attached else self._err("+CME ERROR: 30")
        m = re.fullmatch(r'AT\+QICSGP=(\d+),(\d)(?:,"([^"]*)"(?:,"([^"]*)",?"?([^"]*)"?(?:,(\d))?)?)?', line, re.I)
        if m:
            self.ctx_apn = m.group(3) or ""
            auth = m.group(6)
            if m.group(4) and auth in (None, "0"):
                return self._err()   # a user name needs an authentication type
            if auth not in (None, "0", "1", "2"):
                return self._err()   # the manual lists 0 none, 1 PAP, 2 CHAP only
            return self._ok()
        if up == "AT+QIACT?":
            if self.ctx_active:
                return self._ok('+QIACT: 1,1,1,"10.64.12.34"')
            return self._ok()
        if up == "AT+QIACT=1":
            if not self._registered(now):
                return self._err("+CME ERROR: 30")
            if self.apn_expected is not None and self.ctx_apn != self.apn_expected:
                return self._err("+CME ERROR: 566")
            if self.ctx_active:
                return self._err("+CME ERROR: 563")
            self.act_done_at = due + self.act_ms
            return self._ok(delay=self.act_ms)
        if up.startswith("AT+QIDEACT"):
            self.ctx_active = False
            return self._ok()
        if up == "AT+CFUN=1,1":
            self._send(due, "OK")
            self.busy_until = due
            self._status(True)
            self.boot_at = due + 300
            self.echo = True
            self.ctx_active = False
            self.attached = False
            self.reg_notified = False
            self.cereg_n = self.creg_n = 0
            self.boots += 1
            if self.send_rdy:
                self._send(self.boot_at + self.rdy_ms, "RDY")
            return None
        if up == "AT+QPOWD=1":
            self._send(due, "OK")
            self._send(due + 500, "POWERED DOWN")
            self.out.sort()
            self._pending_off = due + 1500
            return None
        r = self.voice.command(line, up, now, due)
        if r is not NotImplemented:
            return r
        if up.startswith("AT+QMT"):
            return self.mqtt.command(line, up, now, due)
        # ---- SMS (AT manual V1.1: CMGF, CSCS, CNMI, CPMS, CMGL, CMGR, CMGD, CMGS, QINISTAT)
        m = re.fullmatch(r"AT\+CMGF=([01])", up)
        if m:
            self.cmgf = int(m.group(1))
            return self._ok()
        if up.startswith("AT+CSCS="):
            return self._ok() if re.fullmatch(r'AT\+CSCS="(GSM|IRA|HEX|UCS2|PCCP936)"', up) else self._err()
        m = re.fullmatch(r"AT\+CNMI=(\d),(\d)(?:,(\d),(\d)(?:,(\d))?)?", up)
        if m:
            self.cnmi_mt = int(m.group(2))
            return self._ok()
        if up.startswith("AT+CPMS="):
            if not re.fullmatch(r'AT\+CPMS="(SM|ME|MT)"(,"(SM|ME|MT)"(,"(SM|ME|MT)")?)?', up):
                return self._err("+CMS ERROR: 302")
            n = len(self.sms)
            return self._ok(f"+CPMS: {n},30,{n},30,{n},30")
        if up == "AT+QINISTAT":
            if self.sim != "ready" or t < self.sim_ms:
                return self._ok("+QINISTAT: 0")
            return self._ok("+QINISTAT: " + ("7" if t >= self.sim_ms + 1500 else "1"))
        m = re.fullmatch(r'AT\+CMGL(?:="(ALL|REC UNREAD|REC READ)")?', up)
        if m:
            if self.cmgf != 1:
                return self._err("+CMS ERROR: 302")
            want = m.group(1) or "REC UNREAD"
            lines = []
            for i in sorted(self.sms):
                e = self.sms[i]
                if want == "ALL" or e["stat"] == want:
                    lines.append(f'+CMGL: {i},"{e["stat"]}","{e["oa"]}",,"{e["scts"]}"')
                    lines.append(e["text"])
                    e["stat"] = "REC READ"
            return self._ok(*lines)
        m = re.fullmatch(r"AT\+CMGR=(\d+)", up)
        if m:
            if self.cmgf != 1:
                return self._err("+CMS ERROR: 302")
            e = self.sms.get(int(m.group(1)))
            if e is None:
                return self._err("+CMS ERROR: 321")
            hdr = f'+CMGR: "{e["stat"]}","{e["oa"]}",,"{e["scts"]}"'
            e["stat"] = "REC READ"
            return self._ok(hdr, e["text"])
        m = re.fullmatch(r"AT\+CMGD=(\d+)(?:,(\d))?", up)
        if m:
            flag = int(m.group(2) or 0)
            if flag == 0:
                if int(m.group(1)) not in self.sms:
                    return self._err("+CMS ERROR: 321")
                del self.sms[int(m.group(1))]
            else:
                self.sms.clear()
            return self._ok()
        m = re.fullmatch(r'AT\+CMGS="([+0-9]{3,20})"', up)
        if m:
            if self.cmgf != 1:
                return self._err("+CMS ERROR: 302")
            self.sms_mode = {"to": m.group(1), "buf": b""}
            self._send(due, b"\r\n> ", raw=True)
            return None
        return self._err()

    def _sms_done(self, now, cancel):
        m, self.sms_mode = self.sms_mode, None
        due = max(now, self.busy_until)
        if cancel:
            self._send(due, "OK")
            return
        if self.sms_fail > 0:
            self.sms_fail -= 1
            self._send(due + self.sms_send_ms, "+CMS ERROR: 330")
            return
        self.mr += 1
        text = m["buf"].decode(errors="replace")
        self.sent_sms.append((now, m["to"], text))
        self._send(due + self.sms_send_ms, f"+CMGS: {self.mr}\r\n\r\nOK")
        self.busy_until = due + self.sms_send_ms

    def inject_sms(self, oa, text, now, stat="REC UNREAD"):
        """A message arrives from the network: stored in the SIM, announced by +CMTI if CNMI allows."""
        idx = next(i for i in range(1, 100) if i not in self.sms)
        self.sms[idx] = {"stat": stat, "oa": oa, "text": text, "scts": "26/12/06,10:00:00+22"}
        if self.on and self.cnmi_mt == 1:
            self._send(now, f'+CMTI: "SM",{idx}')
        return idx

    def _sim_ok(self, t):
        return self.sim == "ready" and t >= self.sim_ms

# ---- stdio protocol for the C host tests ------------------------------------------------------
def serve_stdio(emu, stdin=sys.stdin, stdout=sys.stdout):
    """One line in, one line out. In:  S <now_ms> <pwr_en> <pwrkey_low> <reset_low> <hex|->"""
    for raw in stdin:
        parts = raw.split()
        if not parts:
            continue
        if parts[0] == "#":
            _control(emu, parts[1:])
            print("ok", flush=True)
            continue
        _, now, pe, pk, rs, hx = parts[:6]
        now = int(now)
        emu.pins(now, pe == "1", pk == "1", rs == "1")
        if hx != "-":
            emu.feed(bytes.fromhex(hx), now)
        out = emu.poll(now)
        print(f"{1 if emu.status_on else 0} {out.hex() or '-'}", flush=True)

def _control(emu, a):
    k = a[0]
    if k in ("sim", "registration"):
        setattr(emu, k, a[1])
    elif k in ("rdy_ms", "sim_ms", "reg_ms", "act_ms", "cmd_ms"):
        setattr(emu, k, int(a[1]))
    elif k == "no_boot":
        emu.no_boot = a[1] == "1"
    elif k == "silent":
        emu.silent[a[1]] = int(a[2])
    elif k == "error":
        emu.errors[a[1]] = [int(a[2]), " ".join(a[3:])]
    elif k == "apn":
        emu.apn_expected = a[1]
    elif k == "deact":
        emu.ctx_active = False
        emu._send(0, '+QIURC: "pdpdeact",1')
    elif k == "poweroff":
        emu.shutdown(0, urc=False)

if __name__ == "__main__":
    if "--stdio" in sys.argv:
        serve_stdio(EC200U())
    else:
        print(__doc__)
