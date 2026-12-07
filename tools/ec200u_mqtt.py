#!/usr/bin/env python3
"""MQTT part of the EC200U emulator: the AT+QMT* commands of the Quectel"""
import re
import socket
import threading
import time

try:
    import paho.mqtt.client as paho
except ImportError:   # the host C tests do not need MQTT
    paho = None

CLIENTS = range(0, 6)

class Mqtt:
    def __init__(self, emu):
        self.emu = emu
        self.lock = threading.Lock()
        self.events = []                 # (kind, data) from threads, drained by tick()
        self.host_map = {}               # {"broker.hivemq.com": ("127.0.0.1", 1883)} offline fallback
        # fault injection
        self.open_result = None          # force +QMTOPEN: 0,<n>
        self.open_delay_ms = 400
        self.connect_ret = None          # force a CONNACK return code
        self.prompt_space = False        # "> " instead of ">"
        self.publish_error = 0           # answer the next n QMTPUBEX with ERROR
        self.log = []                    # every command line, for the tests
        self.published = []              # (topic, payload bytes, qos, retain) accepted from the firmware
        self.received = []               # (topic, payload bytes) delivered to the firmware
        self.reset()

    # ------------------------------------------------------------------ state
    def reset(self):
        c = getattr(self, "client", None)
        if c is not None:
            try:
                c.loop_stop()
                c.disconnect()
            except Exception:
                pass
        self.client = None
        self.cfg = self._default_cfg()
        self.opened = None               # (host, port) after +QMTOPEN: 0,0
        self.connected = False
        self.connecting = False
        self.state = 0
        self.pending_pub = {}            # paho mid -> msgid
        self.pending_sub = {}
        self.inflight = 0
        self.gen = getattr(self, "gen", 0) + 1   # events of an older client generation are ignored
        with self.lock:
            self.events = []

    @staticmethod
    def _default_cfg():
        # the values the module starts with after power-up (the note's defaults where it gives them)
        return dict(version=4, pdpcid=1, ssl=(0, 1), keepalive=120, session=1, timeout=(5, 3, 0), will=None,
                    recv=(0, 0), send_mode=0, dataformat=(0, 0), qmtping=5)

    def _post(self, kind, data=None, gen=None):
        with self.lock:
            self.events.append((kind, data, self.gen if gen is None else gen))

    # ------------------------------------------------------------------ commands
    def command(self, line, up, now, due):
        """Returns the emulator's (body, delay) answer or None when the answer is sent here."""
        self.log.append(line)
        emu = self.emu
        if paho is None:
            return emu._err()
        m = re.fullmatch(r'AT\+QMTCFG="([a-z/]+)",(\d)(?:,(.*))?', line, re.I)
        if m:
            return self._cfg(m.group(1).lower(), int(m.group(2)), m.group(3), now, due)
        m = re.fullmatch(r'AT\+QMTOPEN=(\d),"([^"]{1,100})",(\d{1,5})', line)
        if m:
            idx, host, port = int(m.group(1)), m.group(2), int(m.group(3))
            if idx not in CLIENTS or not 1 <= port <= 65535:
                return emu._err()
            threading.Thread(target=self._open, args=(host, port, self.gen), daemon=True).start()
            self.pending_open_at = now + self.open_delay_ms
            return emu._ok()
        if up == "AT+QMTOPEN?":
            return emu._ok(*(['+QMTOPEN: 0,"%s",%d' % self.opened] if self.opened else []))
        m = re.fullmatch(r'AT\+QMTCONN=(\d),"([^"]{1,128})"(?:,"([^"]*)","([^"]*)")?', line)
        if m:
            if int(m.group(1)) not in CLIENTS or not self.opened or self.connecting or self.connected:
                return emu._err()
            self._connect(m.group(2), m.group(3), m.group(4))
            return emu._ok()
        m = re.fullmatch(r"AT\+QMTCONN\?", up)
        if m:
            return emu._ok(*(["+QMTCONN: 0,%d" % (3 if self.connected else 2 if self.connecting else 4)] if self.opened else []))
        m = re.fullmatch(r'AT\+QMTSUB=(\d),(\d{1,5}),("[^"]+",[0-2](?:,"[^"]+",[0-2])*)', line)
        if m:
            if not self._ready(m.group(1)) or not 0 <= int(m.group(2)) <= 65535:
                return emu._err()
            pairs = re.findall(r'"([^"]+)",([0-2])', m.group(3))
            res, mid = self.client.subscribe([(t, int(q)) for t, q in pairs])
            self.pending_sub[mid] = (int(m.group(2)), "sub")
            return emu._ok()
        m = re.fullmatch(r'AT\+QMTUNS=(\d),(\d{1,5}),("[^"]+"(?:,"[^"]+")*)', line)
        if m:
            if not self._ready(m.group(1)) or not 0 <= int(m.group(2)) <= 65535:
                return emu._err()
            res, mid = self.client.unsubscribe(re.findall(r'"([^"]+)"', m.group(3)))
            self.pending_sub[mid] = (int(m.group(2)), "uns")
            return emu._ok()
        m = re.fullmatch(r'AT\+QMTPUBEX=(\d),(\d{1,5}),([0-2]),([01]),"([^"]{1,256})",(\d{1,4})', line)
        if m:
            idx, msgid, qos, retain, topic, ln = int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)), m.group(5), int(m.group(6))
            if not self._ready(m.group(1)) or not 1 <= ln <= 1500 or msgid > 65535:
                return emu._err()
            if (qos == 0) != (msgid == 0):
                return emu._err()            # "msgid is 0 only when qos = 0"
            if self.inflight >= 5:
                return emu._err()            # the inflight window is 5
            if self.publish_error > 0:
                self.publish_error -= 1
                return emu._err()
            emu.data_mode = {"need": ln, "buf": b"", "done": lambda data, t: self._publish(msgid, qos, retain, topic, data, t)}
            emu._send(due, b"\r\n> " if self.prompt_space else b"\r\n>", raw=True)
            return None
        m = re.fullmatch(r"AT\+QMT(DISC|CLOSE)=(\d)", up)
        if m:
            if int(m.group(2)) not in CLIENTS:
                return emu._err()
            kind = m.group(1)
            if kind == "DISC" and not self.connected:
                return emu._err()
            if kind == "CLOSE" and not self.opened and not self.connected:
                return emu._err()
            self._close(kind, due)
            return emu._ok()
        return emu._err()

    def _ready(self, idx):
        return int(idx) in CLIENTS and self.connected and self.client is not None

    # QMTCFG: parameters are checked against the ranges of the note
    def _cfg(self, name, idx, rest, now, due):
        emu = self.emu
        if idx not in CLIENTS:
            return emu._err()
        args = [a.strip() for a in (rest or "").split(",")] if rest else []
        q = lambda v: "%s" % v
        if name in ("willex",):
            if self.opened or self.connected:
                return emu._err()
            if not args:
                return emu._ok('+QMTCFG: "willex",%s' % ("0" if not self.cfg["will"] else "1"))
            m = re.fullmatch(r'([01]),([0-2]),([01]),"([^"]{1,256})",(\d{1,3})', ",".join(args))
            if not m or not 1 <= int(m.group(5)) <= 256:
                return emu._err()
            if m.group(1) == "0":
                self.cfg["will"] = None
                return emu._ok()
            need = int(m.group(5))
            will = dict(qos=int(m.group(2)), retain=int(m.group(3)), topic=m.group(4))
            def done(data, t, will=will):
                will["payload"] = data
                self.cfg["will"] = will
                emu._send(t, "OK")
            emu.data_mode = {"need": need, "buf": b"", "done": done}
            emu._send(due, b"\r\n> " if self.prompt_space else b"\r\n>", raw=True)
            return None
        specs = {   # name: list of (regex for one value) in order, key
            "version": ([r"[34]"], "version"), "pdpcid": ([r"[1-7]"], "pdpcid"), "ssl": ([r"[01]", r"[0-5]"], "ssl"),
            "keepalive": ([r"\d{1,4}"], "keepalive"), "session": ([r"[01]"], "session"),
            "timeout": ([r"\d{1,2}", r"\d{1,2}", r"[01]"], "timeout"), "recv/mode": ([r"[01]", r"[01]"], "recv"),
            "qmtping": ([r"\d{1,2}"], "qmtping"), "send/mode": ([r"[01]"], "send_mode"), "dataformat": ([r"[01]", r"[01]"], "dataformat"),
            "view/mode": ([r"[01]"], "view_mode"), "edit/timeout": ([r"[01]", r"\d{1,3}"], "edit"),
        }
        if name == "will":
            if self.opened or self.connected:
                return emu._err()
            if not args:
                return emu._ok('+QMTCFG: "will",%d' % (1 if self.cfg["will"] else 0))
            if args[0] == "0" and len(args) == 1:
                self.cfg["will"] = None
                return emu._ok()
            m = re.fullmatch(r'1,([0-2]),([01]),"([^"]{1,256})","([^"]{0,256})"', ",".join(args))
            if not m:
                return emu._err()
            self.cfg["will"] = dict(qos=int(m.group(1)), retain=int(m.group(2)), topic=m.group(3), payload=m.group(4).encode())
            return emu._ok()
        if name not in specs:
            return emu._err()
        pats, key = specs[name]
        if not args:
            return emu._ok('+QMTCFG: "%s",%s' % (name, ",".join(str(x) for x in (self.cfg.get(key) if isinstance(self.cfg.get(key), tuple) else (self.cfg.get(key),)))))
        if self.opened or self.connected:
            return emu._err()
        if len(args) > len(pats) or (len(args) < len(pats) and name in ("timeout",)) or any(not re.fullmatch(p, a) for p, a in zip(pats, args)):
            return emu._err()
        vals = [int(a) for a in args]
        if name == "keepalive" and not 0 <= vals[0] <= 3600:
            return emu._err()
        if name == "timeout" and not (1 <= vals[0] <= 60 and 0 <= vals[1] <= 10):
            return emu._err()
        if name == "qmtping" and not 5 <= vals[0] <= 60:
            return emu._err()
        self.cfg[key] = tuple(vals) if len(vals) > 1 else vals[0]
        return emu._ok()

    # ------------------------------------------------------------------ network side (threads)
    def _target(self, host, port):
        return self.host_map.get(host, (host, port))

    def _open(self, host, port, gen):
        if self.open_result is not None:
            time.sleep(self.open_delay_ms / 1000)
            self._post("open", (self.open_result, host, port), gen)
            return
        if self.opened:
            self._post("open", (2, host, port), gen)          # MQTT identifier is occupied
            return
        h, p = self._target(host, port)
        try:
            s = socket.create_connection((h, p), timeout=10)
            s.close()
            res = 0
        except socket.gaierror:
            res = 4
        except OSError:
            res = 5
        time.sleep(self.open_delay_ms / 1000)
        self._post("open", (res, host, port), gen)

    def _connect(self, clientid, user, pw):
        self.connecting = True
        gen = self.gen
        proto = paho.MQTTv31 if self.cfg["version"] == 3 else paho.MQTTv311
        c = paho.Client(paho.CallbackAPIVersion.VERSION2, client_id=clientid, protocol=proto, reconnect_on_failure=False)
        if user:
            c.username_pw_set(user, pw)
        w = self.cfg["will"]
        if w:
            c.will_set(w["topic"], w["payload"], w["qos"], bool(w["retain"]))
        c.on_connect = lambda cl, ud, fl, rc, pr=None: self._post("conn", int(getattr(rc, "value", rc)), gen)
        c.on_disconnect = lambda cl, ud, *a: self._post("stat", 1, gen)
        c.on_subscribe = lambda cl, ud, mid, rcs, pr=None: self._post("sub", (mid, [int(getattr(r, "value", r)) for r in rcs]), gen)
        c.on_unsubscribe = lambda cl, ud, mid, rcs=None, pr=None: self._post("uns", mid, gen)
        c.on_publish = lambda cl, ud, mid, rc=None, pr=None: self._post("pub", mid, gen)
        c.on_message = lambda cl, ud, msg: self._post("msg", (msg.topic, bytes(msg.payload), msg.mid, msg.qos), gen)
        c.reconnect_delay_set(1, 1)
        host, port = self.opened
        h, p = self._target(host, port)
        self.client = c
        if self.connect_ret is not None:
            self._post("conn", self.connect_ret, gen)
            return
        try:
            c.connect_async(h, p, keepalive=max(self.cfg["keepalive"], 1))
            c.loop_start()
        except Exception:
            self._post("conn", -1, gen)

    def _publish(self, msgid, qos, retain, topic, data, now):
        self.emu._send(now, "OK")
        self.published.append((topic, data, qos, bool(retain)))
        info = self.client.publish(topic, data, qos, bool(retain))
        self.pending_pub[info.mid] = msgid
        self.inflight += 1

    def _close(self, kind, due):
        c, self.client = self.client, None
        was = self.connected
        self.connected = self.connecting = False
        self.opened = None
        self.gen += 1
        if c is not None:
            try:
                if kind == "DISC" and was:
                    c.disconnect()
                c.loop_stop()
                c.disconnect()
            except Exception:
                pass
        # the module reports the result after it is done: DISC and CLOSE are separate commands
        self.emu._send(due + 200, "+QMT%s: 0,0" % kind)

    def drop(self):
        """The TCP connection breaks without a DISCONNECT (a cut cable, a broker or router that resets): the broker publishes"""
        c = self.client
        if c is not None and getattr(c, "_sock", None) is not None:
            try:
                c._sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    # ------------------------------------------------------------------ events -> URCs (called from the emulator's tick)
    def tick(self, now):
        with self.lock:
            ev, self.events = self.events, []
        send = lambda text: self.emu._send(now, text)
        for kind, d, gen in ev:
            if gen != self.gen and kind not in ("open",):
                continue
            if kind == "open":
                if gen != self.gen:
                    continue
                res, host, port = d
                if res == 0:
                    self.opened = (host, port)
                send("+QMTOPEN: 0,%d" % res)
            elif kind == "conn":
                self.connecting = False
                if d == 0:
                    self.connected = True
                    send("+QMTCONN: 0,0,0")
                elif d < 0:
                    send("+QMTCONN: 0,2")
                else:
                    send("+QMTCONN: 0,0,%d" % d)
            elif kind == "sub":
                mid, granted = d
                if mid in self.pending_sub:
                    msgid, _ = self.pending_sub.pop(mid)
                    send("+QMTSUB: 0,%d,0,%s" % (msgid, ",".join(str(g) for g in granted)))
            elif kind == "uns":
                if d in self.pending_sub:
                    msgid, _ = self.pending_sub.pop(d)
                    send("+QMTUNS: 0,%d,0" % msgid)
            elif kind == "pub":
                if d in self.pending_pub:
                    msgid = self.pending_pub.pop(d)
                    self.inflight = max(0, self.inflight - 1)
                    send("+QMTPUBEX: 0,%d,0" % msgid)
            elif kind == "msg":
                topic, payload, mid, qos = d
                self.received.append((topic, payload))
                text = payload.decode(errors="replace")
                if self.cfg["recv"][1]:
                    send('+QMTRECV: 0,%d,"%s",%d,"%s"' % (mid if qos else 0, topic, len(payload), text))
                else:
                    send('+QMTRECV: 0,%d,"%s","%s"' % (mid if qos else 0, topic, text))
            elif kind == "stat":
                if self.connected or self.connecting:
                    self.connected = self.connecting = False
                    self.opened = None
                    self.pending_pub.clear()
                    self.inflight = 0
                    send("+QMTSTAT: 0,1")
