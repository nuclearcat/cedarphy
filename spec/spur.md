# Spur filter configuration (ROM-table entry 25, replaced)

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Conventions as in `spec/channel_change.md`.

Observed at 0x40080ad8..0x40080cbd and 0x400db374..0x400db3bd.

Called on every channel change with `(channel, f, bw_cfg)`: channel
number, centre frequency in MHz, bandwidth configuration. The return
value is not meaningful.

## Purpose

Harmonics of an on-board clock can fall inside the channel. The board's
init data may describe up to three such sources. For each one whose
harmonic lands inside the channel, a notch is programmed at that offset;
otherwise the notch is switched off.

**Meaning (not normative).**

- **Known** (RF practice): the usual sources are the crystal and
  clocks derived from it. A 40 MHz crystal has harmonics at 2400, 2440
  and 2480 MHz; 2440 MHz falls inside channels 5 to 9.
- **Known** (802.11): OFDM subcarriers are 312.5 kHz apart, and a
  narrow tone a few dB above the noise on one subcarrier costs
  sensitivity at the high rates. A notch removes the tone before the
  FFT, and the receiver can be told which subcarrier is damaged.
- **Likely**: the return value is whatever the last arithmetic left in
  the return register; callers ignore it.

## Inputs from init data

Three source descriptors, k = 1..3, each:

| Field | Type | Meaning |
|-------|------|---------|
| `num` | uint16_t | with `den`: source frequency is `num/den` MHz |
| `den` | uint8_t | |
| `en`  | uint16_t | bit (channel-1): notch allowed on that channel; bit 14: descriptor enabled |

Also crystal select (init data byte 1). Positions in the init data:
`spec/init_data.md`.

**Meaning (not normative).**

- `num/den` MHz is the fundamental of the interfering clock; the
  procedure looks at its harmonics near the carrier (**Known** from
  the arithmetic). A separate denominator allows non-integer
  fundamentals such as 26/3 MHz. **Likely** these are the fields that
  Espressif's published init-data description for the earlier ESP8266
  calls the spur frequency configuration, its divider and its enable
  bytes.
- `en` bits 0..13: the board designer lists the channels on which the
  spur was actually seen to hurt, so a notch is not spent (and a
  subcarrier not sacrificed) where it is harmless (**Likely**). Bit 14
  is a master switch.
- The default init data has all three descriptors zero: no notches
  (**Known** from the public default table).

## Registers

| Address | Field | Use |
|---------|-------|-----|
| 0x3ff5d014 | bit 13 | cleared at the start |
| 0x3ff5d018, 0x3ff5d01c, 0x3ff5d020 | bit 13 | notch k = 1, 2, 3 enable; cleared when the notch is not used |
| 0x3ff5cc48 | [28:24] read, [23:0] written | frequency-dependent scale |

**Meaning (not normative).** See also `spec/glossary.md`.

- 0x3ff5d018, 0x3ff5d01c, 0x3ff5d020 are in the baseband block
  (`DR_REG_BB_BASE`, **Known**). Field [12:0] is the notch frequency
  as a signed fraction of the 40 MHz sample rate (**Known**
  arithmetic, below); bit 13 enables the notch (**Likely**).
- 0x3ff5d014 has the same layout one slot earlier. **Guess**: a
  "notch 0" that this library never uses, so it is switched off once.
- 0x3ff5cc48 is in the OFDM receiver block (`DR_REG_NRX_BASE`,
  **Known**). It holds the ratio of the baseband sample clock to the
  carrier frequency (**Likely**, below).

## Procedure

1. Half bandwidth `h = 10` MHz if `bw_cfg < 2`, else 20.
2. If crystal select is 3, call `rtc_get_xtal()`; the result is not used.
3. Register 0x3ff5d014 bit 13 <- 0.
4. For k = 1, 2, 3 in order:
   1. If any of `num`, `den`, `en` is zero: notch k off (5), next k.
   2. `d` = harmonic offset (below) of `(f, h, num, den)`.
   3. `coef = (d * 1024) / 100`, truncating toward zero.
   4. If `en` bit (channel-1) and `en` bit 14 are both set, and `d`
      and `coef` are non-zero: call ROM-table entry 24
      (`rom_spur_reg_write_one_tone`) with `(k, coef)`.
      Otherwise: notch k off (5).
5. "Notch k off": clear bit 13 of the k-th notch register.
6. Read `s` = register 0x3ff5cc48 `[28:24]`. Then
   `[23:0] <- (80 << s) / f`, signed division, truncated to 24 bits.

**Meaning (not normative).**

- Step 1: the notch search window is half the occupied bandwidth,
  10 MHz for a 20 MHz channel and 20 MHz for 40 MHz. `bw_cfg < 2`
  includes configuration 1, where the signal is 20 MHz wide
  (**Likely**).
- Step 2 is dead code (**Known** from the open point): **Guess** a
  remnant of a version that needed the crystal frequency here.
- Step 4.3: `d` is in 0.1 MHz, so `coef = d * 1024 / 100` is
  `offset_MHz * 102.4 = offset_MHz * 4096 / 40` (**Known**
  arithmetic). The coefficient is therefore the spur's frequency as a
  fraction of 40 MHz, scaled by 2^12: a phase increment per sample for
  a 13-bit signed numerically controlled oscillator running at
  40 MHz. +/-20 MHz spans the full signed range.
- 32 coefficient units are `32 * 40 MHz / 4096` = 312.5 kHz, exactly
  one OFDM subcarrier (**Known** arithmetic).
- What ROM-table entry 24 does with `(k, coef)` (**Likely**; read in
  the ROM and simplified): it writes `coef` to notch register k
  `[12:0]` and sets bit 13 when `coef` is non-zero; computes the
  nearest subcarrier index `coef / 32`, rounded, and the remaining
  fraction of a subcarrier in eighths (-4..+4); loads the filter
  coefficient registers of slot k (two words at `0x3ff5cc10 + 8k`)
  from nine-entry tables indexed by that fraction; and stores the
  subcarrier index as a 7-bit field at bit `7k` of 0x3ff5ccb0. An
  index beyond 61 is treated as "no tone". This answers the first open
  point provisionally.
- Step 6: `s` is the number of fraction bits the hardware expects, so
  the value written is `80 / f` with `f` in MHz as a fixed-point
  number. 80 MHz is the baseband master sample clock (**Likely**).
  Carrier and sample clock come from the same crystal, so a carrier
  frequency error of x Hz implies a sample clock error of
  `x * 80 / f`; the receiver uses this ratio to correct sample timing
  from its carrier offset estimate (**Likely**). It is unrelated to
  spurs and sits here only because this is the one per-channel hook
  that knows `f` (**Guess**).
- The value does not depend on the bandwidth (**Known** from the
  formula).

## Harmonic offset

Inputs: `f` MHz, half bandwidth `h` MHz, `num`, `den`. Output: signed
offset in units of 0.1 MHz, or 0 for "none in band".

1. `p = den * f` (exact; both operands fit in 16 bits and the product
   is 32-bit).
2. `lo = (p / num) * num`, the largest multiple of `num` not above `p`.
3. `below = 10*f - (10*lo) / den`
4. If `below < 10*h`: return `-below`.
5. `above = (10*(lo + num)) / den - 10*f`
6. If `above < 10*h`: return `above`.
7. Return 0.

All divisions are signed and truncate toward zero. `below` is how far
the nearest harmonic under the centre is; `above` the nearest over it.
A harmonic exactly at the centre gives 0, which the caller treats as
"no notch".


**Meaning (not normative).**

- `p / num` is the harmonic number just below the carrier; `lo/den` is
  that harmonic's frequency in MHz, and `(lo + num)/den` the next one
  up (**Known** arithmetic). Working in `den * MHz` keeps everything
  in integers.
- Results are in 0.1 MHz, so the resolution of a notch position is
  100 kHz, about a third of a subcarrier (**Known**).
- Only the nearest harmonic below is tried first, then the nearest
  above; if both are in band the one below wins (**Known** from the
  steps). With fundamentals of tens of MHz there is never more than
  one in a 20 MHz channel.
- A harmonic exactly on the carrier needs no notch: the centre (DC)
  subcarrier carries no data in OFDM (**Known**, 802.11).
- Worked example (**Known** arithmetic): a 40 MHz source, channel 6
  (2437 MHz), 20 MHz: `lo` = 2400, `below` = 370, not in band;
  `above` = 30, in band; `d` = +30 (3.0 MHz above the carrier),
  `coef` = 307, subcarrier +10.

## Open points

- What ROM-table entry 24 writes (kept as a ROM function).
- Step 2 tests the stored crystal select, which init has already
  resolved to 0..2, so the call never happens in practice.
