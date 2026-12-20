# Glossary: registers, I2C blocks, units, and how a channel change works

Target: classic ESP32. This file is interpretation, not specification.
The normative statements are in the other files under `spec/`; nothing
here changes them. It collects what the numbers and registers in those
files most probably mean.

## How to read the labels

Every interpretive statement carries one of three labels:

- **Known**: follows from public documentation, a public header, a
  public data file, a standard 802.11 fact, or exact arithmetic.
- **Likely**: strongly suggested by how the value is used.
- **Guess**: plausible, unverified.

Public sources used: ESP-IDF v6.1.1 open headers and sources
(`components/soc/esp32`, `components/esp_phy`, `components/esp_wifi`
headers, `components/esp_rom/esp32/ld`), the ESP32 ROM's public symbol
names, CedarMAC's open sources and notes, and general RF knowledge.

## 1. Register map

### 1.1 Address aliases

**Known**: the peripheral block at 0x3ff40000..0x3ff7ffff is also
visible at 0x60000000..0x6003ffff (same registers, second bus). ESP-IDF
itself uses both forms, for example `WDEV_RND_REG` is written as
0x60035144 in `soc/wdev_reg.h`, which is 0x3ff75144. So:

| As written in a spec | Same register as |
|----------------------|------------------|
| 0x60033c00 | 0x3ff73c00 |
| 0x60033c6c | 0x3ff73c6c |

**Likely**: the 0x3ff4xxxx..0x3ff7xxxx form goes through the bus that
needs the DPORT read workaround (hence `esp_dport_access_reg_read` for
every read in the specs), and the 0x6000xxxx form is the plain APB
view, which is why the one read of 0x60033c00 is "a plain load".

### 1.2 Regions

Base names are from `soc/reg_base.h` where it has one.

| Range | Public name | What lives there (as far as the specs go) | Confidence |
|-------|-------------|-------------------------------------------|------------|
| 0x3ff00000 | `DR_REG_DPORT_BASE` | system glue: clock and reset of the Wi-Fi baseband | **Known** (name), **Likely** (fields) |
| 0x3ff45000 | `DR_REG_FE2_BASE` | "front end 2": gain memory port, per-rate TX gain slot selection, TX timing | **Known** (name), **Likely** (role) |
| 0x3ff46000 | `DR_REG_FE_BASE` | "front end": digital TX gain per slot, TX/RX force and clock gates, forced values of the parallel bus | **Known** (name), **Likely** (role) |
| 0x3ff4e000 | none in `reg_base.h` | internal I2C masters, the frequency memory and the hardware channel-switch sequencer | **Likely** |
| 0x3ff51000 | `DR_REG_BT_BASE` | Bluetooth baseband | **Known** (name) |
| 0x3ff5c000..0x3ff5cbff | none in `reg_base.h` | receiver digital front end: AGC, noise floor, CCA, RSSI offsets, 802.11b receiver, TX filter select | **Likely** |
| 0x3ff5cc00 | `DR_REG_NRX_BASE` | OFDM ("n") receiver: bandwidth, spur handling, frequency-tracking scale | **Known** (name), **Likely** (role) |
| 0x3ff5d000 | `DR_REG_BB_BASE` | baseband top: 20/40 selection, spur notches, watchdog, ownership status | **Known** (name), **Likely** (role) |
| 0x3ff73000 (0x60033000) | none in `reg_base.h`; CedarMAC calls it the MAC register block | Wi-Fi MAC; the PHY touches three words | **Known** (it is the MAC block, from CedarMAC) |

### 1.3 Registers, by region

"Spec" names the spec files that use the register. Labels in the first
column are the ones the specs use.

#### DPORT

| Address | Fields | Meaning | Spec |
|---------|--------|---------|------|
| 0x3ff00024 `DPORT_WIFI_BB_CFG_REG` (`BBRST`, `BBCFG`) | bit 0 | **Likely** synchronous reset of the Wi-Fi baseband: held for 1 us after every retune so that the receiver state machines, AGC and filters restart on the new channel. The public header names the register but documents no fields. | channel_change 8 |
| | [3:2] | **Likely** baseband clocking mode: 0 = 20 MHz channel, 1 = 40 MHz channel (doubles the sample rate of the digital path). | bandwidth 2 |

#### FE2 (0x3ff45000)

| Address | Fields | Meaning | Spec |
|---------|--------|---------|------|
| 0x3ff45034 (`MC`) | [7:0] | **Likely** byte-lane write enables of the gain memory word: 0xf0 writes the half that takes `B`, 0x0f the half that takes `A`. Each memory entry is therefore 64 bits wide. | tx_power 8, rx_gain |
| | [15:8] | **Likely** gain memory address, 0..255 | |
| | bit 16 | **Likely** write strobe (set with each half, cleared at the end) | |
| | bit 17 | **Guess** second strobe or read enable; only ever cleared here | |
| 0x3ff45038 (`MD`) | [31:0] | **Likely** gain memory write data | tx_power 8, rx_gain |
| 0x3ff4503c..0x3ff45078 (16 registers) | eight 4-bit fields each | **Likely** one 128-entry table, index = 7-bit hardware rate code, value = TX gain slot. 0x3ff4503c, 0x3ff45040, 0x3ff45044, 0x3ff45048: 802.11b rates; 0x3ff4504c, 0x3ff45050, 0x3ff45054, 0x3ff45058: 802.11g rates; 0x3ff4505c, 0x3ff45060, 0x3ff45064, 0x3ff45068: HT MCS0..7; 0x3ff4506c, 0x3ff45070, 0x3ff45074, 0x3ff45078: HT with short guard interval. See section 3.4. | tx_power 6 |
| 0x3ff450d0 | bit 30 | **Likely** "front-end TX delay bypassed" status or option. A public entry point, `phy_get_fetx_delay`, returns 0 when it is set and 40 when clear. | bandwidth 4 |
| 0x3ff450f0 (`TXD_B`) | [8:0] | **Likely** a TX timing delay in sample-clock ticks: 100 at 20 MHz, 240 at 40 MHz. **Guess**: PA-on or TX-end delay. | bandwidth 4 |

#### FE (0x3ff46000)

| Address | Fields | Meaning | Spec |
|---------|--------|---------|------|
| 0x3ff46000 | [25:18] | **Likely** address in the gain memory of the TX gain entries (110). The hardware reads its TX analogue settings from there. | tx_power 8 |
| 0x3ff46004 | four bytes | **Likely** digital TX gain of slots 0..3, signed, 0.25 dB per step | tx_power 7 |
| 0x3ff46008 | four bytes | **Likely** the same for slots 4..7 | tx_power 7 |
| 0x3ff460a0 | [11:8] | **Likely** two "force off" pairs for the transmitter and the receiver. The sequence 8, 0xa parks first one then both; 2, 0 releases them in the same order. **Guess**: bit 11 = TX off, bit 9 = RX off. | tx_power 7 |
| | [15:14], [17:16] | **Likely** RX and TX sample clock enables (written by ROM-table entries 16 and 15) | not used in M1 |

#### Internal I2C masters and frequency sequencer (0x3ff4e000)

| Address | Fields | Meaning | Spec |
|---------|--------|---------|------|
| 0x3ff4e000 + 4*host | [7:0] block, [15:8] register, [23:16] data, bit 24 write, bit 25 busy | **Likely** command word of internal I2C master `host`. One 32-bit store performs a whole register write. This is what ROM-table entries 37..42 drive. | (behind every I2C access) |
| 0x3ff4e0c0 (`MRD`) | [31:0] | **Likely** frequency memory read data at the selected address | synthesiser 1 |
| 0x3ff4e0c4 (`FSW`) | [7:0] | two uses. As a memory address: word index 0..254. As a channel command: **Likely** bits [7:1] = channel code in MHz above 2400, bit 0 = 0 (**Guess**: bit 0 selects a TX or RX variant for Bluetooth). That is why the specs write `2*c`. | channel_change 4..6, synthesiser |
| | bit 8 | **Likely** start: run the I2C sequence for the selected channel once | |
| | bit 9 | **Likely** frequency memory write strobe | |
| | [14:10] | **Likely** number of I2C steps in the sequence (11) | not used in M1 |
| | [19:16], [23:20] | **Guess** two timing fields of the sequencer (settle or inter-step delays). Init sets them to 2 and 4; the software retune zeroes them while it steps the sequence by hand and restores them afterwards. | channel_change 5 |
| | bit 25 | **Likely** "hardware switching off": while set, the baseband cannot trigger the sequence itself | channel_change 6 |
| | [28:27] | **Likely** sequencer mode. 0 = normal (per-step data taken from the frequency memory for whichever channel the Bluetooth baseband asks for); 2 = "Wi-Fi channel": per-step data taken from the channel data registers. | channel_change 5 |
| | bit 31 | **Likely** sequence done | |
| 0x3ff4e0c8, 0x3ff4e0cc, 0x3ff4e114, 0x3ff4e118 | bytes | **Likely** sixteen constant data bytes for steps whose source index is 0..15 | not used in M1 |
| 0x3ff4e0d0, 0x3ff4e0d4, 0x3ff4e11c..0x3ff4e12c | nibbles and bits | **Likely** per-step data source index (5 bits: 0..15 constant, 16..27 frequency memory byte), one set for TX and one for RX | not used in M1 |
| 0x3ff4e0d8..0x3ff4e0f4, 0x3ff4e10c, 0x3ff4e110 | 16 bits per step | **Likely** per-step target: I2C block in the low byte, register in the high byte | not used in M1 |
| 0x3ff4e100..0x3ff4e108 | 4 bits per step | **Likely** per-step I2C host | not used in M1 |
| 0x3ff4e130..0x3ff4e140 (`CHD0..CHD4`) | bytes 0..19 | **Likely** per-step data for Wi-Fi mode: byte `i` is what step `i` writes | synthesiser 2, 4 |
| 0x3ff4e148 (`MWR`) | [31:0] | **Likely** frequency memory write data | synthesiser 1 |
| 0x3ff4e164 | bit per step | **Likely** "read back after write" enable per step | not used in M1 |
| 0x3ff4e168 (`FST`) | bit 31 | **Likely** sequencer busy (a hardware-triggered switch is in progress) | channel_change 4, 6 |

#### Bluetooth baseband (0x3ff51000)

| Address | Fields | Meaning | Spec |
|---------|--------|---------|------|
| 0x3ff5103c | [20:11] | **Likely** Bluetooth inter-frame-space timing; 1020 when the front-end TX delay is bypassed, 980 otherwise. The difference, 40, is exactly the value `phy_get_fetx_delay` reports, so the field compensates the TX path delay. **Guess**: units are ticks of a fast baseband clock. | bandwidth 4 |

#### Receiver digital front end (0x3ff5c000..0x3ff5cbff)

| Address | Fields | Meaning | Spec |
|---------|--------|---------|------|
| 0x3ff5c018 | [14:5] | **Likely** noise floor the receiver assumes, signed 10 bits, 0.25 dBm (-352 = -88 dBm) | channel_change 7.1 |
| | bit 4 | **Likely** "use the software value in [14:5]" instead of the automatic estimate | |
| | bits 23, 24, 25, 27 | **Likely** noise measurement control: enable, done, restart pulses (used by the noise check, M2) | not used in M1 |
| 0x3ff5c01c (`AGC_A`) | [7:0] | **Likely** CCA energy threshold in dBm, signed; the library's default is 0xbf = -65 dBm | not used in M1 |
| | [23:16] | **Likely** a detection threshold. 0x0c (12) in normal operation, 0x7f (largest positive value) while AGC is disabled, which makes it unreachable so nothing is detected during a retune. **Guess**: dB above the noise floor needed to start packet detection. | channel_change 2 |
| 0x3ff5c02c | [7:0] | **Likely** RX gain offset (RSSI calibration) for the OFDM path, signed | channel_change 7.2 |
| | bit 23, [31:24] | **Likely** force the RX gain table index: enable and index (written by ROM-table entry 14) | not used in M1 |
| 0x3ff5c030 (`AGC_B`) | [5:4] | **Likely** AGC run mode: 1 = running, 0 = stopped | channel_change 2 |
| | bit 8 | **Guess** receiver hold, set and cleared by ROM-table entries 0..3 around MAC protection | init_entry |
| 0x3ff5c038 (`AGC_C`) | bit 26 | **Guess** AGC restart or "reload settings" request. It is set on both disable and enable and never cleared by this code, so it is either self-clearing or a level that only matters the first time. | channel_change 2 |
| 0x3ff5c050 | [9:0] | **Likely** measured noise floor, same format as 0x3ff5c018[14:5] | not used in M1 |
| 0x3ff5c07c (`AGC_E`) | [23:16] | **Guess** a signed level, 0x9c = -100. Same bit position as the detection threshold in `AGC_A`; restored whenever hardware switching is re-enabled, so probably something a Bluetooth-side step changes. | channel_change 6 |
| 0x3ff5c080 (`AGC_D`) | bit 0 | **Likely** hold: freezes the AGC or forces the receiver idle | channel_change 2 |
| | [7:6] | **Likely** set by `phy_wifi_enable_set(0)`: Wi-Fi receiver not in use | not used in M1 |
| 0x3ff5c0a0 | [31:24] | **Likely** the same RX gain offset for a second consumer (**Guess**: the 802.11b receiver) | channel_change 7.2 |
| 0x3ff5c0d0 | [16:9] | **Likely** RX gain offset for Bluetooth reception | channel_change 7.2 |
| 0x3ff5c400 | [14:13] | **Likely** TX digital filter (pulse shaping) select: 3 normal, 1 for channel 14 | channel_change 9 |
| 0x3ff5c450 (`BW_A`) | [3:2] | **Likely** 0 in 20 MHz, 3 in any 40 MHz configuration. **Guess**: enables for the two half-band paths. | bandwidth 1 |

#### OFDM receiver (`NRX`, 0x3ff5cc00)

| Address | Fields | Meaning | Spec |
|---------|--------|---------|------|
| 0x3ff5cc0c (`BW_B`) | bit 0 | **Likely** which half of the 40 MHz channel holds the primary 20 MHz: 1 when the secondary is below (so the primary is the upper half) | bandwidth 1 |
| 0x3ff5cc10 + 8k, +4 | | **Likely** coefficients of spur filter k, written by ROM-table entry 24 from a 9-entry table chosen by the spur's position between two subcarriers | spur (inside the ROM entry) |
| 0x3ff5cc48 | [23:0] | **Likely** sampling-to-carrier frequency ratio, `80 MHz / f` in fixed point. Lets the receiver turn a measured carrier offset into a sampling-clock offset, since both come from the same crystal. | spur 6 |
| | [28:24] | **Likely** number of fraction bits of that ratio | spur 6 |
| 0x3ff5ccb0 | 7 bits per spur | **Likely** subcarrier index of each spur, written by ROM-table entry 24 | spur (inside the ROM entry) |

#### Baseband top (`BB`, 0x3ff5d000)

| Address | Fields | Meaning | Spec |
|---------|--------|---------|------|
| 0x3ff5d000 (`BB0`) | bit 6 | **Likely** "20 MHz signal centred inside the 40 MHz digital path" for the receiver. The public ROM function that sets this same bit is `rom_bb_rx_ht20_cen_bcov_en`. | bandwidth 5 |
| | [28:23] | **Likely** a TX timing value in the same family as `TXD_A`: 30 at 20 MHz, 20 at 40 MHz | bandwidth 4 |
| 0x3ff5d008 (`BBSEL`) | bit 29 | **Likely** status: the Bluetooth baseband currently drives channel selection. When set, Wi-Fi only stores its channel and lets the hardware apply it. Always 0 in a Wi-Fi-only image. | channel_change 4 |
| 0x3ff5d014 | bit 13 | **Guess** enable of a notch slot 0 (same layout as the three below), unused by the library and so switched off | spur 3 |
| 0x3ff5d018, 0x3ff5d01c, 0x3ff5d020 | [12:0] | **Known** (arithmetic) spur frequency as a signed fraction of the 40 MHz sample rate: `offset_MHz * 4096 / 40` | spur |
| | bit 13 | **Likely** notch enable | spur |
| 0x3ff5d030 (`TXD_A`) | [9:0] | **Likely** TX timing delay in sample-clock ticks, 100 at 20 MHz, 135 at 40 MHz | bandwidth 4 |

#### MAC block (0x3ff73000, also 0x60033000)

| Address | Fields | Meaning | Spec |
|---------|--------|---------|------|
| 0x60033c00 | [31:0] | **Likely** free-running microsecond counter. Elsewhere the library reads it twice and compares the difference with timeouts such as 10000 (10 ms). The read at the start of a channel change is a leftover time stamp that nothing uses. | channel_change 1 |
| 0x60033c6c (`BW_C`) | bit 27 | **Likely** the MAC-side copy of "20 MHz frame inside a 40 MHz clocked baseband", set together with `BB0` bit 6. CedarMAC's own setup writes other bits of this word. | bandwidth 5 |

### 1.4 Registers outside the M1 specs, for orientation

Seen in ROM functions and in procedures not yet specified. All
**Likely**; none of this is normative.

| Address | What |
|---------|------|
| 0x3ff46094 | parallel bus force control: bit 0 forced mode, bit 1 strobe, then bus number, word index and a 9-bit value |
| 0x3ff460a8..0x3ff460b4 | read-back of the parallel bus words |
| 0x3ff460dc..0x3ff460e4 | results of the baseband DC/IQ estimator |
| 0x3ff4e050, 0x3ff4e05c | TX power detector and SAR ADC control |
| 0x3ff4e060 | [30:24] hardware rate code of the last transmitted frame; bit 1 arms background power tracking |
| 0x3ff4e080..0x3ff4e09c | eight SAR ADC results |
| 0x3ff5c074 | CCA overrides |
| 0x3ff5c860, 0x3ff5c87c | long-range receiver enables |
| 0x3ff5d03c, 0x3ff5d040 | baseband watchdog: reset enable, interrupt enable (bit 30), interrupt clear (bit 29) |
| 0x3ff5d044, 0x3ff5d050 | noise measurement gate and re-arm |

## 2. Internal I2C blocks

The analogue part of the radio is configured through a private serial
bus. A register is addressed by (block, host, register): "block" is the
device address of one analogue macro, "host" selects which internal bus
master reaches it. **Known**: ESP-IDF's public `regi2c` headers give
two of the pairs, `I2C_BBPLL` = block 0x66 on host 4 and `I2C_APLL`
= block 0x6d on host 3, which fixes the convention.

Access is through ROM-table entries 38 (read), 40 (write), 41 (read a
bit field msb..lsb) and 42 (write a bit field).

| Block | Host | What it is | Registers seen in the specs | Confidence |
|-------|------|------------|-----------------------------|------------|
| 0x62 | 1 | RF synthesiser: VCO and its calibration | reg 0 bit 7: tracking comparator active. reg 1: VCO tuning-capacitor code (what frequency memory word 0 [7:0] is written to). reg 2: second VCO setting, high nibble fixed, low nibble from calibration. reg 5: in tracking, bit 1 "capacitor code too high", bit 0 "too low"; during calibration the same register returns the capacitor code found. reg 7 bit 7: calibration finished. | **Likely** |
| 0x63 | 0 | RF synthesiser: fractional-N divider (sigma-delta modulator). `rom_write_rfpll_sdm` writes it. | reg 3, 4, 5: the 24-bit divider word, high to low byte. reg 0: control; written 7, then 0x17 after the divider bytes, so bit 4 latches the new value. | **Likely** |
| 0x64 | 0 | RF receive front end | reg 4 [3:0]: LNA tank capacitor code. reg 7 [3:0]: second-stage (VGA or mixer) capacitor code. | **Likely** |
| 0x66 | 4 | `I2C_BBPLL`, the baseband clock PLL | not written on the channel path | **Known** |
| 0x67 | 1 | baseband analogue: TX and RX channel filters | reg 1, 2: RX filter capacitor codes (bit 7 = **Guess** "use this code"). reg 3, 4: TX filter capacitor codes, [6:0]. reg 5..8: the same for Bluetooth. reg 9: bandwidth switch, 0x71 for 20 MHz, 0x31 for 40 MHz (bit 6 = narrow). reg 10: fixed 16. | **Likely** |
| 0x6a | 2 | bias and reference block; runs the RC time-constant calibration that yields `F[0..3]` | not written on the channel path | **Likely** |
| 0x6b | 2 | RF transmitter (PA driver and PA) | reg 1 [3:0] and reg 2 [3:0], [6:4]: three tuning-capacitor codes of the TX output network. reg 1 bits 6:5: fixed configuration bits (the `0x60`). | **Likely** |

## 3. Units and number conventions

### 3.1 Power, gain, noise

- **Known**: TX power values are in 0.25 dBm. ESP-IDF's public default
  table is built as `CONFIG_ESP_PHY_MAX_TX_POWER * 4` with the config
  value in dBm, clamped to 78, 72, 66, 60, 56, 52: 19.5, 18, 16.5, 15,
  14 and 13 dBm. Those are the datasheet's 802.11b, 6 Mbit/s ... MCS7
  output powers.
- **Known** (arithmetic): a regulatory limit code `n >= 6` lowers
  level 5 by `4 * (n - 5)` units, and the spec text calls that "n - 5
  dB", so gains are 0.25 dB per unit too.
- **Likely**: digital TX gains (`GT`, `DG`, TX attenuation) are signed
  8-bit, 0.25 dB per unit, 0 = full scale; the clamp -127..30 is
  -31.75..+7.5 dB.
- **Likely**: PA table gains are 0.25 dB relative to PA code 0x5f.
- **Likely**: noise floor is signed, 0.25 dBm: -392..-352 is
  -98..-88 dBm. The hardware field is 10 bits two's complement, so it
  can hold -128..+127.75 dBm.
- **Guess**: RX gain compensation bytes are also 0.25 dB.

### 3.2 Frequency

- **Known**: channel n (1..13) is centred at `2412 + 5*(n-1)` MHz and
  channel 14 at 2484 MHz. 0x96c = 2412, 0x9b4 = 2484.
- **Known**: the "channel code" is MHz above 2400: 12, 17, ... 72 for
  channels 1..13 and 84 for channel 14. Codes 0..84 cover the whole
  2400..2484 MHz band in 1 MHz steps, which is what Bluetooth needs
  (2402..2480).
- **Likely**: the frequency offset (`int16_t`) is in units of
  1/1024 MHz, about 0.98 kHz, at the carrier. Positive means tune
  higher. The synthesiser arithmetic in ROM-table entry 60 computes
  `4/3 * (f_MHz * 1024 + offset) / (crystal_MHz * 1024)`.
- **Likely**: the VCO runs at 4/3 of the carrier (3216 MHz for channel
  1). The divider word is `VCO / crystal - 32` as an 8.16 fixed-point
  number, so one step of its low byte is `crystal / 65536` at the VCO:
  610 Hz with a 40 MHz crystal, i.e. 458 Hz at the carrier.
- **Known**: crystal select 0, 1, 2 means 40, 26, 24 MHz.
- **Known** (arithmetic): spur offsets are in 0.1 MHz; notch
  coefficients are `offset * 4096 / 40 MHz`; 32 coefficient units are
  one OFDM subcarrier spacing (312.5 kHz).

### 3.3 Signedness and width

- Channel and bandwidth arguments arrive as 8-bit and are treated as
  signed. (**Known** from the specs)
- Register fields are replaced with the low bits of the value: a
  negative number is stored as two's complement of the field width.
  (**Known** from the specs)
- "Truncated to 8 bits" arithmetic wraps; "clamp" saturates.
  ROM-table entry 11 is `clamp(value, upper, lower)` (**Known**, it is
  four instructions in ROM).

### 3.4 Hardware rate codes and gain slots

**Likely**, from matching ranges and orderings with the public
`wifi_phy_rate_t` enumeration:

- The hardware reports and indexes TX rates with a 7-bit code,
  `rate * 4 + sub`. `rate` is the 5-bit value of `wifi_phy_rate_t`:
  0..7 are 802.11b (1, 2, 5.5, 11 Mbit/s long preamble, then short),
  8..15 are 802.11g in the order 48, 24, 12, 6, 54, 36, 18, 9 Mbit/s,
  16..23 are HT MCS0..7 with long guard interval, 24..31 with short
  guard interval. `sub` is a 2-bit qualifier; value 3 selects the
  40 MHz variant (**Guess** for the other three: 20 MHz and the
  duplicate/upper/lower forms).
- The table `m = {5, 3, 1, 0, 6, 4, 2, 0}` turns an 802.11g rate into
  the HT MCS with the same modulation and coding: 48 -> MCS5,
  24 -> MCS3, 12 -> MCS1, 6 -> MCS0, 54 -> MCS6, 36 -> MCS4,
  18 -> MCS2, 9 -> MCS0. (**Known** correspondence of modulations; 9
  Mbit/s has no HT twin and shares 6 Mbit/s' entry.)
- So the 17 rate classes of `spec/tx_power.md` are: 0..7 = MCS0..7 at
  20 MHz and the 802.11g rates mapped onto them; 8..15 = MCS0..7 at
  40 MHz; 16 = all 802.11b rates. (**Likely**)
- The sixteen registers 0x3ff4503c..0x3ff45078 form a table of 128
  four-bit entries indexed by that 7-bit code: register
  `0x3ff4503c + 4 * (rate div 2)`, field `4 * (rate mod 2) + sub`. The
  entry names one of the gain slots whose digital gain is in
  0x3ff46004/0x3ff46008. (**Likely**)

## 4. A channel change, end to end

For a reader who knows Wi-Fi radios but not this chip. Section numbers
refer to `spec/channel_change.md`. Everything in this section is
**Likely** unless marked.

**What the hardware offers.** The synthesiser is a fractional-N PLL
whose VCO has a switched-capacitor bank for coarse tuning. All analogue
settings are written over an internal I2C bus. Because Bluetooth hops
1600 times a second, the chip has a hardware sequencer that can replay
a fixed list of eleven I2C writes (divider bytes, VCO capacitor code,
latch strobes, receive-tank capacitor codes) on a trigger from the
baseband, taking the channel-dependent bytes from a small "frequency
memory" with one 12-byte record per MHz. At init the library calibrates
the VCO at every frequency and fills that memory. A Wi-Fi channel
change is then mostly "point the sequencer at another record and pull
the trigger".

**The stages, and why each exists.**

1. *Note the channel; flag the power loop* (step 1). The power detector
   reading in flight belongs to the old channel, so the next tracking
   pass is told to skip one measurement.
2. *Stop the AGC* (section 2). While the PLL is moving the receiver
   sees garbage. The detection threshold is pushed to its maximum, the
   AGC loop is stopped and held, so no false packet detection or gain
   run-away happens and the MAC can be restarted cleanly.
3. *Critical section*. The sequencer, the frequency memory port and
   the I2C masters are shared with interrupt-level code (Bluetooth,
   tracking). Selecting an address and then reading or strobing is not
   atomic.
4. *Retune* (sections 4 to 6). Take hardware triggering away from the
   baseband, apply any change of crystal frequency correction to the
   stored divider words, copy this channel's record into the Wi-Fi
   channel data registers, write the channel code and fire the
   sequence. Then check the VCO: a comparator in the synthesiser says
   whether the tuning voltage sits too high or too low for the
   capacitor code in use (the VCO drifts with temperature after the
   init calibration). If so, step the code by one, store it back in
   the memory so the correction is remembered, and fire again, up to
   12 times or until the direction reverses. Finally give triggering
   back to the baseband.
5. *Bandwidth* (`spec/bandwidth.md`). Only if it changed: baseband
   clocking for 20 or 40 MHz, the analogue channel filters' capacitor
   codes for the new corner frequency, which half is primary, and the
   TX timing constants that depend on the sample rate.
6. *Spur notches* (`spec/spur.md`). Harmonics of a board clock land at
   a different offset from the carrier on every channel, so the
   notches are re-aimed or switched off, and the receiver is told the
   new carrier frequency for its sampling-offset tracking.
7. *Per-channel calibration values* (section 7). Everything that was
   calibrated per channel at init is switched to this channel's
   values: noise floor, the DC-offset corrections in the top of the RX
   gain table, RX gain (RSSI) offset for the channel group, the TX
   output network's tuning capacitors, and the digital TX gain of each
   power level (which also applies regulatory per-channel limits).
8. *Channel 14 filter* (section 9). Japan's channel 14 has a tighter
   spectral mask and allows 802.11b only, so a narrower TX filter and
   a lower power ceiling are selected there and undone elsewhere.
9. *Reset the baseband* (section 8). Clears filter and state-machine
   history from the old channel.
10. *Restart the AGC* (section 2). Normal threshold, loop running.

**What is not done.** No calibration runs during a channel change. All
values come from the saved calibration block produced at init
(`spec/state.md`), which is why a channel change takes on the order of
a hundred microseconds rather than milliseconds (**Guess** for the
figure: the fixed delays add up to about 45 us per lock pass).

## 5. Modulations the PHY has to serve

The bandwidth configuration (`spec/bandwidth.md`) only chooses between
20 MHz and 40 MHz operation. Which modulation is on the air is a
separate matter:

| Modulation | Rates | Where it shows in these specs |
|------------|-------|-------------------------------|
| 802.11b (DSSS/CCK) | 1 to 11 Mbit/s | rate class 16; its own power index (init data 58..60) |
| 802.11g (OFDM) | 6 to 54 Mbit/s | rate classes 0..7, shared with HT20 by modulation |
| 802.11n HT20 | MCS0..7 | rate classes 0..7 |
| 802.11n HT40 | MCS0..7 | rate classes 8..15; bandwidth configurations 2 and 3 |
| Long range (LR) | 250 and 500 kbit/s | the "long range" flag of `spec/tx_power.md` 6; `phy_disable_low_rate`; registers 0x3ff5c860 and 0x3ff5c87c |
| Bluetooth | | channel data for the Bluetooth side, IFS and RX offsets |

Long range is Espressif's own modulation, selected in the Wi-Fi API
with `WIFI_PROTOCOL_LR`; its two rates are `WIFI_PHY_RATE_LORA_250K`
(0x29) and `WIFI_PHY_RATE_LORA_500K` (0x2a) in `wifi_phy_rate_t`
(**Known**, public headers). It is not a third channel width: it runs
in a normal 20 MHz channel, so a channel change treats it like any
other 20 MHz operation (**Likely**; nothing in the channel-change path
tests the flag except the rate-to-slot registers). What the PHY does
for it, as far as specified:

- with the flag set, the two hardware rate codes used for the LR rates
  are pointed at gain slot 7, the slot 802.11b uses, so LR frames go
  out at the 802.11b power (**Likely**, `spec/tx_power.md` 6);
- the receiver has separate enables for LR detection, which
  `phy_disable_low_rate` clears (**Likely**).

Open: whether bandwidth configuration 1 (40 MHz flag set, 20 MHz
analogue filter) has anything to do with LR. Nothing observed connects
them; mentioned only because both are unexplained corners (**Guess**).
The LR receive path (detection thresholds, the enable side) is not
specified yet; it belongs to the init work of M3.

## Additions from the init work

- 0x3ff45034 (`MC`) bit 17 is not "only ever cleared": ROM-table entry
  12 writes [17:8] as one field holding 0x200 + address and then
  clears bits 17:16 (`spec/init_defaults.md` 8).
- 0x3ff4e044 has a public name, `ANA_CONFIG_REG`
  (`soc/regi2c_defs.h`): [17:8] are per-block internal I2C enables,
  active low; bit 17 is the baseband PLL, bit 14 the audio PLL
  (**Known**).
