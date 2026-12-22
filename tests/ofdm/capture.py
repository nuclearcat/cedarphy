#!/usr/bin/env python3
"""Run finite, isolated 6 Mb/s tests on the CedarPHY and ESP-SDR boards."""

import argparse
from contextlib import contextmanager
from pathlib import Path
import secrets
import time
import zlib

import numpy as np

MHZ = 2437
RATES = {40: 1, 80: 0}
MODES = {48: "SHORT", 120: "DOUBLE", 1400: "RUN"}
UNITY = 1_000_000
# Each tuple is (digital width, first term, second term, bypass).
BASE = (0, UNITY, UNITY, 0)
CASES = {
    "base": BASE,
    **{f"bb{i}": (i, UNITY, UNITY, 0) for i in range(4)},
    "ab50": (0, 500_000, 500_000, 0),
    "b50off": (0, UNITY, 500_000, 1),
    "amax": (0, 1_048_575, UNITY, 0),
    "bmax": (0, UNITY, 1_048_575, 0),
    "b999": (0, UNITY, 999_000, 0),
    **{f"a{i}": (0, 10_000 * i, UNITY, 0) for i in (90, 75, 50)},
    **{f"b{i}": (0, UNITY, 10_000 * i, 0) for i in (103, 102, 101, 99, 98, 97, 96, 95, 94, 90, 75, 50, 25)},
}


def send(port, command):
    port.write((command + "\n").encode("ascii"))


def expect(port, command, expected=b"OK"):
    send(port, command)
    reply = port.readline().strip()
    if reply != expected:
        raise RuntimeError(f"{command} returned {reply!r}")


def snapshot(port, rate, n, trigger=0):
    send(port, f"PULSE16 {trigger}" if trigger else f"CAP16 {n} {RATES[rate]}")
    header = port.readline().split()
    if len(header) != 4 or header[:2] != [b"DATA", str(n).encode()]:
        raise ValueError(f"Unexpected ESP-SDR header {header!r}")
    data = port.read(2 * n)
    if len(data) != 2 * n or zlib.crc32(data) != int(header[2], 16):
        raise ValueError("Short read or CRC mismatch")
    return np.frombuffer(data, dtype=np.uint8)


def tx_line(tx, prefix, deadline):
    while time.monotonic() < deadline:
        line = tx.readline().strip().decode("ascii", "replace")
        if line:
            print(line, flush=True)
            if not line.startswith("OFDM " + prefix + " "):
                raise RuntimeError(f"Expected OFDM {prefix}, got {line!r}")
            return line
    raise TimeoutError(f"No OFDM {prefix} reply")


def settings(line):
    fields = dict(item.split("=") for item in line.split()[2:])
    values = tuple(int(fields[k]) for k in ("bb", "a", "b", "bypass"))
    if ((int(fields["cfg"], 16) >> 2) & 3) != values[0]:
        raise ValueError("Inconsistent width readback")
    return values


@contextmanager
def radios(args):
    import serial

    def connect(name, baud, timeout):
        return serial.Serial(name, baud, timeout=timeout, write_timeout=1, exclusive=True)

    with connect(args.tx, 115200, .2) as tx, connect(args.rx, 2000000, 2) as rx:
        for port in tx, rx:
            port.dtr = port.rts = False
        time.sleep(1.5)  # UART bridges can reset either board on open.
        for port in tx, rx:
            port.reset_input_buffer()
        send(tx, "INFO")
        idle = tx_line(tx, "IDLE", time.monotonic() + 2)
        if settings(idle) != BASE:
            raise RuntimeError("Unexpected TX defaults")
        sync = f"SYNC {secrets.randbits(32)}"
        send(rx, sync)
        if not rx.readline().strip().endswith(sync.encode()):
            raise RuntimeError("No ESP-SDR sync")
        try:
            expect(rx, "INFO", b"ESP32SDR 6 burst 16380")
            if args.trigger:
                send(rx, "CAPS")
                if b"PULSE16" not in rx.readline().split():
                    raise RuntimeError("This receiver lacks PULSE16. Omit --trigger.")
            expect(rx, f"FREQ {MHZ}")
            expect(rx, f"BANDWIDTH {args.bandwidth}")
            expect(rx, f"GAIN MANUAL {args.gain}")
            yield tx, rx, idle
        finally:
            send(rx, "RELEASE")
            rx.readline()


def run(args, tx, rx, idle, case, number, on_sample=None):
    length = args.length
    n = 8192 if length == 1400 else 16320
    log, data = [], []
    quiet = case == "quiet"
    if not quiet:
        command = MODES[length]
        send(tx, f"{command} {case} {args.ms}")
        deadline = time.monotonic() + 2
        log.append(tx_line(tx, "SET", deadline))
        log.append(tx_line(tx, "BEGIN", deadline))
        if settings(log[0]) != CASES[case] or log[1] != f"OFDM BEGIN {case} {args.ms} length={length}":
            raise RuntimeError(f"Unexpected settings for {case}")
    # Allow for the last UART transfer. No assumption of gapless sampling.
    end = time.monotonic() + (1.6 if quiet else args.ms / 1000)
    margin = n / 60000 + (.1 if args.trigger else 0)
    while time.monotonic() < end - margin and not tx.in_waiting:
        data.append(snapshot(rx, args.rate, n, args.trigger))
        if on_sample is not None:
            on_sample(data[-1])
    if not quiet:
        for tag in ("END", "IDLE", "DONE"):
            log.append(tx_line(tx, tag, end + 1.5))
        if settings(log[2]) != CASES[case] or log[3] != idle:
            raise RuntimeError("TX settings changed or were not restored")
        fields = log[4].split()
        info = dict(term.split("=") for term in fields[3:])
        if fields[2] != case or int(info["count"]) < 1 or int(info["fail"]):
            raise RuntimeError(f"Unsuccessful trial {log[4]}")
    if not data:
        raise RuntimeError("No snapshots collected")
    name = args.out / f"{number:02d}-{case}.npz"
    with name.open("xb") as stream:
        np.savez_compressed(stream, raw=np.stack(data), rate=args.rate, mhz=MHZ,
                            bandwidth=args.bandwidth, gain=args.gain, length=length,
                            case=case, log=log, settings=CASES.get(case, BASE),
                            trigger=args.trigger)
    print(f"{name.name}  {len(data)} snapshots", flush=True)
    time.sleep(.35)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tx", required=True, help="CedarPHY UART")
    parser.add_argument("--rx", required=True, help="ESP-SDR UART")
    parser.add_argument("--out", type=Path, required=True, help="New directory")
    parser.add_argument("--rate", type=int, choices=RATES, default=40, help="MS/s")
    parser.add_argument("--bandwidth", type=int, default=30, help="RX filter, MHz")
    parser.add_argument("--gain", type=int, required=True, help="Manual RX gain index")
    parser.add_argument("--ms", type=int, default=6000, help="Per case, 500 to 8000")
    parser.add_argument("--length", type=int, choices=MODES, default=1400, help="Bytes before FCS")
    parser.add_argument("--trigger", type=int, default=0, help="Optional PULSE16 RMS threshold (1..127)")
    parser.add_argument("cases", choices=sorted(CASES), nargs="+")
    args = parser.parse_args()
    if not 500 <= args.ms <= 8000 or not 12 <= args.bandwidth <= 67 or not 0 <= args.gain <= 81:
        parser.error("Use 500..8000 ms, 12..67 MHz and a gain index of 0..81")
    if Path(args.rx).resolve() == Path(args.tx).resolve():
        parser.error("Two distinct serial ports are required")
    if args.trigger and (args.length == 1400 or args.rate != 40 or not 1 <= args.trigger <= 127):
        parser.error("--trigger requires --length 48 or 120, 40 MS/s and threshold 1..127")
    if args.rate == 80 and args.length == 120:
        parser.error("Use 40 MS/s to retain quiet margins around 120-byte packets")
    args.out.mkdir(mode=0o700, parents=True, exist_ok=False)
    with radios(args) as ports:
        for i, case in enumerate(["quiet", *args.cases, "quiet"]):
            run(args, *ports, case, i)


if __name__ == "__main__":
    main()
