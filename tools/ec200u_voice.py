#!/usr/bin/env python3
"""Voice part of the EC200U emulator: an incoming call and what the module does with it."""
import re

class Voice:
    def __init__(self, emu):
        self.emu = emu
        self.dtmf_support = True
        self.dtmf_format = "char"
        self.ring_period_ms = 3000
        self.speech_ms_per_char = 60
        self.reset()

    def reset(self):
        self.clip = 0
        self.state = "idle"        # idle | ringing | active
        self.number = ""
        self.next_ring = None
        self.tone_det = 0
        self.speaking_until = None
        self.spoken = []           # (time, text) played to the far end
        self.hangups = 0           # AT+CHUP received
        self.answered = 0
        self.call_log = []

    # ---- controls for tests
    def incoming(self, number, now, withheld=False):
        if self.state != "idle":
            return False
        self.state, self.number, self.withheld = "ringing", number, withheld
        self.next_ring = now
        self.call_log.append((now, number))
        return True

    def dtmf(self, ch, now):
        """The far end presses a key. Reported only while a call is active and detection is on."""
        if self.state != "active" or not self.tone_det or not self.dtmf_support:
            return False
        code = f"{ord(ch)}" if self.dtmf_format == "ascii" else ch
        self.emu._send(now, f"+QTONEDET: {code}")
        return True

    def remote_hangup(self, now):
        if self.state == "idle":
            return
        self.state = "idle"
        self.tone_det = 0
        self.speaking_until = None
        self.next_ring = None
        self.emu._send(now, "NO CARRIER")

    # ---- module side
    def tick(self, now):
        if self.state == "ringing" and self.next_ring is not None and now >= self.next_ring:
            self.emu._send(now, "RING")
            if self.clip:
                if self.withheld:
                    self.emu._send(now, '+CLIP: "",128,,,"",1')
                else:
                    t = 145 if self.number.startswith("+") else 129
                    self.emu._send(now, f'+CLIP: "{self.number}",{t},,,"",0')
            self.next_ring = now + self.ring_period_ms
        if self.speaking_until is not None and now >= self.speaking_until:
            self.speaking_until = None
            self.emu._send(now, "+QWTTS: 0")

    def command(self, line, up, now, due):
        e = self.emu
        m = re.fullmatch(r"AT\+CLIP=([01])", up)
        if m:
            self.clip = int(m.group(1))
            return e._ok()
        if up == "AT+CLIP?":
            return e._ok(f"+CLIP: {self.clip},1")
        if up == "ATA":
            if self.state != "ringing":
                return ["NO CARRIER"], 0            # nothing to answer: the manual's "no connection" answer (no OK)
            self.state = "active"
            self.next_ring = None
            self.answered += 1
            return e._ok(delay=150)
        if up == "AT+CHUP":
            if self.state == "idle":
                return e._err()
            self.state = "idle"
            self.tone_det = 0
            self.speaking_until = None
            self.next_ring = None
            self.hangups += 1
            return e._ok()
        m = re.fullmatch(r"AT\+QTONEDET=([01])", up)
        if m:
            if not self.dtmf_support:
                return e._err()
            self.tone_det = int(m.group(1))
            return e._ok()
        m = re.fullmatch(r'AT\+QWTTS=(\d+),(\d+),(\d+)(?:,"(.*)")?', line, re.I)
        if m:
            ul, dl, mode, text = int(m.group(1)), int(m.group(2)), int(m.group(3)), m.group(4)
            if ul != 1 or dl != 0 or mode not in (0, 1, 2):
                return e._err()                      # the manual's ranges: <ulmute> 1, <dlmute> 0, <mode> 0-2
            if self.state != "active":
                return e._err()                      # QWTTS plays during a call
            if mode == 0:
                self.speaking_until = None
                return e._ok()
            if text is None or len(text.encode()) > 548:
                return e._err()
            self.spoken.append((now, text))
            self.speaking_until = due + 20 + self.speech_ms_per_char * len(text)
            return e._ok()
        return NotImplemented
