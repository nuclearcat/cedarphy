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

## Inputs from init data

Three source descriptors, k = 1..3, each:

| Field | Type | Meaning |
|-------|------|---------|
| `num` | uint16_t | with `den`: source frequency is `num/den` MHz |
| `den` | uint8_t | |
| `en`  | uint16_t | bit (channel-1): notch allowed on that channel; bit 14: descriptor enabled |

Also crystal select (init data byte 1). Positions in the init data:
`spec/init_data.md`.

## Registers

| Address | Field | Use |
|---------|-------|-----|
| 0x3ff5d014 | bit 13 | cleared at the start |
| 0x3ff5d018, 0x3ff5d01c, 0x3ff5d020 | bit 13 | notch k = 1, 2, 3 enable; cleared when the notch is not used |
| 0x3ff5cc48 | [28:24] read, [23:0] written | frequency-dependent scale |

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

## Open points

- What ROM-table entry 24 writes (kept as a ROM function).
- Step 2 tests the stored crystal select, which init has already
  resolved to 0..2, so the call never happens in practice.
