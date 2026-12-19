# Bandwidth configuration (20 / 40 MHz)

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Conventions as in `spec/channel_change.md`.

Status: specified. The purpose of configuration value 1 is not known;
its register effect is.

## Registers

| Label | Address | Fields used |
|-------|---------|-------------|
| `BBCFG` | 0x3ff00024 (`DPORT_WIFI_BB_CFG_REG`) | [3:2] |
| `BW_A` | 0x3ff5c450 | [3:2] |
| `BW_B` | 0x3ff5cc0c | bit 0 |
| `BW_C` | 0x60033c6c | bit 27 |
| `BB0`  | 0x3ff5d000 | bit 6; [28:23] |
| `TXD_A` | 0x3ff5d030 | [9:0] |
| `TXD_B` | 0x3ff450f0 | [8:0] |

Internal I2C: block 0x67 on host 1 (baseband filter), plain register
writes through ROM-table entry 40 (`rom_i2c_writeReg`: block, host,
register, data).

**Meaning (not normative).** Field by field in `spec/glossary.md`
section 1.3. In short (**Likely**): `BBCFG[3:2]` switches the baseband
clocking between 20 and 40 MHz operation; `BW_A` and `BW_B` tell the
receiver that a 40 MHz channel is in use and which half is primary;
`BW_C` and `BB0` bit 6 select "20 MHz signal in a 40 MHz clocked
baseband"; `TXD_A`, `TXD_B` and `BB0[28:23]` are TX timing constants
that depend on the sample rate. Block 0x67 holds the analogue channel
filters: registers 1 and 2 the receive filter, 3 and 4 the transmit
filter, 9 the bandwidth switch.

## 1. Apply a configuration

Observed at 0x40080f0c..0x40080fed.

Input: `cfg`, 0..3. State written: "40 MHz mode" flag in the saved
calibration block.

| `cfg` | Use |
|------:|-----|
| 0 | 20 MHz |
| 1 | 40 MHz digital path with 20 MHz filters; purpose unknown |
| 2 | 40 MHz, secondary channel above the primary |
| 3 | 40 MHz, secondary channel below the primary |

For 40 MHz the caller passes the centre channel (primary plus or minus
2), not the primary. The meaning of 2 and 3 is taken from CedarMAC's
use (`main/ht.c`).

`cfg == 0`:

1. flag <- 0
2. digital width (section 2) with 0
3. analogue filter (section 3) for 20 MHz
4. TX delay (section 4) for 20 MHz
5. `BW_A[3:2] <- 0`

`cfg != 0`:

1. flag <- 1
2. digital width with 1
3. if `cfg == 1`: 20-in-40 select (section 5) on, analogue filter for
   20 MHz; otherwise: 20-in-40 select off, analogue filter for 40 MHz
4. `BW_B` bit 0 <- 1 if `cfg == 3`, else 0
5. TX delay for 40 MHz
6. `BW_A[3:2] <- 3`

**Meaning (not normative).**

- 0, 2, 3 correspond to the 802.11n channel widths "20", "40 with the
  secondary above (HT40+)" and "40 with the secondary below (HT40-)"
  (**Known** from CedarMAC's use).
- Passing the centre: the synthesiser is tuned to the middle of the
  40 MHz channel, 10 MHz away from the primary's centre, which in
  channel numbers is primary +/- 2 (**Known** arithmetic).
- `cfg == 1`: the digital path is clocked for 40 MHz but the analogue
  filters stay at 20 MHz and the "20-in-40" select is on. The public
  ROM names of the entries involved, `rom_cbw2040_cfg`,
  `rom_bb_tx_ht20_cen` and `rom_bb_rx_ht20_cen_bcov_en`, read as
  "HT20, centred" (**Known** names). **Guess**: a 20 MHz signal centred
  on the carrier, processed at the 40 MHz sample rate, for a station
  that stays on a 20 MHz channel but wants the 40 MHz clocking, or for
  test and calibration. CedarMAC does not use it.
- `BW_A[3:2]` is 0 or 3, never 1 or 2: **Guess** one enable bit per
  20 MHz half, both on in any 40 MHz mode.
- `BW_B` bit 0 is set only for `cfg == 3` (secondary below), so it
  says "the primary is the upper half" (**Likely**). The receiver
  needs this to find the legacy preamble and to report CCA for the
  right half.
- The "40 MHz mode" flag is stored because other procedures (the
  channel-14 filter, sleep and wake) need to know which filter codes
  are in force (**Likely**).

## 2. Digital width (ROM-table entry 28, replaced)

Observed at 0x400809d4..0x400809f6. Input: one flag.

`BBCFG[3:2] <- 1` if the flag is set, else 0.

**Meaning (not normative).** `DPORT_WIFI_BB_CFG_REG` bits 3:2:
**Likely** the baseband clock mode, 0 for a 20 MHz channel and 1 for a
40 MHz channel (the DAC, ADC and FFT then run at twice the rate).
Values 2 and 3 are never written. The register is in the system
(DPORT) block, next to the baseband reset bit, because it controls
clocks rather than signal processing (**Guess**).

## 3. Analogue filter

Observed at 0x40083f70..0x40084075. Input: 20 or 40 MHz.

Uses four filter capacitor codes `F[0..3]` from the saved calibration
block (produced by RC calibration at init). All writes go to I2C block
0x67, host 1, in this order:

| # | Register | 20 MHz | 40 MHz |
|---|----------|--------|--------|
| 1 | 3  | `F[0] - 2` | `F[2] - 1` |
| 2 | 4  | `F[0]` | `F[2]` |
| 3 | 10 | 16 | 16 |
| 4 | 1  | `(F[1] + 10) \| 0x80` | `(F[3] - 9) \| 0x80` |
| 5 | 2  | `(F[1] + 10) \| 0x80` | `(F[3] - 4) \| 0x80` |
| 6 | 9  | 0x71 | 0x31 |

Values are truncated to 8 bits.

**Meaning (not normative).**

- The filters are active RC low-pass filters whose corner frequency is
  set by a switched capacitor bank: more capacitance, lower corner
  (**Likely**).
- `F[0..3]` come from an RC calibration at init, which measures how far
  this chip's resistors and capacitors are from nominal and returns
  one code `r`. The four codes are then (**Likely**; from the init
  path, not yet specified normatively)

      F = ((r + 56) * K / corner - 57) / 10

  with `K` = 750 and `corner` = 95 for `F[0]` and `F[1]`, and `K` = 620
  and `corner` = 195 for `F[2]` and `F[3]`, clamped to 2..127 for the
  transmit codes (`F[0]`, `F[2]`) and 14..127 for the receive codes
  (`F[1]`, `F[3]`). 95 and 195 are **Likely** the filter corners in
  units of 0.1 MHz: 9.5 MHz for a 20 MHz channel and 19.5 MHz for a
  40 MHz channel, just under half the channel width. Capacitance
  inversely proportional to the corner is what an RC filter needs.
- Registers 3 and 4, the transmit filter: two codes 2 apart at
  20 MHz, 1 apart at 40 MHz (**Guess**: two stages with slightly
  staggered corners).
- Registers 1 and 2, the receive filter: at 20 MHz both get
  `F[1] + 10`, a little more capacitance than the nominal corner, so a
  slightly narrower filter for adjacent-channel rejection
  (**Guess**). At 40 MHz they get `F[3] - 9` and `F[3] - 4`, slightly
  wider than nominal and staggered (**Guess**: to flatten the passband
  near the band edge). Bit 7 (`0x80`) is **Guess** "use the written
  code" rather than a default.
- Register 9: 0x71 against 0x31 differ only in bit 6, **Likely** the
  coarse bandwidth switch (set = 20 MHz range). The other bits, and
  register 10 = 16, are fixed bias or mode settings (**Guess**).
- The order, transmit codes first and the range switch last, is as
  observed; no reason is known for it. (**Known** that it is observed)

## 4. TX delay

Observed at 0x40080e18..0x40080ed5. Input: 20 or 40 MHz.

| Field | 20 MHz | 40 MHz |
|-------|-------:|-------:|
| `TXD_A[9:0]` | 100 | 135 |
| `TXD_B[8:0]` | 100 | 240 |
| `BB0[28:23]` | 30 | 20 |

In that order. Then the Bluetooth inter-frame spacing is adjusted
(observed at 0x40083a7c..0x40083ab4): read register 0x3ff450d0; register
0x3ff5103c `[20:11] <- 1020` if bit 30 of the value read is set, else
980.

**Meaning (not normative).**

- **Likely** these three fields are delays, in ticks of the baseband
  sample clock, that line up analogue events (PA enable, TX/RX switch)
  with the digital transmit chain. The chain's latency in ticks changes
  when the clocking changes, so they are rewritten with the bandwidth.
- **Guess** at the individual values: `TXD_A` 100 -> 135 and `TXD_B`
  100 -> 240 grow because the same time is more ticks at the higher
  rate and the 40 MHz filter chain is longer; `BB0[28:23]` 30 -> 20
  shrinks, so it probably counts something that gets shorter in time
  (a tail or hold time). None of this is verified; a measurement of
  TX-enable timing against the RF envelope would settle it.
- 0x3ff450d0 bit 30: **Likely** "front-end TX delay bypassed". The
  public `phy_get_fetx_delay` returns 0 when it is set and 40
  otherwise.
- 0x3ff5103c `[20:11]`: in the Bluetooth baseband block
  (`DR_REG_BT_BASE`, **Known**). 1020 - 980 = 40, the same 40
  (**Known** arithmetic), so the Bluetooth inter-frame timing is
  shortened by exactly the front-end TX delay when that delay is
  present (**Likely**). It is re-done here because the Wi-Fi TX delay
  registers just written share hardware with it (**Guess**).

## 5. 20-in-40 select (ROM-table entry 29, replaced)

Observed at 0x40080a18..0x40080a80. Input: one flag.

1. `BW_C` bit 27 <- flag
2. `BB0` bit 6 <- flag

**Meaning (not normative).** `BB0` bit 6 is the bit the public ROM
function `rom_bb_rx_ht20_cen_bcov_en` writes (**Known**, from the ROM),
so it is the receive side of "HT20 centred in the 40 MHz path". `BW_C`
is in the MAC register block (0x60033c6c is 0x3ff73c6c), so bit 27 is
**Likely** the transmit or MAC side of the same selection: frames are
generated as 20 MHz frames centred on the carrier rather than in the
upper or lower half.
