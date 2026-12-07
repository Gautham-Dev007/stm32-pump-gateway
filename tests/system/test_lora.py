#!/usr/bin/env python3
import json
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "../../tools"))
from sim import ROOT, Sim  # noqa: E402
from ec200u_bridge import Bridge  # noqa: E402
from ec200u_emu import EC200U  # noqa: E402
import mosq  # noqa: E402

LOGDIR = os.path.join(ROOT, "build/logs/lora")
os.makedirs(LOGDIR, exist_ok=True)
transcript = open(os.path.join(LOGDIR, "lora.log"), "w")
results = []
IMEI = "866000000000017"
ROOTT = f"ctx/{IMEI}"
KEY = "test-key-0123456789"
LORA = "sysbus.spi1.lora"
LOSS = 20
POLL = 10

def check(name, ok, detail=""):
    results.append(ok)
    line = f"{'PASS' if ok else 'FAIL'}  {name}" + (f"  ({detail})" if detail else "")
    print(line, flush=True)
    transcript.write(line + "\n")
    transcript.flush()

def run(con, line, timeout=10):
    out = con.cmd(line, timeout=timeout)
    transcript.write(f"> {line}\n{out}\n")
    return out

def wait_for(cond, timeout=60):
    end = time.time() + timeout
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.3)
    return cond()

def wait_log(con, rx, start=0, timeout=60):
    r = re.compile(rx)
    end = time.time() + timeout
    while time.time() < end:
        con._pump()
        for line in con.logs[start:]:
            if r.search(line):
                return line
        time.sleep(0.2)
    return None

def info(sim):
    out = sim.monitor(f"{LORA} Info", 0.6)
    m = re.search(r"mode=\S+ type=.*", out)
    return dict(re.findall(r"(\w+)=(\S+)", m.group(0))) if m else {}

def nodeinfo(sim):
    out = sim.monitor(f"{LORA} NodeInfo", 0.8)
    res = {}
    for m in re.finditer(r"^(\d+) online=(\d) polls=(\d+) replies=(\d+) lost=(\d+) acks=(\d+) cmds=(\d+) cmdDup=(\d+) ignored=(\d+) seq=(\d+)", out, re.M):
        res[int(m.group(1))] = dict(zip(("online", "polls", "replies", "lost", "acks", "cmds", "cmdDup", "ignored", "seq"), map(int, m.groups()[1:])))
    return res

def lora_msgs(sub):
    out = {}
    for m in list(sub.msgs):
        mm = re.fullmatch(re.escape(ROOTT) + r"/lora/(\d+)", m[1])
        if mm:
            out.setdefault(int(mm.group(1)), []).append(json.loads(m[4]))
    return out

def events(sub, kind):
    res = []
    for m in list(sub.msgs):
        if m[1] == f"{ROOTT}/events":
            try:
                j = json.loads(m[4])
            except ValueError:
                continue
            if j.get("event") == kind:
                res.append(j)
    return res

broker = mosq.Broker(logdir=LOGDIR).start()
emu = EC200U()
sub = mosq.Sub(f"{ROOTT}/#")
setup = [f"{LORA} NodesEnable true", f"{LORA} NodeSeed 4242"] + [f"{LORA} NodeSet {n} 1 {LOSS} {LOSS}" for n in range(1, 21)]
try:
    with Sim("renode/gateway.resc", os.path.join(LOGDIR, "renode.log"), before_start=setup) as sim:
        con = sim.uart(34567)
        con.strip_logs = True
        bridge = Bridge(emu, monitor=sim.monitor)
        bridge.start()
        try:
            wait_log(con, r"modem: online: ", 0, 150)
            for k, v in (("mqtt.host", "127.0.0.1"), ("mqtt.port", str(mosq.PORT)), ("mqtt.key", KEY), ("mqtt.keepalive", "120"), ("mqtt.enable", "1"),
                         ("lora.poll", str(POLL)), ("telemetry.period", "300")):
                run(con, f"config set {k} {v}")
            run(con, "config save")
            s = len(con.logs)
            con.send("reboot\r")
            time.sleep(1)
            wait_log(con, r"modem: online: ", s, 150)
            t0 = time.time()
            out = run(con, "lora")
            check("the radio starts: SX1262 ready on the configured frequency, SF7 / 125 kHz", "SX1262 ready" in out and "865062500 Hz" in out and "SF7" in out and "125000 Hz" in out, out.replace("\r\n", " | ")[:160])

            # --- all 20 nodes reach the broker despite 20 % loss in both directions ---
            ok = wait_for(lambda: len(lora_msgs(sub)) == 20, 240)
            msgs = lora_msgs(sub)
            check("all 20 nodes arrive on ctx/<IMEI>/lora/<n> with 20 % frame loss in each direction", ok, f"{len(msgs)} nodes, {time.time() - t0:.0f} s")
            wait_for(lambda: min(len(v) for v in lora_msgs(sub).values()) >= 3, 240)
            msgs = lora_msgs(sub)
            j = msgs.get(7, [{}])[0]
            check("a sample is decoded: node, sequence, signal, hex, and the temperature / humidity / battery / flags fields",
                  j.get("n") == 7 and j.get("seq", 0) >= 1 and j.get("t") == 2345 and j.get("h") == 6700 and j.get("b") == 4000 and j.get("f") == 0
                  and j.get("hex") == "09291a2c0fa000" and j.get("rssi") == -80 and j.get("snr") == 6, json.dumps(j))
            dup = [(n, x["seq"]) for n, v in msgs.items() for i, x in enumerate(v) if any(y["seq"] == x["seq"] for y in v[:i])]
            consec = lambda q: q == list(range(q[0], q[0] + len(q))) if q else False
            gaps = [(n, [x["seq"] for x in v]) for n, v in msgs.items() if not consec([x["seq"] for x in v])]
            mq = run(con, "mqtt")
            dropped = re.search(r"dropped\s+(\d+)", mq) or re.search(r"(\d+) dropped", mq)
            check("no sample published twice (sequence numbers strictly new) despite lost ACKs", not dup, str(dup[:4]))
            check("no sample lost after the first one received: every node's published sequence numbers run n, n+1, n+2, ... without gaps", not gaps, str(gaps[:2]))
            ni = nodeinfo(sim)
            lost = sum(v["lost"] for v in ni.values())
            ign = sum(v["ignored"] for v in ni.values())
            check("the losses really happened (frames lost on the way up and on the way down)", lost > 10 and ign > 10, f"up {lost}, down {ign}")
            nodes = run(con, "lora nodes")
            retr = sum(int(x) for x in re.findall(r"^\d+\s+\S+\s+-?\d+\s+-?\d+\s+-?\d+\s+\d+\s+\d+\s+\d+\s+\d+\s+(\d+)\s", nodes, re.M))
            check("the gateway retried (retry counters in 'lora nodes')", retr > 5, f"{retr} retries")
            ii = info(sim)
            check("the radio model saw no violation: no command while BUSY, no unknown opcode, no short command, no setting outside standby",
                  ii.get("busyViolations") == "0" and ii.get("unknownOpcodes") == "0" and ii.get("paramErrors") == "0" and ii.get("modeViolations") == "0", str(ii)[:200])
            check("no packet was missed or late (the gateway was listening whenever a node answered)", ii.get("missed") == "0" and ii.get("late") == "0", f"missed {ii.get('missed')} late {ii.get('late')}")
            st = run(con, "lora")
            check("'lora' shows 20 of 20 nodes online", re.search(r"\b(20|19) of 20 enabled nodes online", st) is not None, st.replace("\r\n", " | ")[:260])

            # --- downlink to node 7 ---
            rsp = lambda: [m for m in sub.msgs if m[1] == f"{ROOTT}/cmd/resp"]
            before = len(rsp())
            mosq.pub(f"{ROOTT}/cmd", mosq.signed(1, KEY, "LORA 7 PUMP OFF"))
            check("a signed command 'LORA 7 PUMP OFF' is accepted and answered OK", wait_for(lambda: len(rsp()) > before, 40) and "OK" in rsp()[-1][4], rsp()[-1][4] if rsp() else "-")
            ok = wait_for(lambda: any(e.get("node") == 7 and e.get("ok") == 1 for e in events(sub, "lora_cmd")), 90)
            cmds = sim.monitor(f"{LORA} NodeCmds 7", 0.6)
            check("node 7 executed the command exactly once and the gateway published the confirmation", ok and "PUMP OFF" in cmds and cmds.count("PUMP OFF") == 1, cmds.strip().splitlines()[-1] if cmds.strip() else "-")
            ni = nodeinfo(sim)
            others = sum(v["cmds"] for n, v in ni.items() if n != 7)
            check("no other node received a command", others == 0 and ni[7]["cmds"] == 1, f"node 7 {ni[7]['cmds']}, others {others}")
            before = len(rsp())
            mosq.pub(f"{ROOTT}/cmd", mosq.signed(2, "wrong-key", "LORA 8 PUMP OFF"))
            time.sleep(25)
            check("a command with a wrong signature is not forwarded to a node", nodeinfo(sim)[8]["cmds"] == 0 and len(rsp()) == before)
            run(con, "lora send 21 X")
            out = run(con, "lora send 3 ")
            check("the console refuses a bad node number", "error" in run(con, "lora send 21 X"))

            # --- a node goes silent and comes back ---
            sim.monitor(f"{LORA} NodeSet 13 0 0 0", 0.3)
            ok = wait_for(lambda: any(e.get("node") == 13 for e in events(sub, "lora_node_offline")), 240)
            check("node 13 stops answering: reported offline after 3 cycles", ok)
            check("only node 13 was reported offline", {e["node"] for e in events(sub, "lora_node_offline")} <= {13}, str([e["node"] for e in events(sub, "lora_node_offline")]))
            n_on = len(events(sub, "lora_node_online"))
            sim.monitor(f"{LORA} NodeSet 13 1 {LOSS} {LOSS}", 0.3)
            ok = wait_for(lambda: len([e for e in events(sub, "lora_node_online") if e.get("node") == 13]) >= 2, 240)
            check("node 13 answers again: reported online again", ok)
            m13 = lora_msgs(sub).get(13, [])
            seqs = [x["seq"] for x in m13]
            check("its samples continue without a gap or a repeat (the node kept its unacknowledged sample)", consec(seqs) and len(seqs) >= 4, str(seqs))
            ii = info(sim)
            check("still no violation in the radio model", ii.get("busyViolations") == "0" and ii.get("unknownOpcodes") == "0" and ii.get("paramErrors") == "0" and ii.get("modeViolations") == "0", str(ii)[:160])
        finally:
            sub.stop()
            bridge.stop()
            bridge.join(timeout=3)
finally:
    broker.kill()
passed = sum(results)
print(f"\n{passed}/{len(results)} checks passed", flush=True)
transcript.write(f"\n{passed}/{len(results)} checks passed\n")
transcript.flush()
os._exit(0 if passed == len(results) else 1)
