#!/usr/bin/env python3
"""Interactive terminal for a simulated UART (Renode server socket), for demos."""
import os
import select
import socket
import sys
import termios
import time
import tty

port = int(sys.argv[1]) if len(sys.argv) > 1 else 34567
print(f"connecting to 127.0.0.1:{port} (start Renode first, ./tools/run_sim.sh) ...")
deadline = time.time() + 30
while True:
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=1)
        break
    except OSError:
        if time.time() > deadline:
            sys.exit("no connection: is Renode running with the gateway script?")
        time.sleep(0.5)
print("connected. Type 'help' and Enter. Ctrl-] to quit.\r")
fd = sys.stdin.fileno()
old = termios.tcgetattr(fd)
try:
    tty.setraw(fd)
    while True:
        r, _, _ = select.select([s, fd], [], [])
        if s in r:
            data = s.recv(4096)
            if not data:
                break
            os.write(sys.stdout.fileno(), data)
        if fd in r:
            ch = os.read(fd, 64)
            if b"\x1d" in ch:
                break
            s.sendall(ch)
finally:
    termios.tcsetattr(fd, termios.TCSADRAIN, old)
    print("\r\nconsole closed.")
