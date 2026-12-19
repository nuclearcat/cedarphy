# RX gain memory: per-channel rewrite

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Conventions as in `spec/channel_change.md`.

Status: the rewrite done on a channel change is specified, and so is the
general form of the procedure. How the full RX gain table and the DC
values are produced (RX calibration at init) is not.

Observed at 0x400d1100..0x400d12d1.

## Background

The receiver's AGC steps through a table of gain settings held in the
same gain memory as the TX entries (`spec/tx_power.md` section 8), at
addresses 0 upward for Wi-Fi and 128 upward for Bluetooth. Each entry
carries a gain code plus the DC-offset corrections that go with it. The
RF DC correction for the highest gains depends on the channel, so those
entries are rewritten on every channel change.

A gain code is 16 bits: bits [2:0] a fine step 0..5, bits [7:3] a
baseband stage code, bits [15:8] the RF gain setting. (The general
form below counts set bits in [8:3], one bit into the RF field. As
observed.)

## Inputs

| Input | Type | Source |
|-------|------|--------|
| `n_total` | uint8_t | number of table entries: stored "RX gain maximum" + 1 |
| `n_bb` | uint8_t | state, initial value 22 |
| `rf` | uint8_t | RF gain setting used for the top entries, initial value 0x5c |
| `CH[1..14]` | uint32_t | per-channel RF DC words |
| `BB[0..3]` | uint32_t | baseband DC words |
| `Q[0..3]` | uint16_t | RX IQ words, low 11 bits used |
| current channel | | |

Locations of these in the original's state: `spec/state.md`.

## Rewrite on channel change

Not run when the PHY is being re-enabled (`spec/channel_change.md` 7).

`first = (n_total - n_bb - 2) mod 256`. For `n = first .. n_total-1`,
with `e = n - first`:

1. `q = e div 6`, `r = e mod 6`.
2. `code = ((K[q] * 8 + r) mod 256) | rf << 8`, with
   `K = {0, 1, 5, 13, 29}`.
3. `w = CH[current channel]`; `hi = w >> 16`, `lo = w & 0xffff`.
4. `b = BB[min(q, 3)]`; `bh = b >> 16`, `bl = b & 0xffff`.
5. `c` = number of set bits in `code[7:3]`, capped at 3.
   `iq = Q[c] & 0x7ff`.
6. `A = (code << 17) + (hi << 8) + (bh >> 1)`
7. `B = (lo << 22) + (bh << 31) + (bl << 13) + (iq << 2)`
8. Write one gain memory entry (`spec/tx_power.md` section 8) with
   `(A, B, n)`.

All sums are 32-bit and wrap.

## General form

The same procedure, with other arguments, writes the whole table at
init. Differences from the above:

- Entries start at 0, and each gain code comes from a 16-bit table
  built by RX calibration. `e = 6 * (set bits in code[8:3]) + code[2:0]`.
- For entries below `first`, and for all entries in Bluetooth mode,
  the RF DC word comes from a per-RF-gain list, advancing to the next
  list element whenever the RF gain byte of the code changes.
- In Bluetooth mode the baseband DC and IQ terms are replaced by
  constants (`bh >> 1` by 128, `bl << 13` by 0x200000, the others by
  0), and the address is `n + 128`.

To be completed with the RX calibration spec.

## RX sensitivity

The original also has an "RX sensitivity" procedure reached from the
noise-floor setter when a CCA threshold correction is non-zero. That
correction is only ever set by the sensitivity procedure itself, which
is an exported entry point no code in a CedarMAC image calls. It is
therefore unreachable in the target firmware and not specified.
