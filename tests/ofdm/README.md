# Two-board OFDM timing test

[Experiments B and F](../../RESEARCH.md)
use one original ESP32 as a transmitter and a second as a burst I/Q receiver.
The test isolates a raw digital width field and a TX sample-rate ratio. It
leaves the production channel API unchanged.

Use an isolated RF bench with a shielded enclosure or a suitable attenuated
conducted path. Keep the receiver below clipping. The transmitter boots idle.
Each explicit command requests one finite train of broadcast vendor action
frames. There is no association, ACK or retransmission. The hardware remains
in a 20 MHz channel configuration on channel 6 (2437 MHz). The programmed
legacy rate is 6 Mbit/s. The maximum power request is 8 quarter-dBm units,
with readback 6 on the tested pair. This value describes the driver
limit. Actual RF power was not measured.

## Run with the boards already programmed

From the CedarPHY checkout, set `TX` and `RX` to the two UART paths. Stable
`/dev/serial/by-id` names are useful. Install NumPy and pyserial in the host
Python environment. Pick a fresh output directory per run. The first example
records long frames for spectral analysis. The second records complete short
bursts for duration and checksum checks.

```sh
python3 tests/ofdm/capture.py --tx "$TX" --rx "$RX" --gain 22 \
  --out build/ofdm-spectrum base bb0 bb2 bb3 b95 b75 b50 b25 b50off base
python3 tests/ofdm/analyze.py build/ofdm-spectrum --csv build/spectrum.csv

python3 tests/ofdm/capture.py --tx "$TX" --rx "$RX" --gain 22 \
  --length 48 --out build/ofdm-short base b99 b95 b50 b50off base
python3 tests/ofdm/analyze.py build/ofdm-short --csv build/short.csv
```

- Select `--length 120` to double the nominal burst duration. Use
  `--rate 80 --bandwidth 48` to cross-check the long-frame spectrum.
- With the optional `PULSE16` extension on ESP-SDR, add `--trigger 6` to
  the 48- or 120-byte runs at 40 MS/s. The bench used a local receiver
  modification. Check for `PULSE16` in `CAPS` or omit `--trigger` on stock
  firmware. The extension tries up to 48 captures of 16,320 samples,
  looking for quiet first and last 256-sample blocks with at least one
  active interior block. It averages adjacent sample pairs and thresholds
  their complex RMS after removing the block mean. A miss returns the
  last snapshot. With stock `CAP16`, expect fewer whole bursts because
  only a fraction of each UART transfer interval is sampled.
- Gain 22 and the analysis floor of 4 ADC counts worked on this pair.
  Adjust `--gain` and `analyze.py --floor` for the setup. Each run includes
  quiet captures. Inspect them and repeat the baseline whenever gain, RF
  path or filtering changes. A quiet hit or too few usable windows calls
  for inspecting the raw I/Q.
- The controller checks the UART identity, CRC of each capture, programmed
  settings, TX status and return to idle. Records contain raw interleaved
  bytes, rate, filter, gain, length, register tuple and transmitter log.
  The analyser accepts multiple directories with matching radio settings
  and frame lengths. Running it opens no serial devices.
- Run `python3 -m unittest discover -s tests/ofdm` to check the case table,
  CRC handling, synthetic timing, interference rejection and frame verifier.

## Transmitter commands

Send one line over UART at 115200 baud. `INFO` reads current settings.
`RUN b50 5000` transmits 1400-byte frames for approximately five seconds.
`SHORT` and `DOUBLE` take the same arguments for 48 and 120 bytes before
the hardware FCS. Wait for `OFDM DONE` before another command. Values are
limited to 10–8000 ms and at most 4096 submissions per command. The host
requires at least 500 ms to get a snapshot. There is one pending frame at
a time, with a pseudorandom delay between frames. A missing TX callback
causes a reboot. Closing the UART mid-trial leaves the device's own time
limit in effect.

| Case | Change from default |
|---|---|
| `base` | Leave registers untouched |
| `bb0` | Reapply defaults and pulse baseband reset |
| `bb1`, `bb2`, `bb3` | Raw `0x3ff00024[3:2]` only, with 20 MHz filters and delays |
| `b999` | B = 999 000 |
| `b25`, `b50`, `b75`, `b90`, `b94`–`b99`, `b101`–`b103` | B = suffix × 10 000 |
| `a50`, `a75`, `a90` | A = suffix × 10 000 |
| `amax`, `bmax` | Set the named 20-bit term to 1 048 575 |
| `ab50` | Both terms = 500 000 |
| `b50off` | B = 500 000 with the bypass bit set |

A and B are bits 19–0 of `0x3ff450c4` and `0x3ff450c8`, initially
1 000 000 each. Bit 30 of `0x3ff450d0` starts clear. The transmitter
pauses the MAC, applies the requested fields and pulses the baseband
reset. After the trial it restores the saved settings. `min`, `avg` and
`max` are submission-to-callback times including MAC and scheduling delays.
Measure RF duration on the independent receiver.

## Interpreting captures

[ESP-SDR protocol 6](https://github.com/ESPARGOS/esp-sdr/blob/3ab3b65bb62f2d9427ee33c2c3b627427e729294/docs/protocol.md)
sends signed I and negated Q. We subtract the mean and reject clipped
snapshots. Long data windows need RMS above the floor in eight subwindows,
with maximum/minimum at most 1.3. On this bench a separate signal near
+14 MHz also occurred during silence. We require the spectral centroid
within 9 MHz of centre and less than 4% of power above +12 MHz. Review
these bench-specific gates on other setups. Neither correlation nor
checksum enters the selection.

- **Span** is the 5th to 95th percentile of the measured power spectrum
  from overlapping Hann windows of 1024 samples. These relative widths
  include the receive path and noise. They are unsuitable for compliance.
- **Peak** is the largest absolute linear autocorrelation between 1.35
  and 15 µs, normalised by total energy. A maximum always exists, even
  for noise. **At target** evaluates the proposed useful lag 3.2 µs / r,
  where r = B/A or 1 with bypass. **Cadence** is the normalised first
  harmonic of the corresponding lag product at period 4 µs / r. Persistent
  replicas can give a large peak without a coherent cyclic prefix.
- **Burst** uses the crossing times of a 1 µs RMS envelope in ±8.7 MHz
  with 5 µs quiet margins. Raw samples within that interval feed the
  spectrum and frame checks. All summary measurements are medians.
- **Valid** requires the expected 6 Mbit/s SIGNAL pattern within five
  coded-bit errors, a decoded lab marker and correct FCS. The verifier
  tries the nominal clock and a software resampling by r. It estimates
  carrier offset from the long training field, equalises the BPSK
  subcarriers, corrects common phase per symbol and runs a rate-1/2
  Viterbi decoder. It gives missing samples zero weight. These are
  selected I/Q windows, so counts do not estimate packet loss or test
  native ESP32 interoperability.

For this legacy OFDM format, nominal waveform duration in µs is
`20 + 4 × ceil((16 + 8 × (length + 4) + 6) / 24)` through the last data
symbol, excluding any silent extension. This gives 96 and 192 µs.
The two lengths both put the FCS just before a symbol dedicated to tail
and pad. Thus a valid FCS can survive some shortening of the last symbol.
See [IEEE 802.11a-1999, clause 17.3](https://pdos.csail.mit.edu/archive/decouto/papers/802.11a.pdf).

## Build

Tested on classic ESP32-PICO-V3-02 revision 3.1. For the transmitter
activate ESP-IDF v6.1.1 and use CedarMAC with its full API. The
[components at `7820711`](https://github.com/nuclearcat/cedarmac/tree/78207111f7853105476ef50ef00154e75831fe82/components)
match the tested component tree. From the CedarPHY checkout with
CedarMAC beside it, run

```sh
out="$PWD/build/radio/ofdm"
mac="$(cd ../cedarmac && pwd)"
cd tests/idf_radio
idf.py -B "$out" -DIDF_TARGET=esp32 -DSDKCONFIG="$out/sdkconfig" \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.ofdm.defaults" \
  -DROLE=ofdm -DCEDARPHY_STANDALONE=ON -DCEDARMAC_DIR="$mac" build
```

For the receiver use the original ESP32 target of
[ESP-SDR](https://github.com/ESPARGOS/esp-sdr/tree/3ab3b65bb62f2d9427ee33c2c3b627427e729294)
with its submodules and pinned ESP-IDF `25fe69f946311abdaf9ad56591f25fedbc20ac98`.
In a separate shell with that SDK active, from the ESP-SDR checkout run

```sh
idf.py -B build-esp32 -DIDF_TARGET=esp32 \
  -DSDKCONFIG="$PWD/build-esp32/sdkconfig" \
  -DSDKCONFIG_DEFAULTS="$PWD/sdkconfig.defaults.esp32" build
```

Keep a verified backup per board. For an existing compatible bootloader
and matching single-factory partition layout, flash just the application
with `idf.py -B "$out" -p "$TX" app-flash` in the TX project and
`idf.py -B build-esp32 -p "$RX" app-flash` in the RX project. Check the
partition layout and application size before using an existing bootloader.
