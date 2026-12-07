#!/usr/bin/env python3
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from sim import ROOT, Sim  # noqa: E402

GPIOC_ODR = 0x50000814
APP_VERSION = re.search(r'#define APP_VERSION "([^"]+)"',
                        open(os.path.join(ROOT, "cubemx/gateway/App/app.h")).read()).group(1)
LED_PWR, LED_NET, LED_FAULT = 2, 3, 6   # PC2, PC3, PC6
results = []
os.makedirs(os.path.join(ROOT, "build/logs/console"), exist_ok=True)
transcript = open(os.path.join(ROOT, "build/logs/console/console.log"), "w")

def check(name, ok, detail=""):
    results.append((name, ok))
    line = f"{'PASS' if ok else 'FAIL'}  {name}" + (f"  ({detail})" if detail else "")
    print(line)
    transcript.write(line + "\n")

def run(con, line):
    out = con.cmd(line)
    transcript.write(f"> {line}\n{out}\n")
    return out

def sample_bit(sim, bit, n=12, gap=0.12):
    time.sleep(0.2)  # let the 50 ms LED task apply a just-changed pattern
    vals = []
    for _ in range(n):
        vals.append((sim.read32(GPIOC_ODR) >> bit) & 1)
        time.sleep(gap)
    return vals

with Sim("renode/gateway.resc", os.path.join(ROOT, "build/logs/console/renode.log")) as sim:
    con = sim.uart(34567)
    t_boot = time.time()
    m, text = con.expect(r"boot, reset cause: ([^,]+), sysclk (\d+) Hz", 20)
    transcript.write(text + "\n")
    check("boot banner", True, m.group(0))
    check("sysclk 64 MHz", m.group(2) == "64000000", m.group(2))
    con.expect(r"> ", 5)

    out = run(con, "help")
    names = ["help", "version", "status", "tasks", "rtc", "led", "log", "reboot", "wdtest"]
    check("help lists all commands", all(re.search(rf"^\s+{n}\b", out, re.M) for n in names))

    out = run(con, "version")
    check("version", APP_VERSION in out, out.strip())

    def uptime():
        return float(re.search(r"uptime\s+([\d.]+) s", con.cmd("status")).group(1))
    end = time.time() + 30
    u0, t0, steady = uptime(), time.time(), 0
    while time.time() < end and steady < 2:
        time.sleep(1.0)
        u, t = uptime(), time.time()
        steady = steady + 1 if abs((u - u0) - (t - t0)) < 0.05 * (t - t0) else 0
        u0, t0 = u, t
    w1 = time.time()
    out1 = run(con, "status")
    time.sleep(1.5)
    w2 = time.time()
    out2 = run(con, "status")
    up = [float(re.search(r"uptime\s+([\d.]+) s", o).group(1)) for o in (out1, out2)]
    check("status: uptime tracks wall time", abs((up[1] - up[0]) - (w2 - w1)) < 0.3,
          f"uptime +{up[1] - up[0]:.3f} s, wall +{w2 - w1:.3f} s")
    check("status: sysclk", "64000000 Hz" in out1)
    check("status: per-UART statistics", all(p in out1 for p in ("debug", "modem", "rs485", "esp")))

    out = run(con, "tasks")
    check("tasks: console/leds/wdg listed", all(t in out for t in ("console", "leds", "wdg")))

    out = run(con, "rtc set 2026-12-05 12:00:00")
    check("rtc set", "ok" in out, out.strip())
    time.sleep(3.0)
    out = run(con, "rtc")
    m = re.search(r"2026-12-05 12:00:(\d\d)", out)
    check("rtc advances ~3 s", m is not None and 2 <= int(m.group(1)) <= 5, out.strip())
    for bad in ("2026-02-30 00:00:00", "2026-13-01 00:00:00", "2026-12-05 24:00:00", "2026-12-05 1200"):
        out = run(con, f"rtc set {bad}")
        check(f"rtc rejects {bad}", "invalid" in out or "usage" in out, out.strip())

    vals = sample_bit(sim, LED_PWR, n=25, gap=0.08)
    check("LED_PWR heartbeat (mostly off, blips on)", 0 < sum(vals) < len(vals) // 2, "".join(map(str, vals)))
    run(con, "led net on")
    check("LED_NET on", all(sample_bit(sim, LED_NET, n=4)))
    run(con, "led net slow")
    v = sample_bit(sim, LED_NET, n=20, gap=0.1)
    check("LED_NET slow blink toggles", 0 < sum(v) < len(v), "".join(map(str, v)))
    run(con, "led net off")
    check("LED_NET off", not any(sample_bit(sim, LED_NET, n=4)))
    run(con, "led fault on")
    check("LED_FAULT on", all(sample_bit(sim, LED_FAULT, n=4)))
    out = run(con, "led fault blink")
    check("led rejects unknown pattern", "usage" in out, out.strip())

    out = run(con, "nosuch")
    check("unknown command", "unknown command 'nosuch'" in out)
    con.buf = ""
    con.send("verx\bsion\r")
    m, _ = con.expect(re.escape(APP_VERSION) + r"[\s\S]*?> ", 5)
    check("backspace editing", True)

    # The IWDG (~8 s) must be refreshed: no new boot banner for 12 s.
    extra = con.drain(12)
    check("watchdog refreshed (no reset in 12 s)", "boot, reset cause" not in extra)

    con.buf = ""
    con.send("wdtest\r")
    t0 = time.time()
    m, text = con.expect(r"boot, reset cause: ([^,]+),", 20)
    dt = time.time() - t0
    transcript.write(text + "\n")
    check("wdtest -> watchdog reset after ~8 s", 6.5 < dt < 11, f"{dt:.1f} s, reported cause: {m.group(1)}")
    con.expect(r"> ", 5)

    con.buf = ""
    con.send("reboot\r")
    m, text = con.expect(r"boot, reset cause: ([^,]+),", 10)
    transcript.write(text + "\n")
    check("reboot restarts the firmware", True, f"reported cause: {m.group(1)}")

failed = [n for n, ok in results if not ok]
print(f"\n{len(results) - len(failed)}/{len(results)} checks passed")
transcript.write(f"\n{len(results) - len(failed)}/{len(results)} checks passed\n")
sys.exit(1 if failed else 0)
