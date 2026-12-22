"""Check the two known 6 Mb/s OFDM lab frame formats, including their FCS.

IEEE 802.11a-1999 sections 17.3.3–17.3.5. Assumes a preselected isolated
burst, a given sampling ratio, BPSK and a 52 or 124 byte PSDU. Does not return
payload or addresses. The result is an offline check, not a packet count
reported by an ESP32 Wi-Fi receiver.
"""

import zlib

import numpy as np

N = 128  # Two samples/nominal baseband sample after resampling to 40 MS/s.
DATA = np.array([k for k in range(-26, 27) if abs(k) not in (0, 7, 21)])
LTF = np.array([1, 1, -1, -1, 1, 1, -1, 1, -1, 1, 1, 1, 1, 1, 1, -1, -1, 1,
                1, -1, 1, -1, 1, 1, 1, 1, 0, 1, -1, -1, 1, 1, -1, 1, -1, 1,
                -1, -1, -1, -1, -1, 1, 1, -1, -1, 1, -1, 1, -1, 1, 1, 1, 1])
BINS = np.zeros(N)
BINS[np.arange(-26, 27)] = LTF
REFERENCE = np.fft.ifft(BINS)
K = np.arange(48)
PERM = 3 * (K % 16) + K // 16
# 64-state rate-1/2 convolutional code. Put the newest bit in the LSB.
STATES = np.arange(64)
PREV = (STATES[:, None] >> 1) + [0, 32]
SIGNS = np.array([[2 * ((u & mask).bit_count() & 1) - 1 for mask in (0o155, 0o117)]
                  for u in range(128)])
BRANCH = SIGNS[STATES[:, None] + [0, 64]]


def signal_reference(length):
    bits = [1, 1, 0, 1, 0] + [((length + 4) >> i) & 1 for i in range(12)]
    bits += [sum(bits) & 1] + [0] * 6
    state, encoded = 0, []
    for bit in bits:
        state = (2 * state + bit) & 127
        encoded.extend(SIGNS[state])
    return np.array(encoded)


SIGNAL = {n: signal_reference(n) for n in (48, 120)}


def valid_payload(soft, length):
    # SERVICE, frame, FCS and six tail bits.
    # The tail terminates in state zero. Ignore the remaining pad bits.
    end = 16 + (length + 4) * 8
    metric = np.full(64, -np.inf)
    metric[0] = 0.
    history = []
    for a, b in soft.ravel()[:2*(end+6)].reshape(end+6, 2):
        scores = metric[PREV] + a * BRANCH[:, :, 0] + b * BRANCH[:, :, 1]
        history.append(PREV[STATES, scores.argmax(axis=1)])
        metric = scores.max(axis=1)
    state = 0
    bits = []
    for prev in reversed(history):
        bits.append(state & 1)
        state = prev[state]
    bits.reverse()
    # The first seven scrambled zero bits determine the whitening sequence.
    seq = bits[:7]
    for i in range(7, end):
        seq.append(seq[i-4] ^ seq[i-7])
    clear = np.array(bits[:end]) ^ seq
    frame = np.packbits(clear[16:], bitorder="little").tobytes()
    marker = bytes([127, 2, 0, 0]) + b"OFDM"
    return (not clear[:16].any() and frame[24:32] == marker and
            zlib.crc32(frame[:-4]) == int.from_bytes(frame[-4:], "little"))


def verify(x, rate, ratio, length):
    """Check available symbols. The FCS decision does not depend on burst duration."""
    # Both lengths fill an integral number of data symbols through FCS.
    # The last symbol carries only termination and padding.
    through_fcs = (16 + (length + 4) * 8) // 24
    if len(x) * ratio / rate < 20:
        return "no_preamble"
    signal = np.interp(np.arange(0, len(x), rate / (40 * ratio)), np.arange(len(x)), x)
    # Find the long training pair within 2 us of the nominal first useful
    # sample. Place FFT windows slightly inside the cyclic prefix.
    corr = abs(np.correlate(signal[:464+2*N], REFERENCE, mode="valid"))
    offset = 304 + np.argmax(corr[304:465] + corr[304+N:465+N]) - 12
    a, b = signal[offset:offset+N], signal[offset+N:offset+2*N]
    c = np.vdot(a, b)
    if abs(c) <= .65 * np.linalg.norm(a) * np.linalg.norm(b):
        return "training"
    signal *= np.exp(-1j * np.angle(c) * np.arange(len(signal)) / N)
    training = signal[offset:offset+2*N].reshape(2, N).mean(axis=0)
    h = np.fft.fft(training)[DATA] * LTF[DATA+26]
    start = offset + 2 * N + 32  # Skip the SIGNAL guard interval.
    # Missing samples have zero weight. Never read beyond the burst.
    symbols = np.zeros((through_fcs + 2) * 160, complex)
    body = signal[start:start + len(symbols)]
    symbols[:len(body)] = body
    fft = np.fft.fft(symbols.reshape(-1, 160)[:, :N], axis=1)
    soft = fft[:, DATA] * h.conj()
    # BPSK symbols squared reveal the common phase modulo pi.
    phase = np.unwrap(np.angle((soft ** 2).sum(axis=1))) / 2
    soft = (soft * np.exp(-1j * phase[:, None])).real[:, PERM]
    if np.count_nonzero(soft[0] * SIGNAL[length] <= 0) > 5:
        return "header"
    return "valid" if valid_payload(soft[1:], length) else "payload"
