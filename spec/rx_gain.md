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


**Meaning (not normative).**

- The AGC does not compute analogue settings; it moves an index up
  and down this table, and the hardware applies entry `n` to the
  analogue blocks over the parallel bus (**Likely**). Higher index,
  more gain.
- Gain code fields (**Likely**): the RF gain byte sets the LNA and
  the stage after it. The library's list of Wi-Fi RF gain settings is
  0x00, 0x04, 0x30, 0x34, 0x38, 0x40, 0x44, 0x48, 0x50, 0x54, 0x58,
  0x5c: twelve steps, **Guess** bits [6:4] the LNA gain and bits [3:2]
  the following stage.
- Baseband stage code `K = {0, 1, 5, 13, 29}` is binary 00000, 00001,
  00101, 01101, 11101: each step switches one more gain stage on
  (bits 0, 2, 3, 4), a thermometer code (**Known** arithmetic,
  **Likely** reading). That is why the number of set bits identifies
  the stage count and selects the IQ correction that goes with it.
- Six fine steps per stage: **Guess** 1 dB each, each stage 6 dB, so
  consecutive table entries are 1 dB apart.
- The "one bit into the RF field" quirk: the general form counts bits
  [8:3], and bit 8 is the lowest RF gain bit, which is 0 in every RF
  setting listed above, so the count is unaffected (**Known** from
  the list).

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


**Meaning (not normative).**

- `n_bb` = 22: with the two extra entries, the top 24 entries, four
  baseband stages of six fine steps, all at the highest RF gain
  (**Known** arithmetic).
- `rf` = 0x5c is the last and highest of the RF gain settings
  (**Likely**).
- `CH[]`, `BB[]`: receive DC-offset corrections, two 9-bit values per
  word (**Likely**). `Q[]`: receive I/Q imbalance corrections, 11 bits
  (**Likely**).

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


**Meaning (not normative).**

- Only the top entries are rewritten because only they use the
  highest RF gain, where the RF-stage DC offset depends on the LO
  frequency; the lower entries' corrections are per RF gain and do not
  change with the channel (**Likely**).
- `first = n_total - n_bb - 2`: the table index where the highest RF
  gain begins (**Known** arithmetic).
- `BB[min(q, 3)]`: four baseband DC words for stage counts 0..3; a
  fifth stage would reuse the last (**Known** from the step).
- The packing (**Known** arithmetic, `B` as the low and `A` as the
  high half of the 64-bit entry):

  | Bits | Width | Content |
  |------|------:|---------|
  | 1..0 | 2 | unused |
  | 12..2 | 11 | IQ correction |
  | 21..13 | 9 | baseband DC, low half of the word |
  | 30..22 | 9 | RF DC, low half of the word |
  | 39..31 | 9 | baseband DC, high half of the word |
  | 48..40 | 9 | RF DC, high half of the word |
  | 63..49 | 15 | gain code, low 15 bits |

  The same pattern as a TX entry (`spec/tx_power.md` section 8): four
  9-bit DC corrections, an 11-bit IQ correction, and the gain bits.
  The top bit of the 16-bit gain code does not fit and is dropped; it
  is 0 for every RF setting in use.
- Not rewriting on wake-up: the gain memory keeps its contents and
  the PHY wakes on the channel it slept on (**Likely**).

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


**Meaning (not normative).**

- 128 replacing `bh >> 1` and 0x200000 replacing `bl << 13` both put
  256 in a 9-bit DC field (128 is 256 >> 1; 0x200000 is 256 << 13)
  (**Known** arithmetic). 256 is mid-scale of a 9-bit DAC, i.e. "no
  correction" (**Likely**). So Bluetooth entries carry the RF-stage
  correction only.
- Bluetooth entries at `n + 128`: the upper half of a 256-entry
  memory (**Likely**).
- The RF DC list "advancing whenever the RF gain byte changes" is the
  per-RF-gain correction described in `spec/state.md` (**Likely**).

## RX sensitivity

The "RX sensitivity" procedure, reached from the noise-floor setter
when the CCA threshold correction is non-zero, is specified in
`spec/runtime.md` section 10 (`set_rx_sense`). An earlier version of
this file called it unreachable; that was wrong: CedarMAC calls
`set_rx_sense` when built with its ESP-IDF API, and from then on every
noise-floor set runs the procedure again.

**Meaning (not normative).** `set_rx_sense` is the exported entry point
(CedarMAC declares it for its optional ESP-IDF API layer and reports
that the stock firmware never called it in its measurements). It
**Likely** trades sensitivity for immunity by raising detection
thresholds; the "CCA threshold correction" then shifts the noise-floor
based thresholds by the same amount.

## Corrections from the init work

- The "General form" above is a sketch. The complete, checked form of
  the gain memory writer is `spec/init_baseband.md` 6.4 and takes
  precedence: the RF DC list index advances by one when the code's RF
  byte differs from the list element at the current index, not
  "whenever the RF gain byte changes". The two agree for the tables
  the original generates.
- The example values `n_bb` = 22 and RF gain setting 0x5c are the
  link-time initial values; after init they are 28 and 0x50.
