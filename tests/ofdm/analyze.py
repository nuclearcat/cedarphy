#!/usr/bin/env python3
"""Offline, relative spectrum, timing and RF envelope analysis for capture.py."""

import argparse
from collections import defaultdict
import csv
from pathlib import Path

import numpy as np
from verify_short import verify


def unpack(row):
    iq = row.view(np.int8).reshape(-1, 2)
    x = iq[:, 0].astype(float) - 1j * iq[:, 1]  # ESP-SDR sends I, -Q
    return x - x.mean(), bool(iq.min() == -128 or iq.max() == 127)


def spectrum(x, rate):
    blocks = np.lib.stride_tricks.sliding_window_view(x, 1024)[::512]
    power = abs(np.fft.fft(blocks * np.hanning(1024), axis=1)) ** 2
    psd = np.fft.fftshift(power.mean(axis=0))
    return np.arange(-512, 512) * rate / 1024, psd / psd.sum()


def autocorrelation(x, rate):
    # Linear autocorrelation. Divide by full energy, never by a tiny overlap.
    p = abs(np.fft.fft(x, 2 * len(x))) ** 2
    a = abs(np.fft.ifft(p)[:round(15 * rate)])
    return a / a[0]


def cadence(x, rate, ratio):
    """First harmonic of the lag product at the predicted long-GI cadence."""
    lag = round(rate * 3.2 / ratio)
    period = rate * 4 / ratio
    n = round(int((len(x) - lag) / period) * period)
    if not n:
        return np.nan
    a, b = x[:n], x[lag:lag+n]
    # This suppresses constant correlations, including a pure sinusoid.
    z = a.conj() * b * np.exp(-2j * np.pi * np.arange(n) / period)
    norm = np.sqrt((abs(a) ** 2).sum() * (abs(b) ** 2).sum())
    return float(abs(z.sum()) / norm) if norm else 0.


def in_band(x, rate):
    # A separate signal around +14 MHz was present with the transmitter off.
    # Leave the off-centre BB1 result in. Never gate on CP or expected lag.
    f, psd = spectrum(x, rate)
    return abs(f @ psd) < 9 and psd[f > 12].sum() < .04


def bursts(x, rate, floor):
    """Half-open intervals covering isolated short bursts with quiet margins."""
    freq = np.fft.fftfreq(len(x), 1 / rate)
    # Find edges on the in-band signal. Analyze the original, unfiltered I/Q.
    y = np.fft.ifft(np.fft.fft(x) * (abs(freq) < 8.7))
    level = np.sqrt(np.convolve(abs(y) ** 2, np.ones(rate) / rate, "same"))
    edges = np.flatnonzero(np.diff((level >= floor).astype(int), prepend=0, append=0))
    for start, stop in edges.reshape(-1, 2):
        if start < 5 * rate or stop > len(x) - 5 * rate or stop - start < 26 * rate:
            continue
        if max(level[start-5*rate:start-rate].max(), level[stop+rate:stop+5*rate].max()) > .8 * floor:
            continue
        yield start, stop


def measure(x, rate, ratio):
    f, psd = spectrum(x, rate)
    lo, hi = f[np.searchsorted(psd.cumsum(), [.05, .95])]
    ac = autocorrelation(x, rate)
    # Report an unconstrained peak as well as correlation at the hypothesis.
    low = round(1.35 * rate)
    peak = low + ac[low:].argmax()
    return dict(rms=np.std(x), centroid_mhz=f @ psd, span90_mhz=hi-lo,
                peak_us=peak / rate, peak_corr=ac[peak],
                target_corr=ac[round(rate * 3.2 / ratio)],
                cadence=cadence(x, rate, ratio))


def windows(row, rate, length, floor):
    x, clipped = unpack(row)
    if clipped:
        return
    if length == 1400:
        levels = np.std(x.reshape(8, -1), axis=1)
        if levels.min() >= floor and levels.max() <= 1.3 * levels.min() and in_band(x, rate):
            yield 0, len(x), x
    else:
        for start, stop in bursts(x, rate, floor):
            part = x[start:stop]
            if in_band(part, rate):
                yield start, stop, part


def analyze(paths, floor):
    rows = []
    totals = defaultdict(int)
    config = None
    for path in paths:
        with np.load(path, allow_pickle=False) as data:
            case = str(data["case"])
            current = tuple(int(data[k]) for k in ("rate", "mhz", "bandwidth", "gain", "length"))
            if config is not None and current != config:
                raise ValueError("Do not pool different RX settings or frame lengths")
            config = current
            rate, _, _, _, length = config
            _, a, b, bypass = data["settings"]
            ratio = 1. if bypass else b / a
            raw = data["raw"]
            if raw.dtype != np.uint8 or raw.ndim != 2 or raw.shape[1] != (16384 if length == 1400 else 32640):
                raise ValueError(f"Malformed input {path}")
            totals[case] += len(raw)
            for index, row in enumerate(raw):
                for start, stop, x in windows(row, rate, length, floor):
                    check = verify(x, rate, ratio, length) if length != 1400 else ""
                    nominal = verify(x, rate, 1., length) if length != 1400 and ratio != 1. else check
                    rows.append(dict(case=case, file=path.parent.name + "/" + path.name,
                                     index=index, start=start, stop=stop, ratio=ratio,
                                     duration_us=(stop-start)/rate if length != 1400 else np.nan,
                                     nominal=nominal, corrected=check,
                                     **measure(x, rate, ratio)))
    if not config:
        raise ValueError("No recordings")
    return config, totals, rows


def report(config, totals, rows):
    rate, mhz, bw, gain, length = config
    print(f"{mhz} MHz  {rate} MS/s  filter {bw} MHz  gain {gain}  {length} bytes before FCS")
    print("case       used/all    span90 MHz   peak us    corr   at target   cadence" +
          ("    burst us  valid (nominal, corrected)" if length != 1400 else ""))
    for case, count in totals.items():
        items = [row for row in rows if row["case"] == case]
        print(f"{case:8} {len(items):5}/{count:<5}", end="")
        if items:
            for key in ("span90_mhz", "peak_us", "peak_corr", "target_corr", "cadence", "duration_us"):
                if key == "duration_us" and length == 1400:
                    continue
                print(f"{np.median([row[key] for row in items]):11.3f}", end="")
            if length != 1400:
                for key in ("nominal", "corrected"):
                    print(f"{sum(row[key] == 'valid' for row in items):8}", end="")
        print()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dirs", type=Path, nargs="+", help="Directories created by capture.py")
    parser.add_argument("--csv", type=Path, help="New CSV with individual accepted measurements")
    parser.add_argument("--floor", type=float, default=4, help="Minimum RMS in ADC counts")
    args = parser.parse_args()
    if not np.isfinite(args.floor) or args.floor <= 0:
        parser.error("Use a positive RMS floor")
    paths = [p for d in args.dirs for p in sorted(d.glob("*.npz"))]
    config, totals, rows = analyze(paths, args.floor)
    report(config, totals, rows)
    if any(r["case"] == "quiet" for r in rows):
        print("WARNING: a quiet control passed the signal gate. Check interference.")
    if not rows:
        parser.error("No usable windows. Check gain and threshold.")
    if args.csv:
        with args.csv.open("x", newline="") as out:
            writer = csv.DictWriter(out, fieldnames=rows[0].keys())
            writer.writeheader()
            writer.writerows(rows)


if __name__ == "__main__":
    main()
