# Narrower channel bandwidths (below 20 MHz): investigation report

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF; ROM addresses are
in the ESP32 ROM ELF (rev 0). Conventions and labels as in
`spec/glossary.md`.

This **investigation report** is non-normative. Sections 8a and 8b
include hardware results. The following labels describe the evidence.

- **Measured** applies to observations on the stated boards and setup.
- **Known**: read directly in the reference ELF, the ROM, an open
  source or a public header, or exact arithmetic; where it says
  "emulator" it was also reproduced with `analysis/emu/trace_orig.py`.
- **Likely**: strongly suggested by how a value is used.
- **Guess**: plausible, unverified.

The question: can the radio be run with a channel narrower than 20 MHz
(10 MHz or 5 MHz "half-clocked" and "quarter-clocked" OFDM as in
802.11j/p, or anything else narrower)? The original library offers
only the configurations of `spec/bandwidth.md`.

## 0. Short answer

- The original library contains **no** narrow-channel mode, no hidden
  bandwidth value, and no divider that it switches between 20 and
  40 MHz other than one 2-bit field (**Known**, sections 1 and 4).
- There is **no evidence of a designed-in 10 or 5 MHz mode**.
  On the pair in section 8b, raw width codes 2 and 3 left legacy
  6 Mbit/s timing unchanged. The TX ratio narrowed the spectrum to half
  or quarter width while the RF burst kept roughly its original length.
  Neither setting carried a complete time-scaled frame (**Measured**).
  The APB clock, converter dividers and PLL scaling remain untested
  candidates (**Guess**).
- The **analogue filters can be narrowed** by register writes, with
  certainty about the mechanism and uncertainty only about how far:
  the capacitor codes are 7 bits and the working codes sit near the
  middle of the range. The estimate is a lowest corner of 3 to 7 MHz
  depending on the chip, against 9.5 MHz nominal. A second, narrower
  filter configuration exists for Bluetooth and can be selected while
  the Wi-Fi baseband is in use (the original does so during
  calibration) (sections 2, 4).
- **Long-range mode is not a narrow-band mode** (**Likely**, section 5).
- **Centre frequencies between the 1 MHz steps are reachable** (the
  divider resolves 458 Hz); frequencies outside 2400..2484 MHz are a
  matter of VCO range, not of arithmetic (section 6).

Section 8 ranks the experiments; section 9 repeats the conclusion with
the reasoning.

## 1. Where the sample clock comes from, and what divides it

### 1.1 What the original writes

Every clock-related access the library makes, found by listing all
references to the DPORT, RTC-control and SYSCON regions and all
accesses to the baseband PLL block (**Known**):

| Where | What | Observed at |
|-------|------|-------------|
| `DPORT_WIFI_BB_CFG_REG` 0x3ff00024 bit 0 | baseband reset pulse | channel change 8 |
| same, bit 1 | at init, with bit 28 set first: cleared, set, cleared, set, cleared, set; cleared when the RF is closed | 0x400814fc..0x4008157d, 0x40080948..0x400809c9 |
| same, [3:2] | 0 for 20 MHz, 1 for any 40 MHz configuration; values 2 and 3 are never written | 0x400809d4..0x400809f6 |
| same, [3:2], second writer | sets the field to 1 when its argument is non-zero and does nothing otherwise (never clears); the replacement for `rom_bb_bss_bw_40_en` | 0x400d0544..0x400d0565 |
| `DPORT_CORE_RST_EN_REG` 0x3ff000d0 bits 1:0 (`DPORT_FE_RST`, `DPORT_WIFIBB_RST`) | pulsed for 1 us in the "reset RF digital" procedure | 0x400d3e04..0x400d3e79 |
| `RTC_CNTL_ANA_CONF_REG` 0x3ff48030 [31:27] | set at init (the header names bit 31 `RTC_CNTL_PLL_I2C_PU` and bit 30 `RTC_CNTL_CKGEN_I2C_PU`); bits 31, 30, 28, 27 cleared on close | 0x40081c1c..0x40081c77, 0x40080948 |
| `SYSCON_SYSCLK_CONF_REG` 0x3ff66000 bit 10, `SYSCON_CLK_320M_EN` | set at init and by the ADC-noise procedure; never cleared by the library | 0x40081c1c, 0x400d494c..0x400d4ab1 |
| front end 0x3ff460a0 [17:16], [15:14] | TX and RX sample clock gates (ROM-table entries 15, 16) | 0x400800e0, 0x4008011c |
| front end 0x3ff460a0 bit 24 | set at init | 0x400d3688..0x400d3736 |
| `I2C_BBPLL` (block 0x66, host 4) register 12, `I2C_BBPLL_BBADC_CAL_7_0` | written 0 | 0x40081c1c |
| `I2C_BBPLL` register 10 | read; [5:4] (`I2C_BBPLL_BBADC_DIV`) replaced by 1; written back | 0x40084154..0x40084426 |
| `I2C_BBPLL` register 11 | read; bit 0 (`I2C_BBPLL_DIV_DAC`) cleared; written back. Bit 1 `DIV_CPU`, [6:5] `BBADC_DCM` and bit 7 `ENDIV5` are kept as found | same |
| `I2C_BBPLL` register 8 | written 0x21: `BBADC_DELAY1..4` = 1, 0, 2, 0 | same |
| `I2C_BBPLL` register 9 | read; [3:0] replaced by 4 (`BBADC_DELAY5` = 0, `BBADC_DELAY6` = 1); [7:4] (`I2C_BBPLL_BBADC_DSMP`) kept as found | same |
| `I2C_BBPLL` register 2 bit 7, register 5 [2:0] and [7:6] | only with crystal select 1 (26 MHz): `OC_LREF` <- 1, `OC_DCUR` <- 0, `OC_BW` <- 1 | 0x40083148..0x4008318f |
| `I2C_BBPLL` register 5 [2:0] and [7:6] | changed temporarily and restored by the two spur-measurement procedures | 0x400d5898.., 0x400d5a40.. |

The field names are the public ones of `soc/regi2c_bbpll.h`; the
header gives names only, no descriptions.

The init sequence at 0x40084154 was reproduced in the emulator
(**Known**): with register 10 reading 0x41, 11 reading 0x5e and 9
reading 0x00 it writes 0x51, 0x5e and 0x04.

**Meaning (not normative).**

- A 40 MHz channel differs from a 20 MHz one, as far as clocks go, in
  `BBCFG[3:2]` and nothing else: no PLL field, no ADC or DAC divider
  and no clock gate is touched by the bandwidth procedure (**Known**,
  `spec/bandwidth.md` and the table above). So the ADC and DAC run
  at one rate in both modes and the doubling is done in the digital
  path, by decimation and interpolation (**Likely**).
- `BBCFG[3:2]` is a 2-bit field of which half the code space is
  unused (**Known**). Whether 2 or 3 select a third rate, repeat 0 or
  1, or do something else cannot be told from software (**Guess**).
  For legacy TX measurements see experiment B in section 8b.
- The test-tone generator's step is 1/4096 (or 1/1024) of 160 MHz per
  MHz of tone frequency (**Known** arithmetic in `rom_start_tx_tone`,
  0x400036b4, and its replacement at 0x400d0318: step =
  `f * 128 / 5` with 12 bits or `f * 32 / 5` with 10). So the
  transmit DAC path is clocked at 160 MHz (**Likely**). The spur
  notches are expressed against 40 MHz and the tracking ratio against
  80 MHz (`spec/spur.md`) (**Known** arithmetic), so the receive
  digital path works at 40 and 80 MHz (**Likely**). These are 320 MHz
  divided by 2, 4 and 8; `SYSCON_CLK_320M_EN` by its public name
  gates a 320 MHz clock, which the PHY switches on (**Known** that it
  sets the bit).
- `BBADC_DIV`, `DIV_DAC`, `BBADC_DCM` and `BBADC_DSMP` are, by
  their public names, an ADC clock divider, a DAC clock divider and
  two further ADC settings (**Guess**: a decimation or duty-cycle
  mode, and a sampling divider or sampling delay). The library forces
  the first two to fixed values (1 and 0) and inherits the other two
  from the clock code. ESP-IDF's clock code
  (`clk_ll_bbpll_set_config`) writes register 9 = 0x84 and
  register 11 = 0x43 for a 320 MHz PLL, and 0x74 and 0xc3 for 480 MHz
  (**Known**). So with the PLL at 480 MHz the Wi-Fi sample rates are
  kept the same through `ENDIV5` and `DSMP` = 7 instead of 8
  (**Likely**: these two select a division by 3 instead of by 2
  somewhere between the PLL and the converters; the encoding is not
  known).
- What each divider value does to the converters is **not known**. If
  `DIV_DAC` = 1 halves the DAC clock and `BBADC_DIV` = 2 or 3
  halves the ADC clock, they are the analogue half of a half-rate
  mode; alone, with the digital side unchanged, they would more
  probably drop every second sample than narrow the signal
  (**Guess**).

### 1.2 The digital baseband and the APB clock

- **Known** (CedarMAC, `components/cedarmac/radio_phy.c`): "The
  original ESP32 shares the APB clock with its modem. The radio needs
  80 MHz", which is why it holds an `ESP_PM_APB_FREQ_MAX` lock while
  the PHY is on.
- **Known** (ESP-IDF, `rtc_clk.c` for esp32): the APB clock is
  80 MHz whenever the CPU runs from the PLL, and equals the CPU clock
  when the CPU runs from the crystal, which can be divided
  (`SYSCON_PRE_DIV_CNT`): 40, 20, 10 MHz and lower with a 40 MHz
  crystal. `rtc_clk_cpu_freq_set_config_fast` switches to the crystal
  without switching the PLL off.
- **Guess**: if the digital baseband and MAC are clocked by APB, then
  APB = 40 MHz is a half-clocked modem and APB = 20 MHz a
  quarter-clocked one: every digital rate, the symbol time and the MAC
  timers scale together, which is exactly how 802.11j/p derive their
  10 and 5 MHz modes from the 20 MHz one. The synthesiser is not
  affected, because it takes the crystal directly (**Likely**: its
  divider word is computed from the crystal frequency,
  `spec/synthesiser.md`).
- Against it (**Guess**): the converters would still run from the
  320 MHz tree, so the hand-over between converter and baseband may
  only work at the designed ratio; the six `BBADC_DELAY` fields the
  library sets look like timing trims for that hand-over. Espressif's
  documentation requires APB on the PLL for Wi-Fi (recalled from the
  ESP32 Technical Reference Manual, clock chapter; not re-read for
  this report).
- Either result is informative. If the signal halves in width the
  mechanism is found; if the radio keeps working at 20 MHz the
  baseband is on its own PLL-derived clock and only the PLL can scale
  it; if it stops, the dividers of 1.1 are the next thing to match.

### 1.3 The baseband PLL itself

- **Known** (ESP-IDF `clk_tree_ll.h`): the PLL multiplication is
  programmable through `OC_REF_DIV` (4 bits), `OC_DIV_7_0`,
  `OC_DIV_10_8` and `OC_LREF`. The public table has six rows:

  | Crystal | PLL | `div_ref` | `div7_0` | `div10_8` | `lref` | `dcur` | `bw` |
  |--------:|----:|--:|--:|--:|--:|--:|--:|
  | 40 | 320 | 0 | 32 | 0 | 0 | 6 | 3 |
  | 26 | 320 | 12 | 224 | 4 | 1 | 0 | 1 |
  | 24 | 320 | 11 | 224 | 4 | 1 | 0 | 1 |
  | 40 | 480 | 0 | 28 | 0 | 0 | 6 | 3 |
  | 26 | 480 | 12 | 144 | 4 | 1 | 0 | 1 |
  | 24 | 480 | 11 | 144 | 4 | 1 | 0 | 1 |

- No formula from these fields to the frequency was derived. The 26
  and 24 MHz rows show a reference of 2 MHz (26 / 13, 24 / 12)
  (**Likely**). A larger divider value goes with the lower output
  frequency in every pair of rows (**Known** from the table), so the
  field is not a plain multiplier of the output.
- Everything derived from this PLL scales with it: CPU, APB, UART
  baud rates, the MAC's timers and the radio's sample clocks. The
  carrier does not (**Likely**, as above). A PLL running at a fraction
  `k` of nominal therefore gives a channel of `20 * k` MHz with
  everything else consistent. Which values of `k` the PLL can lock
  to is not known (**Guess**: a VCO seldom covers more than about
  +/- 20 %, so 0.5 is improbable by this route, 0.8 conceivable).
- Two "wrong row" settings follow from the table without knowing the
  formula (**Known** arithmetic, if the PLL locks): the 24 MHz row on
  a 26 MHz crystal gives 26/24 = 1.083, the 26 MHz row on a 24 MHz
  crystal 0.923. Neither is useful on the 40 MHz boards at hand.
- Mixing the two PLL frequencies with the other's post-dividers
  (`ENDIV5`, `DSMP`) would scale the sample clocks by 2/3 or 3/2
  if those fields are what 1.1 supposes (**Guess**): 13.3 MHz or
  30 MHz channels. The CPU and APB clocks may or may not follow,
  depending on where `ENDIV5` sits.

### 1.4 A sample-rate ratio in the transmit front end

- **Known** (ROM, `rom_phy_freq_correct`, 0x40004b44, ROM-table entry
  62, called by the library at 0x400d9384 with (1, frequency offset)):
  with its first argument true it writes 0x3ff450c4 [19:0] = 1 000 000
  and 0x3ff450c8 [19:0] = 1 000 000 + `2 * offset / 5`, clears
  0x3ff450d0 bit 30, sets `TXD_A[9:0]` and `TXD_B[8:0]` to 250, and
  writes `2 * offset / 5` into 0x3ff5c850 [8:0] and 0x3ff5cc98 [9:0]
  with a code in 0x3ff5c850 [14:9] (2 when the value is above 100, 61
  when below -100, else 31). With the argument false it zeroes the
  delay and offset fields and sets 0x3ff450d0 bit 30.
- **Known**: the library's TX front-end init (0x40081040..0x400810eb)
  writes 1 000 000 to both 0x3ff450c4 and 0x3ff450c8 as whole words
  and clears 0x3ff450d0 bit 30.
- **Known** arithmetic: the offset unit is 1/1024 MHz; at 2.44 GHz that
  is 0.4 parts per million, and 2/5 = 0.4. So the second number is
  "one million plus the crystal error in ppm".
- **Likely**: 0x3ff450c4 and 0x3ff450c8 are the two terms of a
  sample-rate conversion ratio for the transmitter (a crystal that is
  off in frequency is also off in sample rate, since both come from
  the same crystal), and 0x3ff450d0 bit 30 bypasses the converter (the
  glossary already reads that bit as "front-end TX delay bypassed").
  0x3ff5c850 (802.11b receiver block) and 0x3ff5cc98 (OFDM receiver)
  take the same correction for reception, as 9- and 10-bit ppm values.
- **Guess**: the transmit ratio is 20 bits against 20 bits, so in
  principle it can express 1:2. Whether the converter was built for
  anything but ratios within a few hundred ppm of 1 is unknown; the
  receive side has only a few hundred ppm of range, so this could at
  best narrow the transmitter. See experiment F in section 8b for
  measured limits of this approach.

### 1.5 ROM versions that write somewhere else

**Known**: the ROM's own `rom_bb_bss_cbw40_dig` (0x40003bac) and
`rom_bb_bss_bw_40_en` (0x4000401c) write field [3:2] of 0x3ff20c04,
and `rom_cbw2040_cfg` and `rom_bb_tx_ht20_cen` write bit 27 of
0x3ff20c6c, not the addresses the library uses (0x3ff00024,
0x60033c6c). **Likely** the ROM was written for an earlier register
map and these are dead on production silicon, which is why the library
replaces them. They add no bandwidth value: the same 2-bit field and
the same single bit.

## 2. The analogue filter

### 2.1 Codes and formula

Block 0x67 on host 1 (`spec/bandwidth.md` section 3). **Known**, from
the RC calibration at 0x400d7908..0x400d7ba1, reproduced in the
emulator for three calibration results:

- The calibration result `r` is 6 bits (block 0x6a, host 2, register
  5, bits 5:0), kept at 0x3ffb00a8. The calibration is run with a
  setting that depends on the crystal (block 0x6a register 4 [7:4] =
  11, 7 or 6 for 40, 26 or 24 MHz), so `r` measures the chip's RC
  product against the crystal (**Likely**).
- With `X = r + 56` and integer division throughout:

  | Code | Formula | Clamp | Stored at |
  |------|---------|-------|-----------|
  | `F[0]`, TX 20 MHz | `(X * 750 / P20 - 57) / 10` | 2..127 | 0x3ffb00ac |
  | `F[1]`, RX 20 MHz | `(X * 750 / 95 - 57) / 10` | 14..127 | 0x3ffb00ad |
  | `F[2]`, TX 40 MHz | `(X * 620 / P40 - 57) / 10` | 2..127 | 0x3ffb00ae |
  | `F[3]`, RX 40 MHz | `(X * 620 / 195 - 57) / 10` | 14..127 | 0x3ffb00af |
  | Bluetooth, two copies | `(X * 400 / 30 - 57) / 10` | 2..127 | 0x3ffb00b0, 0x3ffb00b1 |

  `P20` and `P40` are two bytes of initialised data, 95 at
  0x3ffb002d and 195 at 0x3ffb002c. The receive formulas use the
  constants 95 and 195 directly. So the transmit corner is a
  parameter of the original and the receive corner is not.
  Emulator check: `r` = 11 gives `F[0]` = 47 and a Bluetooth code of
  83; `r` = 56 gives 82 and 127 (clamped).
- What is written: TX registers 3 and 4 take `F - 2` and `F`; RX
  registers 1 and 2 take `(F[1] + 10) | 0x80`; Bluetooth registers 7,
  8 and 5, 6 take `code - 2` and `code` (0x40084080..0x40084115).
  The TX fields are bits 6:0 (they are written with that mask by the
  procedures of 2.3); the RX code is 7 bits under the flag bit 7.

**Meaning (not normative).**

- 95, 195 and 30 are **Likely** the corner frequencies in 0.1 MHz:
  9.5, 19.5 and 3.0 MHz. The first two are just under half the
  channel width. The Bluetooth figure is less certain: only the
  quotient `K / corner` is observable in a code, and reading "30" as
  3.0 MHz assumes `K` = 400 is the right constant for whatever
  configuration the Bluetooth registers drive.
- Inverting the formula gives the corner a code would produce:

      corner = K * X / (10 * code + 57)        (0.1 MHz)

  This is an extrapolation of a fit (**Guess** outside the range the
  original uses). The fit is not one physical law: `K` is 750 around
  code 60 and 620 around code 22, so the constant drifts by about 20 %
  across the code range, and register 9 changes between the two
  (0x71 and 0x31). Treat the numbers below as +/- 20 %.

### 2.2 How narrow the Wi-Fi filter registers can go

**Known** arithmetic on the formula above, **Guess** as a prediction
of the hardware:

| `r` | nominal 20 MHz code | corner at code 127 | code for 4.75 MHz |
|----:|----:|----:|----:|
| 0 | 38 | 3.2 MHz | 82 |
| 16 | 51 | 4.1 MHz | 108 |
| 32 | 63 | 5.0 MHz | 133, out of range |
| 48 | 76 | 5.9 MHz | out of range |
| 63 | 88 | 6.7 MHz | out of range |

- A 10 MHz channel wants about 4.75 MHz (half of 9.5). With the Wi-Fi
  registers that is inside the code range only for chips with `r` up
  to about 28. A 5 MHz channel (about 2.4 MHz) is out of range for
  every `r`.
- The two boards at hand have `r` = 38 (section 8a): code 127 gives
  about 5.3 MHz, and 4.75 MHz is out of range.
- A filter that is wider than ideal does not prevent a narrow mode
  from working. On transmit the signal is band-limited digitally and
  the analogue filter only removes converter images; on receive a
  wide filter costs adjacent-channel rejection and some dynamic
  range, not sensitivity (general radio practice).

### 2.3 The original already uses narrower transmit codes

**Known**:

- Continuous-transmit test mode (0x400d3ad0..0x400d3b55, undone at
  0x400d3b60..0x400d3ba9, selected at 0x400d3bb4): TX registers 3 and
  4, bits 6:0, are set to `F[0] + 22` and `F[0] + 24` in 20 MHz mode,
  `F[2] + 18` and `F[2] + 17` in 40 MHz mode. The public header
  `esp_phy_cert_test.h` describes a continuous mode
  (`esp_phy_tx_contin_en`) as "for certification testing"; that this
  procedure is what stands behind it is **Likely**.
- Channel 14 (0x400d47b4..0x400d48a1): the fixed codes 0x4c and 0x4e
  (76, 78), not derived from `r`, together with TX digital filter
  select 1 in 0x3ff5c400 [14:13]. An oddity: every other filter code
  follows the calibration.

**Meaning (not normative).** By the formula, `F[0] + 24` is a corner
of about 7 MHz for a mid-range chip and code 78 about 8 MHz
(**Guess**, +/- 20 %). So codes 15 to 25 above nominal are in
production use and behave; codes up to 127 are untested territory but
the same mechanism (**Likely**).

### 2.4 The Bluetooth filter and how it is selected

**Known**:

- Block 0x67 has a second set of code registers, 5..8, loaded with the
  Bluetooth code, and three registers set once at init: 11 = 0x61,
  12 = 0x10, 15 = 0xea (0x40084080).
- The parallel-bus sequence memory is loaded at init
  (0x400d0064..0x400d0306) from tables at 0x3f400000..0x3f400063:
  RX-on, RX-off, TX-on, TX-off, PA-on and PA-off sequences for Wi-Fi,
  and RX-on and TX-on sequences of their own for Bluetooth. Each
  entry carries a 9-bit bus word in bits 17:9. The Wi-Fi and Bluetooth
  sequences differ in exactly one bit: RX-on second entry 0x001713ff
  against 0x001717ff (bus word 0x189 against 0x18b), TX-on second
  entry 0x0014f9ff against 0x0014fdff (0x07c against 0x07e). The
  Wi-Fi values are the ones the ROM forces for bus 1, word 1 in
  `rom_pbus_xpd_rx_on` (0x189) and `rom_pbus_xpd_tx_on` (124).
- So bit 1 of parallel-bus word (1, 1) is set for Bluetooth and clear
  for Wi-Fi, on receive and on transmit.
- The original sets that bit by hand while using the Wi-Fi baseband's
  estimator: the receive DC calibration for Bluetooth
  (0x400d1330..0x400d155f) saves block 0x67 register 15 [2:0], zeroes
  it, forces bus word (1, 1) to its current value OR 2 with
  `rom_pbus_rd` and `rom_pbus_force_test`, runs the same DC
  calibration as for Wi-Fi, and restores register 15.

**Meaning (not normative).**

- **Likely**: bit 1 of bus word (1, 1) puts the baseband analogue
  section into its Bluetooth configuration, in which the filter takes
  its codes from registers 5..8 and uses the settings of registers
  11, 12 and 15.
- **Guess**: register 15 [2:0] (2 in normal use, 0 for the DC
  calibration) offsets the filter's centre for Bluetooth's low
  intermediate frequency, and 0 makes it a low-pass around DC, which
  is what a DC measurement and a Wi-Fi-style zero-IF signal both need.
- **Guess**: with that bit set and register 15 [2:0] = 0 the Wi-Fi
  baseband sees a low-pass of about 3 MHz at the nominal Bluetooth
  code (if "30" is the corner), or about 5.6 MHz (if the Bluetooth
  codes act on the same law as the 20 MHz ones: 750 * 30 / 400). At
  code 127 the two readings give 1.7..3.6 MHz and 3.2..6.7 MHz over
  the range of `r`. Either way it is the candidate filter for a
  5 MHz channel, and possibly a better fit for 10 MHz than the Wi-Fi
  registers at their limit.
- Usable in normal operation by setting the same bit in the Wi-Fi
  RX-on and TX-on sequences; in a reimplementation those tables are
  ours to write. What else the bit changes (gain, bias, ADC mode) is
  not known (**Guess**: possibly a lot; Bluetooth needs far less
  bandwidth and linearity).

## 3. ADC, DAC and digital filter settings

Collected from the init paths; none of these is rewritten by the
bandwidth code. All **Known** as writes, meaning as labelled.

| Register | Written | Meaning |
|----------|---------|---------|
| `I2C_BBPLL` 8, 9, 10, 11, 12 | section 1.1 | ADC timing, ADC and DAC clock division (**Likely** by name) |
| 0x3ff460a0 [17:16], [15:14], bit 24 | section 1.1 | TX and RX sample clock gates (**Likely**); bit 24 **Guess** a master enable |
| 0x3ff46048 [15:8] | 0xa4 at 0x40081040 | unknown front-end constant |
| 0x3ff4604c [15:8] | 0xc8 at 0x400d3688 | unknown front-end constant |
| 0x3ff460b8 bit 29 | set at 0x400d3688 | selects the 12-bit form of the tone step (**Known** from `rom_start_tx_tone`) |
| 0x3ff450c4, 0x3ff450c8, 0x3ff450d0 bit 30 | section 1.4 | TX sample-rate ratio and bypass (**Likely**) |
| 0x3ff5c400 [7:0], [14:13], [18:16] | 0xa5 and 3 at 0x400813c0; [14:13] = 1 on channel 14; [18:16] cleared at 0x40081040 and 0x400d9384 | [14:13] TX digital filter select (**Likely**, glossary). Values 0 and 2 are never written. The rest unknown |
| `BW_B` 0x3ff5cc0c | whole word 0x001241fc at 0x400813c0 | bit 0 as in `spec/bandwidth.md`; bits 21, 22 in section 4 |
| 0x3ff5cd04, 0x3ff5cd08 | 0x51510556 each at 0x400813c0 | unknown OFDM receiver constants; [2:0] cleared by a procedure of section 4 |
| 0x3ff5c85c [3:0], 0x3ff5ccb8 [31:29] | 0 and 1 at 0x40082f14..0x40082f49 | **Guess** frequency-tracking setup of the 802.11b and OFDM receivers |

No register was found whose values read as a decimation or
interpolation ratio. That does not show there is none: most of the
init constants above are opaque words (**Known** that they are
opaque).

## 4. Unused and test paths that touch bandwidth, rate or clocking

"Unused" means: no caller inside the library, and not called by the
open code that was read (ESP-IDF `esp_phy`, CedarMAC). Some may be
called by Espressif's closed Wi-Fi and test libraries.

| Where | What it does | Relevance | Confidence |
|-------|--------------|-----------|------------|
| 0x400d943c..0x400d948f, no caller | writes `I2C_BBPLL` 8 = 0x21, 9 = 0x84, block 0x67 register 9 = 0x71, register 11 = 0x61 | an older init of the same registers; 0x84 is ESP-IDF's 320 MHz value for register 9. Nothing new | **Known** |
| 0x400d93d8..0x400d9435, no caller found | six 2-bit arguments into `I2C_BBPLL` 8 [7:0] and 9 [3:0] | a tuning hook for the six ADC delay fields; shows they were meant to be adjusted | **Known** (writes), **Likely** (purpose) |
| 0x400d0544..0x400d0565 (`rom_bb_bss_bw_40_en` replacement) | `BBCFG[3:2] <- 1` if argument non-zero | a "40 MHz capable" switch separate from the per-channel one; no third value | **Known** |
| `spec/bandwidth.md` configuration 1 | 40 MHz clocking, 20 MHz filters, "HT20 centred" bits | a 20 MHz signal in the 40 MHz path; the opposite direction from what is asked | **Known** |
| 0x400d2c8c..0x400d2d58, no caller | first flag: clears `BW_B` bits 21 and 22, or sets them and clears 0x3ff5cd04 [2:0] and 0x3ff5cd08 [2:0]; second flag: clears or sets 0x3ff5c074 bit 13 | **Guess**: switches a channel-estimate smoothing filter and a detection-merging option in the OFDM receiver. A digital filter, but not a bandwidth | **Known** (writes), **Guess** (purpose) |
| 0x400d3ad0, 0x400d3b60, 0x400d3bb4 | continuous-transmit filter narrowing, section 2.3 | proof that higher TX codes are used | **Known** |
| 0x400d47b4 | channel 14 filter, section 2.3 | the same | **Known** |
| 0x400d1330 | Bluetooth analogue mode under the Wi-Fi baseband, section 2.4 | the route to the narrow filter | **Known** (accesses), **Likely** (meaning) |
| 0x400d494c..0x400d4ab1 | powers the receive chain, sets `SYSCON_CLK_320M_EN` and 0x3ff460a0 bit 24, clears bit 7 of block 0x67 registers 1 and 2, runs a tone; undone on the other branch | runs the RX ADC as a noise source; shows which enables the ADC needs, and that bit 7 of the RX code registers is some kind of enable | **Known** (accesses) |
| `rom_start_tx_tone` 0x400036b4, `rom_start_tx_tone_step` 0x400035d0, `rom_stop_tx_tone` 0x40003f98, replacement at 0x400d0318 | one or two test tones, frequency in MHz or in steps of 160 MHz / 4096, with attenuation | measurement tool: a tone at a chosen offset through the TX filter | **Known** |
| `rom_loopback_mode_en` 0x400030f8, `rom_set_loopback_gain` 0x40003060, `rom_iq_est_enable` 0x40005514, `rom_dc_iq_est` 0x400055c8 | internal TX-to-RX loopback (block 0x67 register 0 bit 6) and the baseband power estimator | measurement tool: filter response on one board, no second board, almost nothing radiated | **Known** (ROM), **Likely** (use) |
| `rom_pbus_debugmode`, `rom_pbus_force_test`, `rom_pbus_rd`, `rom_pbus_workmode` | force and read parallel-bus words | how to set the Bluetooth-mode bit by hand | **Known** |
| `rom_set_rf_freq_offset` 0x40004ca8, `rom_rfpll_set_freq` 0x400047f8 | tune to any frequency in MHz plus an offset in 1/1024 MHz, with VCO calibration | section 6 | **Known** |
| `rom_phy_freq_correct` 0x40004b44 | section 1.4 | the sample-rate ratio | **Known** (writes) |
| `rom_clk_force_on_vit` 0x40003710 | bit 0 of 0x3ff5cc40 | by name, forces the Viterbi decoder's clock on; a clock gate, not a rate | **Known** (write), **Likely** (meaning) |
| `rom_chip_v7_rx_rifs_en` 0x40003d90, library twin at 0x400d2c20 | bit 0 of 0x3ff5c0f4 | 802.11n reduced inter-frame spacing reception; not a bandwidth | **Known** (write) |
| `rom_chip_v7_bt_init` 0x40004d8c | two field writes in block 0x6a (register 2 [5:4] = 2, register 0 [1:0] = 2) | bias settings for Bluetooth; nothing about filters | **Known** (writes) |
| `rom_bb_wdg_test_en` 0x40003b70 | baseband watchdog test | not relevant | **Likely** |
| 0x3ffb004f, one byte, global, zero-initialised | no code in the library reads or writes it | **Guess**: a leftover switch for running the Bluetooth analogue mode with the Wi-Fi baseband, whose users were compiled out | **Known** (unreferenced), **Guess** (purpose) |

Init-data bytes: none of the 128 bytes selects a bandwidth, a sample
rate or a filter corner (**Known** for the bytes `spec/init_data.md`
has traced; the others are not read by the library). Bytes 105 and
106 force a frequency offset (section 6).

Rates: the hardware rate code is 7 bits and the per-rate tables have
128 entries (glossary 3.4); the codes in use are 802.11b, 802.11g, HT
long and short guard interval, and the two long-range rates. No code
was found for a half-rate or quarter-rate OFDM set, and none would be
needed: a half-clocked modem sends the ordinary rate set at half
speed (**Known** from how 802.11j/p define it).

## 5. Long-range mode

**Known**:

- Enabled at 0x400d4ad4..0x400d4b29 and disabled at
  0x400d4b4c..0x400d4ba1 (`phy_disable_low_rate` is the exported name
  of the second): set or clear the long-range flag (0x3ffb0040), bits
  10 and 11 of 0x3ff5c860 and bit 11 of 0x3ff5c87c, then rewrite the
  per-rate TX power slots (`spec/tx_power.md` 6). A third procedure
  at 0x400d2968..0x400d29c8 writes the same three bits from one
  argument.
- Nothing else changes: no filter code, no clock field, no
  `BBCFG`, no synthesiser setting.
- 0x3ff5c860 and 0x3ff5c87c are in the block at 0x3ff5c800, where the
  library also reads the carrier-offset estimate for 802.11b rates
  (0x3ff5c83c, used when the rate code is below 8; the OFDM estimate
  comes from 0x3ff5cc88) (0x400d8d88..0x400d8dea).
- With the flag set the two long-range rate codes use the 802.11b
  gain slot.
- ESP-IDF's Wi-Fi guide: the raw rates are 1/2 and 1/4 Mbit/s, the
  sensitivity gain over 802.11b is "about 4 dB", and the mode is
  compared with "the traditional 802.11b mode" throughout.

**Meaning (not normative).**

- **Likely**: long range is a variant of the 802.11b direct-sequence
  waveform, received by the 802.11b receiver with extra detection
  logic switched on, and transmitted through the unchanged 20 MHz
  filters at the 802.11b power. Its occupied bandwidth is therefore
  that of 802.11b, about 22 MHz. The lower rates come from more
  spreading or coding per bit (1 Mbit/s divided by 2 and by 4), not
  from a narrower signal.
- Consistent with that (**Known** arithmetic): halving the bit rate at
  constant bandwidth is worth 3 dB, a quarter 6 dB; "about 4 dB" sits
  between.
- So long range gives no narrow channel. In a half-clocked modem it
  would simply become 125 and 250 kbit/s in 11 MHz (**Guess**).

## 6. Synthesiser: raster and range

**Known**:

- The divider word is 8.16 fixed point; one unit is `crystal / 65536`
  at the VCO and 3/4 of that at the carrier: 458 Hz with a 40 MHz
  crystal (`spec/synthesiser.md`).
- `rom_rfpll_set_freq(freq_MHz, crystal, offset, out)` computes the
  three divider bytes for any 32-bit frequency in MHz plus a signed
  16-bit offset in 1/1024 MHz. The integer byte is `N - 32` in 8
  bits, so `N` up to 287: with a 40 MHz crystal that is a VCO of
  up to 11.5 GHz. The arithmetic sets no limit near the band.
- `rom_set_rf_freq_offset(crystal, freq_MHz, offset)` does the whole
  job for an arbitrary frequency: divider, VCO calibration, wait.
- The library calibrates and stores 85 records, for 2400 + k MHz,
  k = 0..84 (or only the 14 Wi-Fi centres) (0x400d9934..0x400d9a6e),
  each by a full VCO calibration (0x400d95c8..0x400d966a). The
  frequency memory has 255 words, three per record, and the retune
  takes record `c` for channel code `c`.
- The records are written by software, word by word
  (`spec/synthesiser.md` 1). Nothing ties record `c` to
  2400 + c MHz except what init stored in it.
- The frequency-offset correction (`spec/synthesiser.md` 5) adds a
  signed amount to the divider word of every record. Its input is an
  `int16_t` in 1/1024 MHz; the intermediate `(9 * offset) >> 2` is
  truncated to 16 bits, which holds for offsets up to about
  +/- 14 500, that is +/- 14 MHz, with a 40 MHz crystal. It can be
  forced from init data bytes 105 and 106 (steps of 8 units, range
  +/- 1 MHz), and is set at run time by the procedure at
  0x400db160..0x400db1c9.
- That same procedure also passes the offset to
  `rom_phy_freq_correct` (section 1.4), which turns it into a
  sample-rate correction of `0.4 * offset` ppm.
- A procedure at 0x400db338 (with 0x400db22c..0x400db2cf) retunes to a
  channel code directly: any of the 85 records, not only the 14 Wi-Fi
  ones. Its argument is masked to 7 bits.

**Meaning (not normative).**

- **Between the 1 MHz steps: reachable** (**Known** for the divider;
  **Likely** for the whole loop). Two ways:
  - store a different divider word in a record. A shift of 0.5 MHz is
    1092 units with a 40 MHz crystal (**Known** arithmetic). The VCO
    capacitor code calibrated 0.5 MHz away is still right: records
    1 MHz apart are calibrated separately and the tracking loop moves
    the code one step at a time when needed (**Likely**).
  - the frequency offset. It was made for crystal error, so it also
    skews the sample rate: 512 units (0.5 MHz) would be read as 205
    ppm of crystal error (**Known** arithmetic), ten times what an
    OFDM link tolerates. A deliberate shift should therefore go into
    the records, not through the offset (**Likely**).
- A 10 MHz or 5 MHz channel plan on a 5 MHz or 2.5 MHz raster is thus
  no problem for the synthesiser.
- **Outside 2400..2484 MHz: not decidable from software.** The limit
  is the VCO's tuning range and, further out, the tuned loads of the
  LNA, the stage after it and the transmitter (4-bit capacitor codes
  fitted to the band, `spec/synthesiser.md` 3) and the board's
  antenna matching. A hint is available without transmitting: the 85
  calibrated capacitor codes are in the frequency memory (word 0
  bits 7:0). The code is 8 bits; how much of 0..255 the band uses,
  and the slope in MHz per code, give the range by extrapolation
  (experiment A). The receive-tank formulas map VCO codes 14..156 onto
  their whole 0..15 range (`spec/synthesiser.md` 3), which suggests
  the designers expected the band's codes to fall inside that span,
  leaving room on at least one side (**Guess**).
- A record can hold any frequency, so a chip whose VCO reaches 2500 or
  2390 MHz can be sent there by overwriting, say, record 84 or 0, or
  by `rom_set_rf_freq_offset` directly (**Likely**).
- Transmitting outside 2400..2483.5 MHz is outside the licence-exempt
  band in most countries; any such test belongs on a cable into an
  attenuator, not on an antenna.

## 7. State

Variables this report refers to. Meaning names follow
`spec/state.md` where it has them.

| Address | Type | Meaning | Initial | Symbol |
|---------|------|---------|---------|--------|
| 0x3ffb002c | uint8_t | TX corner parameter, 40 MHz (`P40`) | 195 | global |
| 0x3ffb002d | uint8_t | TX corner parameter, 20 MHz (`P20`) | 95 | global |
| 0x3ffb0040 | uint8_t | long range flag | 0 | global |
| 0x3ffb004f | uint8_t | unreferenced (section 4) | 0 | global |
| 0x3ffb0058 | uint32_t | calibration-done flags; bit 23: RC calibration and filter codes valid; bit 4: frequency records valid | 0 | global (saved calibration block) |
| 0x3ffb00a8 | uint8_t | RC calibration result `r` (block offset 0x50) | 0 | same block |
| 0x3ffb00aa | uint8_t | "40 MHz mode" flag (offset 0x52) | 0 | same block |
| 0x3ffb00ac..0x3ffb00af | uint8_t[4] | `F[0..3]` (offset 84) | 0 | same block |
| 0x3ffb00b0, 0x3ffb00b1 | uint8_t, uint8_t | Bluetooth filter codes (offsets 0x58, 0x59) | 0 | same block |
| 0x3ffb01a9 | uint8_t | crystal select (board parameter block offset 1) | | global |
| 0x3ffb01f6, 0x3ffb01f7 | uint8_t, int8_t | forced frequency offset enable and value (init data 105, 106) | | global |
| 0x3ffb02a8 | int16_t | frequency offset | 0 | global |

No file-local variable is involved.

## 8. Experiments, ranked

Ranked by information gained per unit of effort and risk. "SA" is a
spectrum analyser and "board B" a second, unmodified board. Results
for A are in section 8a and for B and F in section 8b.
Register writes use the ROM's internal-I2C accessors
(`rom_i2c_writeReg_Mask(block, host, register, msb, lsb, value)`,
also public as `esp_rom_regi2c_write_mask`) or plain stores. All of
them are undone by a reset; none writes flash or eFuse.

**A. Read-only survey (no RF, no risk).** After a normal init, read
and log:
- `r` (block 0x6a, host 2, register 5 [5:0], or the saved block) and
  `F[0..3]`, and block 0x67 registers 0..15;
- `I2C_BBPLL` registers 2, 3, 5, 8, 9, 10, 11; `BBCFG`;
  `SYSCON_SYSCLK_CONF_REG`; 0x3ff450c4, 0x3ff450c8, 0x3ff450d0;
- word 0 of all 85 frequency records.

Tells: whether a 4.75 MHz corner is inside the code range on these
chips (section 2.2); the actual divider and ADC settings in force at
160 and 240 MHz CPU; how much of the VCO code range the band occupies
(section 6). What could go wrong: nothing; reading the frequency
memory needs the select-then-read sequence inside the PHY critical
section.

**B. The unused digital width values.** On one board, after init on a
fixed channel: `BBCFG[3:2] <- 2`, then 3 (0x3ff00024 bits 3:2),
each followed by the baseband reset pulse (bit 0, 1 us). Transmit
beacons or raw frames at 6 Mbit/s.
- Observe on an SA: occupied bandwidth (16.6 MHz normal, 8.3 MHz if
  half rate) and burst length (a half-rate frame lasts twice as
  long). Without an SA: board B in monitor mode stops decoding a
  half-rate signal; two boards with the same setting should decode
  each other; burst length can be timed on board B from its
  channel-busy indication.
- Could go wrong: the value aliases 0 or 1 (nothing changes: then it
  is settled); the baseband stalls and the baseband watchdog fires
  (0x3ff5d03c, 0x3ff5d040); frames go out malformed. The TX delay
  fields and the filter stay at their 20 MHz values, so a working
  third rate may still need those adjusted before it decodes.

**C. Filter response on one board by loopback.** No second board and
almost nothing radiated. Use the path the original's own calibrations
use: `rom_loopback_mode_en(1)`, `rom_set_loopback_gain`, a tone
from `rom_start_tx_tone` at f = 1..20 MHz, power from
`rom_iq_est_enable` and `rom_dc_iq_est`. Sweep f for:
- the nominal codes (reference: TX and RX in cascade, so the -3 dB
  point should come out somewhat below 9.5 MHz);
- TX registers 3 and 4 [6:0] raised in steps to 127;
- RX registers 1 and 2 [6:0] raised in steps to 127 (keep bit 7);
- the Bluetooth configuration: `rom_pbus_debugmode()`, then
  `rom_pbus_force_test(1, 1, rom_pbus_rd(1, 1) | 2)`, block 0x67
  register 15 [2:0] <- 0, and registers 5..8 at their nominal code and
  at 127; back with `rom_pbus_workmode()`.

Tells: the real corner-versus-code law, replacing the extrapolation of
section 2.1, and whether the Bluetooth configuration is the 3 MHz
filter it appears to be. Could go wrong: the estimator's own
bandwidth or the loopback path may shape the result (compare against
the nominal sweep, not against an ideal); in Bluetooth mode the gain
may differ and need a different loopback gain. The tone step is
39 kHz, fine for this purpose.

**D. Half-clocking through the APB clock.** Two boards, both with
Bluetooth off, initialised normally on the same channel, calibrations
complete. Then on both: switch the CPU to the crystal at 40 MHz with
`rtc_clk_cpu_freq_set_config_fast` (PLL left running, so the
converters keep their clock), correct the console baud rate, and
exchange raw frames. Repeat with the crystal divided by 2 (APB
20 MHz).
- Observe: SA as in B (8.3 MHz, then 4.2 MHz); or simply whether the
  two boards hear each other while board B at normal clocking hears
  neither. Read 0x60033c00 against a CPU cycle counter to see whether
  the MAC's microsecond counter slowed down with APB.
- If it works, add the filters: TX and RX codes from C for 4.75 MHz,
  or the Bluetooth configuration for the 5 MHz case, and compare
  sensitivity (expect about 3 dB per halving) and adjacent-channel
  behaviour.
- Could go wrong: the radio simply stops (converter hand-over broken)
  or keeps working at 20 MHz (baseband not on APB); UART, timers and
  the FreeRTOS tick change speed and must be compensated or the test
  looks dead when it is not; the internal I2C master and the
  frequency sequencer run slower, so do all retuning before the
  switch; software timeouts in the MAC, written in real microseconds,
  expire early relative to stretched frames; the receiver's
  noise-floor and AGC constants were tuned for 20 MHz and may need a
  3 dB shift.

**E. Converter dividers.** One field at a time, normal clocking, then
again in combination with D: `I2C_BBPLL` register 10 [5:4]
(`BBADC_DIV`: 0, 2, 3 instead of 1), register 11 bit 0
(`DIV_DAC`: 1 instead of 0), register 11 [6:5] (`BBADC_DCM`),
register 9 [7:4] (`BBADC_DSMP`).
- Observe: for the DAC field, the SA (a halved DAC clock moves the
  images from multiples of 160 MHz to multiples of 80 MHz and, if the
  digital side does not follow, corrupts the signal); for the ADC
  fields, whether beacons from a normal AP are still received, the
  noise floor read-out, and the loopback tone of C (a tone sent at f
  and measured at 2f means the ADC rate halved under an unchanged
  baseband).
- Could go wrong: do **not** write register 11 bit 1 (`DIV_CPU`) or
  bit 7 (`ENDIV5`) in this step: by their names they belong to the
  CPU clock path and a wrong value can hang the chip until reset.
  Reception may just stop; restore the saved bytes.

**F. Transmit sample-rate ratio.** With 0x3ff450d0 bit 30 clear:
0x3ff450c4 = 1 000 000 and 0x3ff450c8 = 500 000, then the reverse
pair, then moderate ratios (900 000, 1 048 575). SA on the transmit
spectrum; or board B's reported carrier offset for the moderate
ratios. Could go wrong: nothing lasting; the likely result is a broken
or unchanged signal, and the receive side has no equivalent, so
success here narrows only the transmitter.

**G. Scaling the baseband PLL.** The method that scales everything
consistently, and the least known. With the CPU first moved to the
crystal: step `I2C_BBPLL_OC_DIV_7_0` a few counts either side of its
value, read the lock flags (`I2C_BBPLL_OR_LOCK1`, `OR_LOCK2`,
register 6), measure the result (move the CPU back to the PLL and
compare a timer against the RTC slow clock, or measure a UART bit on
a scope), and so map divider to frequency. Then run the radio at
whatever ratios lock. Separately, the 2/3 and 3/2 mismatch of
section 1.3.
- Observe: channel width = 20 MHz times the measured ratio; two
  boards at the same ratio should interoperate with no other change,
  because MAC timing scales too.
- Could go wrong: the PLL fails to lock and the CPU hangs when moved
  onto it (recover by reset, keep a watchdog armed); flash access at
  an unintended clock; a ratio of 0.5 is probably outside the VCO
  range. This is the only experiment with a real chance of needing a
  power cycle. No lasting damage is expected (**Guess**: nothing is
  written to non-volatile storage and the over-clocking direction can
  be avoided).

**H. Off-raster and out-of-band tuning.** Off-raster: add 1092 to
word 1 [23:0] of the record in use, retune, and check on an SA that a
tone from `rom_start_tx_tone` moved by 0.5 MHz (without an SA: two
boards shifted alike still talk, and board B unshifted does not).
Out of band, conducted only: `rom_set_rf_freq_offset(crystal, f, 0)`
for f from 2380 to 2520, reading "calibration finished" (block 0x62
register 7 bit 7) and the capacitor code found (register 5): the
range ends where the code saturates or calibration times out. Could
go wrong: emission outside the band if an antenna is attached; a
record left modified misleads later channel changes until re-init.

Suggested order: A and C first (one board, quiet), then B and D with
two boards, E and F as follow-ups to D, G last, H whenever a channel
plan needs it.

## 8a. Experiment A: results

Run 2026-12-20 with `tests/idf_radio` role `survey` on two
ESP32-PICO-D4 (revision 1.0, 40 MHz crystal), original PHY, receiver
held on in monitor mode on channel 6. All values **Known** for these
two chips; the conclusions drawn are labelled.

Filter:

| Item | Board 1 | Board 2 | Board 1, CPU at 240 MHz |
|------|--------:|--------:|--------:|
| `r` read back | 38 | 38 | 38 |
| `F[0..3]` | 68 68 24 24 | 68 68 24 24 | 67 67 23 23 |
| Bluetooth codes | 119 | 119 | 118 |
| block 0x67 registers 1..8 | ce ce 42 44 75 77 75 77 | the same | cd cd 41 43 74 76 74 76 |
| block 0x67 registers 9..15 | 71 10 61 10 00 ea ea | the same | the same |

- The formulas of 2.1 hold on hardware: `r` = 38 gives `X` = 94,
  `F[0]` = 68 and a Bluetooth code of 119; what is in the registers
  is `F - 2`, `F`, `(F[1] + 10) | 0x80` as stated.
- The 240 MHz run shows one less in every code: the calibration came
  out at 37 that time while the register reads 38 afterwards. So `r`
  has about one count of noise (2 % of the corner).
- For these chips (by the formula, **Guess** as a prediction of the
  filter): the Wi-Fi TX registers at code 127 give a corner of about
  5.3 MHz; the code for 4.75 MHz would be 142, out of range. So a
  10 MHz channel gets a filter about 12 % wider than ideal from the
  Wi-Fi registers, which is harmless (2.2). The Bluetooth registers
  sit at 119 of 127, so they have no room to go narrower: their
  nominal setting is the narrowest filter the chip has, about 3 MHz if
  "30" is read rightly (2.4).
- Register 13 reads 0 and register 15 reads 0xea like register 14
  (14 was not in the list of registers the original writes).

Clocks:

| Item | CPU 160 MHz | CPU 240 MHz |
|------|-------------|-------------|
| `I2C_BBPLL` registers 0..12 | 18 20 00 20 9a c6 01 00 21 84 10 42 00 | 18 20 00 1c 9a c6 01 00 21 74 10 c2 00 |
| APB clock reported | 80 MHz | 80 MHz |
| `BBCFG` | 0x10000002 | the same |
| `SYSCON_SYSCLK_CONF_REG` | 0x00002400 | the same |
| 0x3ff450c4, 0x3ff450c8 | 1 000 000 each | the same |
| 0x3ff450d0 | 0 | the same |
| 0x3ff460a0 | 0x01000000 | the same |
| 0x3ff5c400 | 0x0018e0a5 | the same |
| `BW_B` | 0x001241fc | the same |

- Registers 8, 9 [3:0], 10 [5:4] and 11 bit 0 hold what 1.1 says the
  original writes (0x21, 4, 1, 0). `BBADC_DCM` is 2 in both; between
  160 and 240 MHz only register 3, `BBADC_DSMP` (8 against 7) and
  `ENDIV5` differ, as ESP-IDF's clock code sets them.
- `BBCFG[3:2]` is 0 on a 20 MHz channel, bit 1 is left set and bit 28
  set, as 1.1 describes.
- The TX ratio pair is 1 000 000 : 1 000 000 with the bypass bit
  clear, so the ratio stage is in the path at 1:1 (**Likely**), which
  makes experiment F a clean test: any other pair should show.
- With the radio powered down (an idle station), block 0x67, block
  0x62, 0x3ff5c400, `BW_B` and `BBCFG` bit 1 read as zero, while
  `I2C_BBPLL`, block 0x6a, the front-end registers and the frequency
  memory read normally. Experiments must hold the radio on.

Synthesiser, word 0 [7:0] of the 85 records (2400..2484 MHz):

- Board 1: 0x6a at 2400 falling to 0x53 at 2484; board 2 the same
  end values, individual records differing by at most one; a second
  boot of board 1 differs by at most one in places.
- That is 23 codes for 84 MHz, about 3.7 MHz of carrier per code, and
  the band uses codes 83..106 of 0..255, inside the 14..156 span
  guessed in section 6.
- **Guess**: extrapolated in a straight line the code range would
  reach from below 2.0 GHz to above 2.7 GHz. A tuned circuit is not
  linear in its capacitor code and the rest of the radio is tuned to
  the band, so the honest reading is only that the VCO code is not
  what limits tuning a few tens of MHz outside 2400..2484.
- Word 0 [31:24] is 0xff in a few records and 0 in the rest; word 2
  changes in steps along the band (0x63c64644 to 0x63c64442), as
  `spec/synthesiser.md` 3 has it. Address 255, after the last record,
  holds a different arbitrary word on each board and boot.

For C, the interesting sweep is the Wi-Fi TX and RX codes up to 127
(expected about 5.3 MHz). The Bluetooth configuration has only its
nominal setting to offer.

## 8b. Experiments B and F on an isolated pair

**Measured, 2026-12-22.** On two ESP32-PICO-V3-02 revision 3.1 boards,
raw `BBCFG[3:2]` codes 2 and 3 retained 3.2 µs useful-symbol timing at
legacy 6 Mbit/s. With bit 30 of `0x3ff450d0` clear, the transmit
spectrum narrowed approximately in proportion to
`0x3ff450c8[19:0] / 0x3ff450c4[19:0]`. The half-rate setting reduced
the central 90% power span from 14.96 to 7.46 MHz. The 48-byte bursts
still lasted about 96 µs, half the time needed for a complete
half-speed frame. Setting bit 30 restored the original timing and width.

See [RESEARCH.md](../RESEARCH.md) for the register controls, spectrum,
frame lengths and checksum results. The [two-board test](../tests/ofdm/README.md)
describes how to repeat both experiments.

## 9. What is and is not possible

Stated plainly, with the confidence each part deserves.

- **Not available as shipped** (**Known**): the original library has
  no bandwidth setting below 20 MHz, no hidden value that selects
  one, and no code path that changes a converter or PLL divider for
  bandwidth. Its only rate switch is one 2-bit field with two values
  in use.
- **Not provided by long-range mode** (**Likely**): it is an 802.11b
  family waveform of 802.11b width.
- **Narrower analogue filtering is possible** (**Likely**, mechanism
  **Known**): the transmit and receive corners can be lowered by
  register writes, to somewhere between 3 and 7 MHz depending on the
  chip (**Guess** for the figures), and a still narrower Bluetooth
  configuration can be selected under the Wi-Fi baseband (**Likely**
  selectable; **Guess** what corner it has and what else it changes).
  On its own this does not make a narrow channel; it only filters a
  20 MHz signal harder.
- **A genuine 10 MHz or 5 MHz OFDM channel needs the digital sample
  clock slowed**, and whether the chip allows that is **not known**.
  The raw width codes and TX ratio alone failed this test on the pair
  in section 8b. The APB, converter dividers and PLL remain open.
- **If it works it will be ESP32-to-ESP32 only**, or to equipment
  that implements 802.11j/p style half- and quarter-clocking on
  2.4 GHz. Standard Wi-Fi devices will not see it. All timing
  (symbol, guard interval, slot, SIFS) stretches by the same factor;
  the data rates halve or quarter; the sensitivity improves by about
  3 dB per halving (**Known** from the standards and arithmetic).
- **Other ratios** are possible for the TX spectrum (section 8b).
  Scaling the entire modem and its timing remains an open question.
- **Centre frequency**: any, to within 458 Hz, inside the VCO's range
  (**Known** arithmetic; **Likely** in practice). A 5 MHz or 2.5 MHz
  raster for narrow channels is not a constraint. Outside
  2400..2484 MHz is undetermined and needs the measurement of
  experiment H.
- **For the reimplementation**: nothing here requires copying
  anything. Each mechanism is a register field with a public name or
  a table the reimplementation writes itself (filter codes, the
  parallel-bus sequences, the frequency records). A narrow mode would
  be an extension beyond the original's behaviour and so cannot be
  checked by `compare.py`; it would need its own on-air tests.

## 10. How this was checked, and open points

- The clock-related write list of section 1.1 comes from the
  inventory's register references plus a search of the decompiler
  output for every access to block 0x66; the init I2C sequence
  (0x40084154), with and without the 26 MHz branch, was run in the
  emulator and the traces agree with the table.
- The filter formulas of section 2.1 were run in the emulator
  (0x400d7908) with three seeds giving `r` = 11, 56 and 58; every
  code written matches the formulas, including the clamp at 127.
- ROM behaviour was read in the ROM ELF disassembly
  (0x40003000..0x40006674); the parallel-bus tables in the reference
  ELF's read-only data.
- Not checked by emulation: sections 2.3, 2.4, 4, 5 and 6 are read
  from the disassembly and decompiler output only.

Open:

- The meaning and encoding of `BBADC_DIV`, `DIV_DAC`,
  `BBADC_DCM`, `BBADC_DSMP` and `ENDIV5`; the PLL frequency
  formula.
- Which clock the digital baseband and the MAC run on.
- What bit 1 of parallel-bus word (1, 1) changes besides the filter,
  and what block 0x67 registers 9..12 and 15 mean bit by bit.
- Whether "30" in the Bluetooth code formula is a corner of 3.0 MHz.
- The VCO range.
- The ESP32 Technical Reference Manual's statement on the Wi-Fi clock
  was cited from memory and should be re-read.
