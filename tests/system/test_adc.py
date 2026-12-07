#!/usr/bin/env python3
import math
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from sim import ROOT, Sim  # noqa: E402

LOGDIR = os.path.join(ROOT, "build/logs/adc")
os.makedirs(LOGDIR, exist_ok=True)
transcript = open(os.path.join(LOGDIR, "adc.log"), "w")
results = []

V_CH, I_CH = (0, 1, 4), (5, 6, 7)               # ADC channel numbers (pin map)
DC = {"ai1": (8, 0.4, 1), "ai2": (9, 0.9, 1), "ai3": (10, 1.3, 1),
      "vbat": (11, 1.6, 2), "vin": (15, 2.1, 11)}   # name: (ADC channel, pin volts, scale)
V_SCALE, I_SCALE = 300.0, 50.0
NOISE = 0.003
H3, H5 = 0.10, 0.05

def check(name, ok, detail=""):
    results.append((name, ok))
    line = f"{'PASS' if ok else 'FAIL'}  {name}" + (f"  ({detail})" if detail else "")
    print(line)
    transcript.write(line + "\n")

def run(con, line, timeout=10):
    out = con.cmd(line, timeout=timeout)
    transcript.write(f"> {line}\n{out}\n")
    return out

def ac_commands(ch, rms_line, scale, freq, phase, h3=H3, h5=H5, bias=1.65):
    a1 = rms_line / scale * math.sqrt(2)
    cmds = [f"adc SetChannelSine {ch} {bias} {a1:.6f} {freq} {phase}"]
    if h3:
        cmds.append(f"adc AddChannelHarmonic {ch} 3 {h3 * a1:.6f} 20")
    if h5:
        cmds.append(f"adc AddChannelHarmonic {ch} 5 {h5 * a1:.6f} 45")
    cmds.append(f"adc SetChannelNoise {ch} {NOISE}")
    return cmds

def true_rms(rms_line, scale, h3=H3, h5=H5):
    pin = rms_line / scale
    return math.sqrt(pin * pin * (1 + h3 * h3 + h5 * h5) + NOISE * NOISE) * scale

def scenario(freq, volts=(230, 228, 232), amps=(10, 9.5, 10.5)):
    cmds = []
    for p in range(3):
        cmds += ac_commands(V_CH[p], volts[p], V_SCALE, freq, -120 * p)
        cmds += ac_commands(I_CH[p], amps[p], I_SCALE, freq, -120 * p - 30)
    for ch, v, _ in DC.values():
        cmds += [f"adc SetChannelVoltage {ch} {v}", f"adc SetChannelNoise {ch} {NOISE}"]
    return cmds

def parse_meter(out):
    m = {}
    for name, val, unit, raw in re.findall(r"^(\w+)\s+(-?[\d.]+) ([VA])\s+(-?[\d.]+) [VA]", out, re.M):
        m[name] = float(val)
        m[name + ".raw"] = float(raw)
    w = re.search(r"window\s+#(\d+): (\d+) cycles, (\d+) scans, (\d+) synced, sync (\S+)\s*, freq (\S+) Hz", out)
    a = re.search(r"rate (\d+) Hz, vdda (\d+) mV, dma irqs (\d+), errors (\d+)", out)
    if w:
        m.update(seq=int(w.group(1)), cycles=int(w.group(2)), n=int(w.group(3)), synced=int(w.group(4)),
                 sync=w.group(5), freq=None if w.group(6) == "-" else float(w.group(6)))
    if a:
        m.update(rate=int(a.group(1)), vdda=int(a.group(2)), irqs=int(a.group(3)), errors=int(a.group(4)))
    return m

def settle(con, windows=3, timeout=30):
    """Waits until `windows` new 10-cycle windows have been published; returns the last reading."""
    start = parse_meter(run(con, "meter")).get("seq", 0)
    end = time.time() + timeout
    while time.time() < end:
        time.sleep(0.5)
        m = parse_meter(run(con, "meter"))
        if m.get("seq", 0) >= start + windows:
            return m
    raise TimeoutError("no new meter windows")

def check_values(m, volts, amps, label, tol=0.01):
    worst, where = 0.0, ""
    for p, name in enumerate(("va", "vb", "vc")):
        if volts[p]:
            e = abs(m[name] - true_rms(volts[p], V_SCALE)) / true_rms(volts[p], V_SCALE)
            if e > worst:
                worst, where = e, name
    for p, name in enumerate(("ia", "ib", "ic")):
        if amps[p]:
            e = abs(m[name] - true_rms(amps[p], I_SCALE)) / true_rms(amps[p], I_SCALE)
            if e > worst:
                worst, where = e, name
    check(f"{label}: V/I RMS within 1 %", worst < tol, f"worst {worst * 100:.3f} % on {where}")
    worst, where = 0.0, ""
    for name, (_, v, scale) in DC.items():
        e = abs(m[name] - v * scale) / (v * scale)
        if e > worst:
            worst, where = e, name
    check(f"{label}: DC channels within 1 %", worst < tol, f"worst {worst * 100:.3f} % on {where}")

def div_round(num, den):
    q = (abs(num) + abs(den) // 2) // abs(den)
    return q if (num >= 0) == (den > 0) else -q

def monitor_value(sim, cmd):
    out = sim.monitor(cmd, 0.6)
    v = re.findall(r"^\s*(0x[0-9A-Fa-f]+|\d+)\s*$", out, re.M)
    return int(v[-1], 0)

MODE = [] if os.environ.get("O4_BATCH", "1") == "1" else ["adc BatchScans false"]
with Sim("renode/gateway.resc", os.path.join(LOGDIR, "renode.log"), before_start=MODE + scenario(50)) as sim:
    con = sim.uart(34567)
    m, text = con.expect(r"sampling (\d+) channels at (\d+) Hz[^\r\n]*\r\n", 20)
    transcript.write(text + "\n")
    check("boot: ADC sampling started", m.group(1) == "12" and m.group(2) == "2000", m.group(0).strip())
    con.expect(r"> ", 5)

    # 1. Pacing: TIM6 TRGO -> one 12-channel scan. Read both counters with the machine paused.
    time.sleep(3)
    sim.monitor("pause", 0.5)
    trgo = monitor_value(sim, "timer6 TrgoCount")
    conv = monitor_value(sim, "adc ConversionCount")
    sim.monitor("start", 0.5)
    # The UG pulse in HAL_TIM_Base_Init comes before the ADC is armed: TRGO - 1 scans.
    check("12 conversions per TRGO pulse", abs(conv - 12 * (trgo - 1)) <= 12, f"TRGO {trgo}, conversions {conv}")

    # 2. Nominal 50 Hz with harmonics and noise.
    m = settle(con, 4)
    check("scan rate 2000 Hz (TIM6 2 kHz)", 1980 <= m["rate"] <= 2020, f"{m['rate']} Hz")
    check("10 cycles per window, all synced on L1", m["cycles"] == 10 and m["synced"] == 10 and m["sync"] == "L1",
          f"{m['cycles']} cycles, {m['synced']} synced, sync {m['sync']}")
    check("frequency 50 Hz", m["freq"] is not None and abs(m["freq"] - 50) < 0.05, f"{m['freq']} Hz")
    check("VDDA from VREFINT = 3300 mV", abs(m["vdda"] - 3300) <= 10, f"{m['vdda']} mV")
    check("no DMA/ADC errors", m["errors"] == 0 and m["irqs"] > 0, f"irqs {m['irqs']}, errors {m['errors']}")
    check_values(m, (230, 228, 232), (10, 9.5, 10.5), "50 Hz")
    c = parse_meter(run(con, "meter cycle"))
    worst = max(abs(c[n] - true_rms(v, V_SCALE)) / true_rms(v, V_SCALE) for n, v in zip(("va", "vb", "vc"), (230, 228, 232)))
    check("single-cycle window within 2 %", c["cycles"] == 1 and worst < 0.02, f"worst {worst * 100:.3f} %")

    # 3. Frequency 47.3 Hz.
    for cmd in scenario(47.3):
        sim.monitor(cmd, 0.05)
    m = settle(con, 4)
    check("frequency 47.3 Hz", m["freq"] is not None and abs(m["freq"] - 47.3) < 0.05, f"{m['freq']} Hz")
    check_values(m, (230, 228, 232), (10, 9.5, 10.5), "47.3 Hz")

    # 4. VDDA 3.0 V: the codes change, the readings must not.
    sim.monitor("adc Vdda 3.0", 0.3)
    m = settle(con, 4)
    check("VDDA from VREFINT = 3000 mV", abs(m["vdda"] - 3000) <= 10, f"{m['vdda']} mV")
    check_values(m, (230, 228, 232), (10, 9.5, 10.5), "VDDA 3.0 V")
    sim.monitor("adc Vdda 3.3", 0.3)

    # 5. L1 lost.
    sim.monitor(f"adc SetChannelVoltage {V_CH[0]} 1.65", 0.3)
    m = settle(con, 4)
    check("L1 lost: va near zero", m["va"] < 2.0, f"va {m['va']} V")
    check("L1 lost: sync moves to L2", m["sync"] == "L2", f"sync {m['sync']}")
    check("L1 lost: frequency still measured", m["freq"] is not None and abs(m["freq"] - 47.3) < 0.05, f"{m['freq']} Hz")
    check_values(m, (0, 228, 232), (10, 9.5, 10.5), "L1 lost")

    for cmd in ac_commands(V_CH[0], 100, V_SCALE, 47.3, 0, 0, 0):
        sim.monitor(cmd, 0.05)
    settle(con, 3)
    out = run(con, "cal va 1 101.5")
    p1 = re.search(r"reads (-?[\d.]+) V uncalibrated", out)
    for cmd in ac_commands(V_CH[0], 250, V_SCALE, 47.3, 0, 0, 0):
        sim.monitor(cmd, 0.05)
    settle(con, 3)
    out = run(con, "cal va 2 253.0")
    p2 = re.search(r"reads (-?[\d.]+) V uncalibrated", out)
    res = re.search(r"ok: va gain (\d+) ppm, offset (-?[\d.]+) V", out)
    ok = bool(p1 and p2 and res)
    check("cal va: two points taken", ok, out.strip().replace("\r\n", " | "))
    if ok:
        r1, r2 = round(float(p1.group(1)) * 1000), round(float(p2.group(1)) * 1000)
        t1, t2 = 101500, 253000
        g = div_round((t2 - t1) * 1000000, r2 - r1)
        o = t1 - div_round(r1 * g, 1000000)
        fg, fo = int(res.group(1)), round(float(res.group(2)) * 1000)
        check("cal va: gain/offset = hand formula", fg == g and fo == o,
              f"firmware {fg} ppm {fo} mV, expected {g} ppm {o} mV (r1 {r1}, r2 {r2})")
    m = settle(con, 3)
    check("cal va: calibrated reading = 253.0 V reference", abs(m["va"] - 253.0) / 253.0 < 0.005, f"va {m['va']} V")
    check("cal va: other channels untouched", m["vb"] == m["vb.raw"], f"vb {m['vb']} raw {m['vb.raw']}")
    out = run(con, "config save", timeout=15)
    check("config save", "saved" in out.lower() or "ok" in out.lower(), out.strip())
    before = re.search(r"^va\s+(\d+)\s+(-?[\d.]+)", run(con, "cal"), re.M)
    con.buf = ""
    con.send("reboot\r")
    con.expect(r"sampling 12 channels", 20)
    con.expect(r"> ", 5)
    after = re.search(r"^va\s+(\d+)\s+(-?[\d.]+)", run(con, "cal"), re.M)
    check("calibration survives a reboot", before and after and before.groups() == after.groups(),
          f"{before.groups() if before else None} -> {after.groups() if after else None}")

    # Every console byte (log lines included) went through run()/expect() into the transcript.
    transcript.flush()
    seen = open(os.path.join(LOGDIR, "adc.log")).read() + con.buf
    check("no scan-rate warning on the console", re.search(r"W adc: scan rate", seen) is None)

failed = [n for n, ok in results if not ok]
summary = f"\n{len(results) - len(failed)}/{len(results)} checks passed"
print(summary)
transcript.write(summary + "\n")
sys.exit(1 if failed else 0)
