#!/usr/bin/env python3
import math
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from sim import ROOT, Sim  # noqa: E402

LOGDIR = os.path.join(ROOT, "build/logs/motor")
os.makedirs(LOGDIR, exist_ok=True)
transcript = open(os.path.join(LOGDIR, "motor.log"), "w")
results = []

V_CH, I_CH = (0, 1, 4), (5, 6, 7)
V_SCALE, I_SCALE = 300.0, 50.0
NOISE = 0.003
CT = "gpioPortB.contactors"

def check(name, ok, detail=""):
    results.append((name, ok))
    line = f"{'PASS' if ok else 'FAIL'}  {name}" + (f"  ({detail})" if detail else "")
    print(line, flush=True)
    transcript.write(line + "\n")
    transcript.flush()

def run(con, line, timeout=10):
    out = con.cmd(line, timeout=timeout)
    transcript.write(f"> {line}\n{out}\n")
    return out

def supply_cmds(vph=(240, 240, 240), freq=50):
    cmds = []
    for p in range(3):
        if vph[p]:
            a = vph[p] / V_SCALE * math.sqrt(2)
            cmds.append(f"adc SetChannelSine {V_CH[p]} 1.65 {a:.6f} {freq} {-120 * p}")
        else:
            cmds.append(f"adc SetChannelVoltage {V_CH[p]} 1.65")
        cmds.append(f"adc SetChannelNoise {V_CH[p]} {NOISE}")
    return cmds

def load_cmds(amps=(8, 8, 8), freq=50):
    cmds = []
    for p in range(3):
        a = amps[p] / I_SCALE * math.sqrt(2)
        cmds += [f"adc SetChannelSine {I_CH[p]} 1.65 {a:.6f} {freq} {-120 * p - 30}",
                 f"adc SetChannelNoise {I_CH[p]} {NOISE}"]
    return cmds

def apply(sim, cmds):
    for c in cmds:
        sim.monitor(c, 0.05)

def status(con):
    out = run(con, "motor")
    s = {}
    m = re.search(r"state\s+(\w+)", out)
    s["state"] = m.group(1) if m else None
    m = re.search(r"last trip\s+(.+?)\r?$", out, re.M)
    s["trip"] = m.group(1).strip() if m else None
    m = re.search(r"thermal\s+([\d.]+) %", out)
    s["thermal"] = float(m.group(1)) if m else None
    m = re.search(r"V L-L\s+([\d.]+) ([\d.]+) ([\d.]+) V", out)
    s["vll"] = [float(x) for x in m.groups()] if m else None
    m = re.search(r"^I\s+([\d.]+) ([\d.]+) ([\d.]+) A", out, re.M)
    s["i"] = [float(x) for x in m.groups()] if m else None
    m = re.search(r"relays\s+MAIN=(\d) STAR=(\d) DELTA=(\d)", out)
    s["relays"] = tuple(int(x) for x in m.groups()) if m else None
    return s

def wait_state(con, want, timeout=40):
    end = time.time() + timeout
    s = {}
    while time.time() < end:
        s = status(con)
        if s["state"] == want:
            return s
        time.sleep(0.3)
    return s

def history(sim):
    out = sim.monitor(f"{CT} History", 0.8)
    return [(float(t), n, int(v)) for t, n, v in re.findall(r"t=([\d.]+) (MAIN|STAR|DELTA)=(\d)", out)]

def overlap(sim):
    return "True" in sim.monitor(f"{CT} StarDeltaOverlap", 0.5)

def edges(h, name, value):
    return [t for t, n, v in h if n == name and v == value]

def cfg(con, *pairs):
    for k, v in pairs:
        out = run(con, f"config set {k} {v}")
        if f"{k} = " not in out:
            raise RuntimeError(f"config set {k} {v}: {out}")

def wait_boot(con, timeout=40):
    """Waits for the motor module's boot line (log lines are collected in con.logs)."""
    start = len(con.logs)
    end = time.time() + timeout
    rx = re.compile(r"motor: (DOL|star-delta) starter.*")
    while time.time() < end:
        con._pump()
        for line in con.logs[start:]:
            m = rx.search(line)
            if m:
                transcript.write("\n".join(con.logs[start:]) + "\n")
                time.sleep(0.5)
                con.drain(0.5)
                return m
    raise TimeoutError("no motor boot line")

EXPECTED_VLL = 240 * math.sqrt(3)
BEFORE = supply_cmds() + load_cmds() + [f"{CT} Enabled true"]

with Sim("renode/gateway.resc", os.path.join(LOGDIR, "renode.log"), before_start=BEFORE) as sim:
    con = sim.uart(34567)
    con.strip_logs = True
    m = wait_boot(con)
    check("boot: motor module up (DOL starter by default)", m.group(1) == "DOL", m.group(0).strip())
    run(con, "motor log clear")
    time.sleep(2)

    # 1. Idle: relays off, no current, line-to-line voltages from sample differences.
    s = status(con)
    check("idle after boot, relays off", s["state"] == "IDLE" and s["relays"] == (0, 0, 0), str(s["relays"]))
    worst = max(abs(v - EXPECTED_VLL) / EXPECTED_VLL for v in s["vll"]) if s["vll"] else 1
    check("V L-L = 415.7 V within 1 %", worst < 0.01, f"{s['vll']}")
    check("no current with the contactors open", s["i"] is not None and max(s["i"]) < 0.3, f"{s['i']}")
    out = run(con, "motor start")
    check("start refused: restart delay runs from boot", "restart delay" in out, out.strip())

    cfg(con, ("motor.restart", 0), ("motor.flc", 50), ("motor.class", 5))
    apply(sim, load_cmds((36, 36, 36)))
    sim.monitor(f"{CT} ClearHistory", 0.3)
    out = run(con, "motor start")
    check("DOL start accepted", out.strip() == "ok", out.strip())
    s = wait_state(con, "TRIPPED", 60)
    h = history(sim)
    on, off = edges(h, "MAIN", 1), edges(h, "MAIN", 0)
    t_trip = (off[0] - on[0]) / 1000 if on and off else -1
    want = 200 * math.log((7.2 / 1.05) ** 2 / ((7.2 / 1.05) ** 2 - 1))
    check("DOL: only MAIN switched", all(n == "MAIN" for _, n, _ in h), str(h))
    check("overload trip, cause overload", s["state"] == "TRIPPED" and s["trip"] == "overload", f"{s['state']} {s['trip']}")
    check("overload trip time 7.2 x FLC class 5 = 4.30 s (IEC curve), +-10 %",
          abs(t_trip - want) / want < 0.10, f"{t_trip:.2f} s (relay edges, virtual time), curve {want:.2f} s")
    out = run(con, "motor reset")
    check("reset refused while hot", "still hot" in out, out.strip())
    out = run(con, "motor log 5")
    check("event log: start then overload trip", re.search(r"start[\s\S]*trip\s+overload", out) is not None,
          out.strip().splitlines()[-1] if out.strip() else "")

    # 3. Reboot: event log persists in the EEPROM; the thermal image is RAM only.
    con.send("reboot\r")
    wait_boot(con)
    out = run(con, "motor log")
    check("event log survives a reboot", re.search(r"trip\s+overload", out) is not None, f"{len(out.splitlines()) - 1} records")
    s = status(con)
    check("after reboot: IDLE, thermal memory lost", s["state"] == "IDLE" and s["thermal"] < 1, f"thermal {s['thermal']} %")

    # 4. Star-delta, change-over 2 s.
    cfg(con, ("motor.restart", 0), ("motor.starter", 1), ("motor.sd_time", 2000))
    apply(sim, load_cmds((8, 8, 8)))
    time.sleep(1)
    sim.monitor(f"{CT} ClearHistory", 0.3)
    out = run(con, "motor start")
    s = wait_state(con, "RUNNING", 40)
    time.sleep(1)
    h = history(sim)
    transcript.write(f"star-delta history: {h}\n")
    m1, s1, s0, d1 = edges(h, "MAIN", 1), edges(h, "STAR", 1), edges(h, "STAR", 0), edges(h, "DELTA", 1)
    ok = m1 and s1 and s0 and d1
    check("star-delta: MAIN and STAR close together", ok and abs(m1[0] - s1[0]) < 1, str(h[:2]))
    t_star = s0[0] - s1[0] if ok else -1
    t_dead = d1[0] - s0[0] if ok else -1
    check("star stage = motor.sd_time 2000 ms (+0..10 ms, 10 ms task)", 2000 <= t_star <= 2010, f"{t_star:.1f} ms")
    check("dead time star off -> delta on = 100 ms (+0..10 ms)", 100 <= t_dead <= 110, f"{t_dead:.1f} ms")
    check("STAR and DELTA never closed together", not overlap(sim))
    check("RUNNING in delta", s["state"] == "RUNNING" and s["relays"] == (1, 0, 1), str(s["relays"]))

    # 5. Over-voltage (277 V phase = 480 V L-L > 457 V) for 2 s, then auto restart.
    cfg(con, ("motor.auto", 1), ("motor.restart", 3))
    sim.monitor(f"{CT} ClearHistory", 0.3)
    apply(sim, supply_cmds((277, 277, 277)))
    s = wait_state(con, "TRIPPED", 40)
    check("over-voltage trip", s["trip"] == "over-voltage", f"{s['state']} {s['trip']}")
    check("trip opened every contactor", s["relays"] == (0, 0, 0) and not overlap(sim), str(s["relays"]))
    time.sleep(2)
    s = status(con)
    check("no auto restart while the supply is still high", s["state"] == "TRIPPED", s["state"])
    sim.monitor(f"{CT} ClearHistory", 0.3)
    apply(sim, supply_cmds())
    s = wait_state(con, "RUNNING", 60)
    out = run(con, "motor log 3")
    check("auto restart after the supply returned (motor.auto = 1)", s["state"] == "RUNNING" and "auto start" in out,
          s["state"])

    # 6. Supply phase loss: L1 gone -> L1-L2 and L3-L1 collapse.
    cfg(con, ("motor.auto", 0), ("motor.starter", 0))
    apply(sim, supply_cmds((0, 240, 240)))
    s = wait_state(con, "TRIPPED", 40)
    check("phase loss trip", s["trip"] == "phase loss (supply)", f"{s['state']} {s['trip']}")
    apply(sim, supply_cmds())
    run(con, "motor reset")

    # 7. Dry run: 1 A < motor.dryrun 3 A for motor.dry_delay 2 s.
    cfg(con, ("motor.restart", 0), ("motor.flc", 100), ("motor.dry_delay", 2))
    time.sleep(1)
    run(con, "motor start")
    wait_state(con, "RUNNING", 40)
    apply(sim, load_cmds((1, 1, 1)))
    s = wait_state(con, "TRIPPED", 40)
    check("dry-run trip", s["trip"] == "dry run", f"{s['state']} {s['trip']}")
    run(con, "motor reset")
    apply(sim, load_cmds((8, 8, 8)))

    # 8. Welded contactor: current keeps flowing after a stop -> LOCKOUT.
    time.sleep(1)
    run(con, "motor start")
    wait_state(con, "RUNNING", 40)
    sim.monitor(f"{CT} Welded true", 0.3)
    run(con, "motor stop")
    s = wait_state(con, "LOCKOUT", 40)
    check("welded contactor -> LOCKOUT (contactor fault)", s["state"] == "LOCKOUT" and s["trip"] == "contactor fault",
          f"{s['state']} {s['trip']}")
    out = run(con, "motor start")
    check("start refused in lockout", "locked out" in out, out.strip())
    sim.monitor(f"{CT} Welded false", 0.3)
    time.sleep(1)
    out = run(con, "motor reset")
    check("reset clears the lockout", out.strip() == "ok" and status(con)["state"] == "IDLE", out.strip())

    # 9. The event log lists all of it, oldest first; clear.
    out = run(con, "motor log 30")
    check("event log has the trips in order", re.search(r"over-voltage[\s\S]*phase loss[\s\S]*dry run[\s\S]*contactor fault", out)
          is not None, f"{len(out.strip().splitlines()) - 1} records")
    run(con, "motor log clear")
    out = run(con, "motor log")
    check("motor log clear", "empty" in out, out.strip())

    transcript.write("\n--- log lines ---\n" + "\n".join(con.logs) + "\n")

passed = sum(1 for _, ok in results if ok)
print(f"\n{passed}/{len(results)} checks passed")
transcript.write(f"\n{passed}/{len(results)} checks passed\n")
sys.exit(0 if passed == len(results) else 1)
