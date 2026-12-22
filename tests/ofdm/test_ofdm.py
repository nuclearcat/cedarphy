"""Offline tests. No serial ports, third-party firmware or recorded I/Q needed."""

import io
from pathlib import Path
import re
import unittest
import zlib

import numpy as np

from analyze import measure, windows
from capture import BASE, CASES, settings, snapshot
from verify_short import DATA, LTF, verify


def bits(n, length):
    return [(n >> i) & 1 for i in range(length)]


def encode(values):
    # Independent transmit-side representation with newest bit at the MSB.
    reg = 0
    out = []
    for value in values:
        reg = (reg >> 1) | (int(value) << 6)
        out.extend([(reg & m).bit_count() % 2 for m in (0o133, 0o171)])
    return np.array(out).reshape(-1, 3, 16).transpose(0, 2, 1).reshape(-1, 48)


def packet(length, bad_fcs=False):
    rng = np.random.default_rng(420)
    data = bytearray(rng.bytes(length))
    data[24:32] = bytes([127, 2, 0, 0]) + b"OFDM"
    data.extend((zlib.crc32(data) ^ int(bad_fcs)).to_bytes(4, "little"))
    sig = [1, 1, 0, 1, 0] + bits(len(data), 12)
    sig += [sum(sig) % 2] + [0] * 6
    payload = [0] * 16 + [b for d in data for b in bits(d, 8)]
    scrambler = [1] * 7
    for i in range(len(payload)):
        bit = scrambler[-7] ^ scrambler[-4]
        scrambler.append(bit)
        payload[i] ^= bit
    encoded = np.vstack([encode(sig), encode(payload + [0] * 24)])
    freq = np.zeros((len(encoded), 128), complex)
    freq[:, DATA] = 2 * encoded - 1
    freq[:, [-21, -7, 7, 21]] = [1, 1, 1, -1]
    data = np.fft.ifft(freq, axis=1)
    ltf = np.zeros(128)
    ltf[np.arange(-26, 27)] = LTF
    long = np.fft.ifft(ltf)
    # The verifier uses energy for burst start, so any energetic STF suffices.
    return np.r_[np.tile(long[:32], 10), long[-64:], long, long,
                 np.hstack([data[:, -32:], data]).ravel()]


def digitize(x, rate=40):
    rng = np.random.default_rng(991)
    x = x * 18 / np.std(x)
    x *= np.exp(2j * np.pi * .014 * np.arange(len(x)) / rate)
    x += rng.normal(size=len(x)) + 1j * rng.normal(size=len(x))
    iq = np.rint(np.stack((x.real + 1.5, -x.imag + 2), axis=1))
    return iq.clip(-128, 127).astype("i1").view("u1").ravel()


class ProtocolTest(unittest.TestCase):
    def test_cases_match_firmware(self):
        path = Path(__file__).resolve().parents[1] / "idf_radio/main/ofdm.c"
        match = re.findall(r'\{"(\w+)",\s*\{([0-9, UNITY]+)\}\}', path.read_text())
        cases = {name: tuple(map(int, row.replace("UNITY", "1000000").split(",")))
                 for name, row in match}
        self.assertEqual(cases, CASES)
        self.assertEqual(len(cases), len(match))
        self.assertEqual(settings("OFDM IDLE bb=0 a=1000000 b=1000000 bypass=0 cfg=10000002"), BASE)
        with self.assertRaises(ValueError):
            settings("OFDM SET bb=3 a=1000000 b=1000000 bypass=0 cfg=10000002")

    def test_crc_and_protocol(self):
        class Port(io.BytesIO):
            def write(self, data):
                self.command = data

        data = bytes(range(256)) * 64
        header = f"DATA 8192 {zlib.crc32(data):08x} 205\n".encode()
        port = Port(header + data)
        self.assertEqual(snapshot(port, 40, 8192).tobytes(), data)
        self.assertEqual(port.command, b"CAP16 8192 1\n")
        for bad in [b"ERR rate\n", header + data[:-1], header + data[::-1]]:
            with self.assertRaises(ValueError):
                snapshot(Port(bad), 40, 8192)


class WaveformTest(unittest.TestCase):
    def test_guard_and_width(self):
        rng = np.random.default_rng(257)
        for rate in [40, 80]:
            for factor in [1, 2, 4]:
                n = round(3.2 * factor * rate)
                freq = np.zeros((64, n), complex)
                freq[:, np.r_[-26:0, 1:27]] = rng.choice([-1, 1], (64, 52))
                x = np.fft.ifft(freq, axis=1)
                x = np.hstack([x[:, -n//4:], x]).ravel()[233:8425]
                row = digitize(x, rate)
                (_, _, y), = windows(row, rate, 1400, 4)
                result = measure(y, rate, 1/factor)
                self.assertAlmostEqual(result["span90_mhz"], 14.95/factor, delta=.55)
                self.assertAlmostEqual(result["peak_us"], 3.2*factor, delta=.05)
                self.assertGreater(result["cadence"], .1)

    def test_reject_false_positives(self):
        t = np.arange(8192)
        tone = np.exp(2j*np.pi*3*t/40)
        self.assertLess(measure(tone, 40, 1)["cadence"], .01)
        adjacent = digitize(np.exp(2j*np.pi*14*t/40))
        clipped = digitize(tone)
        clipped[22] = 127
        for row in [adjacent, clipped, np.zeros(16384, dtype="u1")]:
            self.assertFalse(list(windows(row, 40, 1400, 4)))

    def test_frame_checksum_and_duration(self):
        for length in [48, 120]:
            for ratio in [1., .95, .5]:
                x = packet(length)
                expanded = np.interp(np.arange(0, len(x), ratio), np.arange(len(x)), x)
                row = digitize(np.pad(expanded, (320, 320)))
                (start, stop, y), = windows(row, 40, length, 4)
                self.assertAlmostEqual((stop-start)/40, len(x)/40/ratio, delta=1.2)
                self.assertEqual(verify(y, 40, ratio, length), "valid")
                if ratio < 1.:
                    self.assertNotEqual(verify(y, 40, 1., length), "valid")
            self.assertEqual(verify(packet(length, bad_fcs=True), 40, 1., length), "payload")
            self.assertNotEqual(verify(packet(length), 40, .5, length), "valid")
            self.assertNotEqual(verify(packet(length)[:2000], 40, 1., length), "valid")


if __name__ == "__main__":
    unittest.main()
