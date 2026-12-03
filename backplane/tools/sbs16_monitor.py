#!/usr/bin/env python3
"""SBS16 monitor: stands in for the simulator on TCP port 7201.

Shows what the SBS16 interface (firmware esp32_pdp1_sbs16_v1) sends:
HELLO on connect, STATE whenever an input changes, REQ for every
break request. Used to check the wiring before the simulator patch.

    python3 sbs16_monitor.py            # port 7201
    python3 sbs16_monitor.py 7201

The simulator must not run with the SBS16 patch at the same time
(same port).
"""
import socket
import sys
import time

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 7201


def state_bits(p):
    st = (p[1] & 0x3F) | ((p[2] & 0x3F) << 6) | ((p[3] & 0x0F) << 12)
    act = [ch for ch in range(16) if st & (1 << ch)]
    if not act:
        return "no input active"
    return "active: " + ", ".join(f"input {c + 1} (ch {c:02o})" for c in act)


def serve(conn, addr):
    print(f"{time.strftime('%H:%M:%S')} connected: {addr[0]}")
    buf = b""
    count = 0
    while True:
        data = conn.recv(256)
        if not data:
            print("connection closed")
            return
        buf += data
        while len(buf) >= 8:
            p, buf = buf[:8], buf[8:]
            t = time.strftime("%H:%M:%S")
            if p[0] == 0x01:
                print(f"{t} HELLO  firmware v{p[1]}")
            elif p[0] == 0x02:
                count += 1
                print(f"{t} REQ    channel {p[1]:2d} (octal {p[1]:02o}) "
                      f"= input {p[1] + 1:2d}   #{p[2]:2d}  total {count}")
            elif p[0] == 0x03:
                print(f"{t} STATE  {state_bits(p)}")
            else:
                print(f"{t} ?      {p.hex(' ')}")


def main():
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("", PORT))
    srv.listen(1)
    print(f"SBS16 monitor waiting on port {PORT} (Ctrl-C to quit)")
    while True:
        conn, addr = srv.accept()
        with conn:
            try:
                serve(conn, addr)
            except ConnectionResetError:
                print("connection reset")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print()
