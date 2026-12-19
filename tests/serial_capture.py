#!/usr/bin/env python3
"""Reset an ESP32 board over its serial adapter and print what it says.

  tests/serial_capture.py PORT SECONDS [--no-reset] [--until TEXT]

Needs pyserial (the ESP-IDF Python environment has it).
"""
import argparse
import sys
import time

import serial


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("seconds", type=float)
    ap.add_argument("--no-reset", action="store_true")
    ap.add_argument("--until", help="stop when this text has been seen")
    ap.add_argument("--baud", type=int, default=115200)
    a = ap.parse_args()

    s = serial.Serial()
    s.port, s.baudrate, s.timeout = a.port, a.baud, 0.1
    s.dtr = False          # keep GPIO0 high: normal boot
    s.rts = False
    s.open()
    if not a.no_reset:
        s.rts = True       # EN low
        time.sleep(0.1)
        s.reset_input_buffer()
        s.rts = False
    end = time.time() + a.seconds
    seen = b""
    while time.time() < end:
        d = s.read(4096)
        if d:
            sys.stdout.write(d.decode("utf-8", "replace"))
            sys.stdout.flush()
            seen = (seen + d)[-4096:]
            if a.until and a.until.encode() in seen:
                break
    s.close()


if __name__ == "__main__":
    main()
