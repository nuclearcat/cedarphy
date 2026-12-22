# OFDM timing and bandwidth on the original ESP32

**22 December 2026 · Two ESP32-PICO-V3-02 boards, revision 3.1 · Channel 6**

Can a classic ESP32 send a complete 10 MHz OFDM frame by changing a
register? **Neither of the two controls tested here achieved that.**
The transmit front end can halve the spectrum. The radio still ends
the burst at about the original time.

At half rate the central 90% power span fell from **14.96 to 7.46 MHz**
on long frames, and the useful-symbol correlation peak moved from 3.2
to 6.4 µs. To measure both edges in one capture, we then sent 48-byte
frames. Their bursts lasted **96.33 µs**. A complete half-speed frame
would take **192 µs**. None of the 52 selected short bursts passed the
frame check sequence (FCS) after resampling.

![The measured spectra narrow by factors of two and four. The 48-byte bursts remain close to 96 µs. A grid shows which frames passed the checksum at each ratio.](tests/ofdm/results/2026-12-22.png)

[Measurements by setting](tests/ofdm/results/2026-12-22.csv) ·
[Build and repeat the experiment](tests/ofdm/README.md) ·
[Original register hypotheses](spec/narrowband.md#8-experiments-ranked)

## What the registers control

Experiments B and F in the narrowband investigation suggested two
different places to change the rate. The test started from the normal
20 MHz configuration and kept the RF channel, modulation and analogue
filter settings fixed.

| ESP32 field | Default | Observation |
|---|---:|---|
| `0x3ff00024[3:2]`, `BBCFG` | 0 | Codes 2 and 3 retained normal legacy OFDM timing. |
| `0x3ff450c4[19:0]`, A | 1,000,000 | Reducing A widened the spectrum at fixed B. |
| `0x3ff450c8[19:0]`, B | 1,000,000 | Reducing B narrowed the spectrum at fixed A. |
| `0x3ff450d0[30]` | 0 | Setting this bit bypassed the effect of the half-rate pair. |

**Digital width.** Codes 2 and 3 survived a baseband reset and read
back correctly. Both retained the 3.2 µs lag and 4 µs symbol cadence.
The nominal-clock decoder recovered 18/18 and 20/20 selected short
frames respectively. Forcing code 1 alone shifted the power centroid
by about −6 MHz relative to the receiver centre and left the lag at
3.2 µs. This last test deliberately omitted the rest of the HT40
channel configuration. The raw codes are distinct from CedarPHY's
[bandwidth configuration numbers](spec/bandwidth.md).

**Transmit ratio.** With bit 30 clear, the local waveform rate tracked
`r = B / A` approximately. At A = 900,000 and B = 1,000,000, the
long-frame span increased to 16.56 MHz and the lag fell to 2.875 µs.
With the terms reversed they became 13.48 MHz and 3.550 µs. At large
ratios the simple model breaks down. Halving A produced a 20.51 MHz
span and a strong additional correlation peak at 6.4 µs.

Two controls support the ratio interpretation. Setting both terms to
500,000 restored the 3.2 µs lag and 14/14 valid short frames. Keeping
A at 1,000,000 and B at 500,000 but setting bit 30 restored the same
lag and 35/35 valid short frames.

## What survived the rate change

Here A stayed at 1,000,000 and the bypass bit stayed clear. The span
and lag are medians from 1,400-byte frames. Burst duration comes from
48-byte frames. Both FCS columns count valid lab frames over selected
captures after software resampling. Lengths exclude the four-byte FCS.

| B/A | 90% span | Peak lag | 48-byte burst | 48-byte FCS | 120-byte FCS |
|---:|---:|---:|---:|---:|---:|
| 100% | 14.96 MHz | 3.200 µs | 96.60 µs | 68/68 | 30/30 |
| 99% | 14.80 MHz | 3.225 µs | 97.05 µs | 34/34 | 15/15 |
| 95% | 14.22 MHz | 3.375 µs | 97.05 µs | 34/34 | 0/14 |
| 90% | 13.48 MHz | 3.550 µs | 96.95 µs | 0/33 | 0/14 |
| 75% | 11.25 MHz | 4.275 µs | 96.79 µs | 0/18 | 0/16 |
| 50% | 7.46 MHz | 6.400 µs | 96.33 µs | 0/52 | 0/12 |
| 25% | 3.75 MHz | No stable 12.8 µs peak | 94.88 µs | 0/34 | 0/12 |

**The frame length matters.** At 98%, 15/15 selected 120-byte frames
passed. At 97%, 0/12 passed, while 15/15 of the 48-byte frames still
passed. In the other direction, 101% gave 16/16 short and 0/15 longer
frames. These are observations at the tested points. They do not
define a supported tuning range.

**A checksum can survive a shortened burst.** At 6 Mbit/s, the
[legacy OFDM format](https://pdos.csail.mit.edu/archive/decouto/papers/802.11a.pdf)
carries 24 data bits per 4 µs symbol following 20 µs of training and
SIGNAL. For both chosen lengths the last data symbol contains only
tail and pad. The FCS ends at 92 µs or 188 µs at the nominal rate.

At 95%, a uniform stretch would put the short frame's FCS at
`92 / 0.95 ≈ 96.84 µs`, close to the measured 97.05 µs burst. For
the longer frame the corresponding time is `188 / 0.95 ≈ 197.89 µs`,
beyond the measured 193.125 µs. This gives a timing explanation for
the difference on the slow side. It does not explain the failures
above unity or establish the internal buffering mechanism.

**A peak alone can mislead.** At half rate the cyclic prefix should
repeat every 8 µs. The normalised first harmonic of the lag product
was only 0.023 at that cadence, compared with 0.179 at 4 µs on the
baseline. The 120-byte half-rate bursts also ended at 192.4 µs,
about half of the expected 384 µs. The MAC reported TX success
throughout, including cases where the I/Q decoder recovered no frames.

## Tools and evidence

The [reverse-engineering workflow](analysis/README.md) and the bench
experiment answer different questions.

| Stage | Tools | Evidence |
|---|---|---|
| Inspect the pinned PHY library | Espressif Xtensa GNU `ar`, `ld`, `nm`, `objdump` and `readelf`, with [Python analysis scripts](analysis/) | Relocated disassembly, DWARF types, call sites and register accesses |
| Cross-check the static reading | Optional [headless Ghidra](analysis/ghidra.sh) | A second reading of individual functions |
| Trace behaviour on the host | CedarPHY's [Python Xtensa interpreter](analysis/emu/xtensa.py), [register model](analysis/emu/machine.py), [trace](analysis/emu/trace_orig.py) and [comparison](analysis/emu/compare.py) tools | Ordered register and internal-I2C accesses, delays and final state |
| Test the radio | ESP-IDF, esptool, standalone CedarPHY, CedarMAC and ESP-SDR | Register readback on the transmitter and independent RF samples on the receiver |
| Check the waveform | [pyserial capture](tests/ofdm/capture.py), [NumPy analysis](tests/ofdm/analyze.py) and a [fixed-format frame verifier](tests/ofdm/verify_short.py) | Spectrum, lag, cyclic-prefix cadence, burst duration, lab marker and FCS |

This experiment started from CedarPHY's existing register analysis.
The measurements above come from the boards. The emulator models
peripheral behaviour and cannot establish the emitted spectrum.

## How to repeat the measurements

Use a shielded enclosure or a suitably attenuated conducted path.
The [bench instructions](tests/ofdm/README.md) cover building both
applications, choosing the receiver gain and recording each case.

- **TX** used the [`ofdm` test role](tests/idf_radio/main/ofdm.c),
  standalone CedarPHY based on `d6fc585`, the components from
  [CedarMAC `7820711`](https://github.com/nuclearcat/cedarmac/tree/78207111f7853105476ef50ef00154e75831fe82/components)
  and ESP-IDF v6.1.1. It sent finite trains of 6 Mbit/s broadcast
  action frames on channel 6 (2437 MHz) and restored the original
  registers after each case.
- **RX** used [ESP-SDR `3ab3b65`](https://github.com/ESPARGOS/esp-sdr/tree/3ab3b65bb62f2d9427ee33c2c3b627427e729294)
  on a second board with its own 40 MHz crystal. The main sweep used
  40 MS/s, manual gain index 22 and a 30 MHz filter setting. An optional
  local energy trigger selected snapshots with quiet edges for the
  short-frame runs. Standard `CAP16` can collect the same measurements
  with fewer complete bursts per trial.
- **Cross-check** at 80 MS/s with a 48 MHz receiver filter gave 14.84,
  7.58 and 3.75 MHz for baseline, half and quarter rate respectively.
  The reported span is the 5th to 95th percentile of received power.
  It includes receiver response and noise.

The four measurement sets contain 2,514 snapshots. None clipped and
none of the 72 silent controls passed the selection criteria. The
receiver also saw intermittent energy near +14 MHz with TX idle. The
[selection rules](tests/ofdm/README.md#interpreting-captures) exclude
that signal before testing timing or checksums. The CSV lists sample
counts and medians per setting. Blank cells indicate unavailable or
inapplicable measurements.

The offline decoder checked the nominal rate and the programmed ratio.
At non-unity ratios with the converter active, no selected frame passed
at the nominal clock. The successful corrections relied on software
resampling of the captured I/Q. Snapshot gaps and selection prevent
estimating packet delivery rates. Native reception between two modified
modems, calibrated power, spectral-mask compliance and independent
control of FFT size or guard interval remain unverified.

## Open question

Which clock controls the duration of a complete transmission? A
working half-rate mode would need the slower waveform, a coherent
8 µs cadence, twice the burst duration **and** valid frames across
multiple lengths. The [clock experiments](spec/narrowband.md#8-experiments-ranked)
remain open. The measurements here cover only the width field and
transmit rate converter.
