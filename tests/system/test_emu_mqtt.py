#!/usr/bin/env python3
"""The emulator's MQTT side against a real broker (no firmware): the AT dialogue of the Quectel MQTT note, driven by hand,"""
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "../../tools"))
from ec200u_emu import EC200U  # noqa: E402
import mosq  # noqa: E402

results = []

def check(name, ok, detail=""):
    results.append(ok)
    print(("PASS  " if ok else "FAIL  ") + name + (f"  ({detail})" if detail else ""), flush=True)

class Drv:
    def __init__(self, emu):
        self.emu = emu
        self.t = 100000
        self.rx = b""

    def send(self, s):
        self.emu.feed(s if isinstance(s, bytes) else s.encode(), self.t)

    def wait(self, ms, until=None):
        end = self.t + ms
        while self.t < end:
            self.t += 20
            time.sleep(0.02)
            self.rx += self.emu.poll(self.t)
            if until and until in self.rx.decode(errors="replace"):
                return True
        return until is None

    def at(self, cmd, until="OK", ms=3000):
        self.rx = b""
        self.send(cmd + "\r")
        self.wait(ms, until)
        return self.rx.decode(errors="replace")

b = mosq.Broker().start()
sub = mosq.Sub("ctx/#")
emu = EC200U()
emu.on = True
emu.echo = False
d = Drv(emu)
for c in ('AT+QMTCFG="version",0,4', 'AT+QMTCFG="pdpcid",0,1', 'AT+QMTCFG="ssl",0,0', 'AT+QMTCFG="keepalive",0,60', 'AT+QMTCFG="session",0,1',
          'AT+QMTCFG="timeout",0,5,3,0', 'AT+QMTCFG="recv/mode",0,0,1', 'AT+QMTCFG="send/mode",0,0', 'AT+QMTCFG="dataformat",0,0,0'):
    r = d.at(c)
    check(c, "OK" in r and "ERROR" not in r, r.strip())
check("a parameter outside the note's range is refused (version 5, keepalive 4000)",
      "ERROR" in d.at('AT+QMTCFG="version",0,5', "ERROR") and "ERROR" in d.at('AT+QMTCFG="keepalive",0,4000', "ERROR"))
r = d.at('AT+QMTCFG="willex",0,1,1,1,"ctx/T/status",19', ">", 2000)
check("willex answers with the prompt", r.strip().endswith(">"), repr(r))
d.rx = b""
d.send('{"state":"offline"}')
d.wait(2000, "OK")
check("willex takes exactly <will_len> bytes and then answers OK", "OK" in d.rx.decode())
check("publish before open is refused", "ERROR" in d.at('AT+QMTPUBEX=0,1,1,0,"ctx/T/x",2', "ERROR"))
r = d.at('AT+QMTOPEN=0,"127.0.0.1",%d' % b.port, "+QMTOPEN:", 5000)
check("QMTOPEN: OK first, then +QMTOPEN: 0,0", r.index("OK") < r.index("+QMTOPEN: 0,0"), r.strip().replace("\r\n", " | "))
check("QMTCFG is refused while the connection is open", "ERROR" in d.at('AT+QMTCFG="keepalive",0,30', "ERROR"))
r = d.at('AT+QMTCONN=0,"ctx-T"', "+QMTCONN:", 5000)
check("QMTCONN: OK, then +QMTCONN: 0,0,0", "+QMTCONN: 0,0,0" in r and r.index("OK") < r.index("+QMTCONN"), r.strip().replace("\r\n", " | "))
r = d.at('AT+QMTSUB=0,1,"ctx/T/cmd",1', "+QMTSUB:", 5000)
check("QMTSUB answers +QMTSUB: 0,1,0,1 (granted QoS 1)", "+QMTSUB: 0,1,0,1" in r, r.strip().replace("\r\n", " | "))
check("QoS 1 with msgid 0 is refused", "ERROR" in d.at('AT+QMTPUBEX=0,0,1,0,"ctx/T/x",2', "ERROR"))
check("QoS 0 with a non-zero msgid is refused", "ERROR" in d.at('AT+QMTPUBEX=0,3,0,0,"ctx/T/x",2', "ERROR"))
r = d.at('AT+QMTPUBEX=0,5,1,0,"ctx/T/telemetry",11', ">", 2000)
d.rx = b""
d.send('{"v":415.2}')
d.wait(5000, "+QMTPUBEX:")
check("publish: prompt, data, OK, then +QMTPUBEX: 0,5,0", "OK" in d.rx.decode() and "+QMTPUBEX: 0,5,0" in d.rx.decode(), d.rx.decode().strip().replace("\r\n", " | "))
got = sub.wait_for(lambda m: m[1] == "ctx/T/telemetry")
check("mosquitto_sub, an independent client, received exactly that payload", bool(got) and got[0][4] == '{"v":415.2}' and got[0][3] == 1, str(got))
mosq.pub("ctx/T/cmd", "1 aa START")
d.wait(3000, "+QMTRECV:")
check("a message from the broker arrives as +QMTRECV with its length", '+QMTRECV: 0,' in d.rx.decode() and ',"ctx/T/cmd",10,"1 aa START"' in d.rx.decode(), d.rx.decode().strip().replace("\r\n", " | "))
retained = sub.wait_for(lambda m: m[1] == "ctx/T/status")
b.kill()
d.rx = b""
d.wait(6000, "+QMTSTAT:")
check("the broker dies: +QMTSTAT: 0,1 and the client is closed", "+QMTSTAT: 0,1" in d.rx.decode(), d.rx.decode().strip())
check("QMTPUBEX after the loss is refused", "ERROR" in d.at('AT+QMTPUBEX=0,6,1,0,"ctx/T/x",2', "ERROR"))
b.start()
sub2 = mosq.Sub("ctx/#")
r = d.at('AT+QMTOPEN=0,"127.0.0.1",%d' % b.port, "+QMTOPEN:", 5000)
r2 = d.at('AT+QMTCONN=0,"ctx-T"', "+QMTCONN:", 5000)
check("after the broker is back, open and connect work again", "+QMTOPEN: 0,0" in r and "+QMTCONN: 0,0,0" in r2)
r = d.at('AT+QMTOPEN=0,"127.0.0.1",%d' % b.port, "+QMTOPEN:", 5000)
check("opening a client that is open again: +QMTOPEN: 0,2 (identifier occupied)", "+QMTOPEN: 0,2" in r, r.strip().replace("\r\n", " | "))
d.at("AT+QMTDISC=0", "+QMTDISC:", 5000)
d.at("AT+QMTCLOSE=0", "+QMTCLOSE:", 5000)
r = d.at('AT+QMTOPEN=0,"127.0.0.1",1', "+QMTOPEN:", 5000)
check("QMTOPEN to a port nobody listens on: +QMTOPEN: 0,5 (network connection error)", "+QMTOPEN: 0,5" in r, r.strip().replace("\r\n", " | "))
r = d.at('AT+QMTCLOSE=0', "ERROR", 2000)
check("QMTCLOSE with nothing open: ERROR", "ERROR" in r)
r = d.at('AT+QMTOPEN=0,"no-such-host.invalid",1883', "+QMTOPEN:", 20000)
check("QMTOPEN to a name that does not resolve: +QMTOPEN: 0,4 (domain name)", "+QMTOPEN: 0,4" in r, r.strip().replace("\r\n", " | "))
sub.stop(); sub2.stop(); b.kill()
print(f"\n{sum(results)}/{len(results)} checks passed", flush=True)
os._exit(0 if all(results) else 1)
