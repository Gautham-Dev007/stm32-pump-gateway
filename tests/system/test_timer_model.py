#!/usr/bin/env python3
"""Register-level check of renode/models/STM32G0_BasicTimer.cs and its TRGO -> ADC wiring."""
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
T6, ADC = 0x40001000, 0x40012400
results = []

def run(cmds):
    script = ["include @renode/g0b1_board.resc", "cpu IsHalted true"] + cmds + ["quit"]
    p = subprocess.run(["renode", "--disable-gui", "--plain", "--console", "-e", "; ".join(script)],
                       cwd=ROOT, capture_output=True, text=True, timeout=120)
    return p.stdout + p.stderr

def values(out):
    """Monitor results, in order: Renode prints each property / ReadDoubleWord value in hex."""
    return [int(x, 16) for x in re.findall(r"^(0x[0-9A-Fa-f]+)\s*$", out, re.M)]

def check(name, got, want):
    ok = got == want
    results.append(ok)
    print(f"{'PASS' if ok else 'FAIL'} {name}: got {got}, want {want}")

def w(addr, val):
    return f"sysbus WriteDoubleWord 0x{addr:08X} 0x{val:X}"

def r(addr):
    return f"sysbus ReadDoubleWord 0x{addr:08X}"

# 1. 2 kHz update / TRGO rate and ADC conversions paced by TRGO.
adc_setup = [w(ADC + 0x08, 1 << 28),          # ADVREGEN
             w(ADC + 0x08, (1 << 28) | 1),    # ADEN
             w(ADC + 0x0C, (1 << 10) | (5 << 6)),  # CFGR1: EXTEN rising, EXTSEL 5
             w(ADC + 0x28, 1),                # CHSELR: channel 0
             w(ADC + 0x08, (1 << 28) | 1 | (1 << 2))]  # ADSTART
tim_setup = [w(T6 + 0x28, 0), w(T6 + 0x2C, 31999), w(T6 + 0x04, 2 << 4),  # PSC, ARR, MMS=update
             w(T6 + 0x14, 1),                 # UG -> one TRGO (ADC not started yet)
             w(T6 + 0x10, 0)]                 # clear UIF set by UG
out = run(tim_setup + adc_setup + [w(T6 + 0x00, 1), 'emulation RunFor "1.0001"',
                                   "timer6 TrgoCount", "timer6 UpdateCount", "adc ConversionCount",
                                   r(T6 + 0x10)])
tr, up, conv, sr = values(out)
check("TRGO pulses in 1 s (UG + 2000 updates)", tr, 2001)
check("update events in 1 s", up, 2001)
check("ADC conversions in 1 s (one per TRGO after ADSTART)", conv, 2000)
check("SR.UIF set by the overflows", sr & 1, 1)

out = run(tim_setup + [w(T6 + 0x00, 1), w(T6 + 0x28, 1), 'emulation RunFor "1"', "timer6 UpdateCount"])
up, = values(out)
check("PSC change buffered until the next update", up, 1 + 1 + 999)

# 3. OPM: one update, then CEN clears.
out = run(tim_setup + [w(T6 + 0x00, 1 | (1 << 3)), 'emulation RunFor "0.01"', "timer6 UpdateCount", r(T6)])
up, cr1 = values(out)
check("one-pulse mode: one update", up, 2)
check("one-pulse mode: CEN cleared", cr1 & 1, 0)

# 4. URS = 1: UG does not set UIF; MMS = 000 (reset): UG still pulses TRGO.
out = run([w(T6 + 0x00, 1 << 2), w(T6 + 0x04, 0), w(T6 + 0x14, 1), r(T6 + 0x10), "timer6 TrgoCount"])
sr, tr = values(out)
check("URS=1: UG leaves UIF clear", sr & 1, 0)
check("MMS=000: UG pulses TRGO", tr, 1)

print(f"{sum(results)}/{len(results)} checks passed")
sys.exit(0 if all(results) else 1)
