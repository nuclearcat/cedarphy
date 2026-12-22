# cedarphy

**An open-source PHY for the original ESP32, in progress.** cedarphy is a
clean-room reimplementation of `libphy.a`, the precompiled library in
ESP-IDF that initialises, calibrates and tunes the radio. It is the
companion of [CedarMAC](https://github.com/nuclearcat/cedarmac), the
open Wi-Fi MAC: CedarMAC removes the Wi-Fi blob, cedarphy is meant to
remove the one underneath it.

> **Work in progress.** cedarphy cannot replace `libphy.a` yet. Today it
> links *beside* the original library and takes over part of it; about
> half of the calibration routines are still Espressif's. Interfaces, specifications
> and file layout will change. Do not build a product on this.

[Status](#status) · [Try it](#try-the-hybrid-build) · [How it is made](#how-it-is-made) · [Clean-room rules](#clean-room-rules) · [Roadmap](ROADMAP.md)

**[ESP-IDF v6.1.1](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/get-started/) · original ESP32 · 2.4 GHz Wi-Fi.**
The reference is the `libphy.a` of that release (PHY version 4863),
pinned by hash in `ref/esp32/libphy.a.sha256`. Nothing from that file
is in this repository.

## Status

✅ Works on hardware · 🟡 Partial · ❌ Not started

| Part of the PHY | State | Notes |
| --- | :---: | --- |
| Channel change, AGC on/off, bandwidth, spur avoidance, TX power tables | ✅ | No difference from the original in an on-chip A/B check of 42 channel changes and 21 TX power ceilings |
| Run-time entry points: noise floor, RX sensitivity, TX power limit and tracking, antenna, watchdog, low-rate control | ✅ | Same beacon counts, noise floor and tracking behaviour as the original |
| Initialisation from stored calibration data, wake and close | ✅ | Registers and state after init match the original on the chip; works under the stock Wi-Fi library and CedarMAC, through modem sleep and deep sleep |
| Calibration: synthesiser, RC filter, TX DC and IQ, TX capacitor tuning, supply reference, TX power, RX DC and IQ, Bluetooth TX, compare and export | 🟡 | Every calibration is ours; none runs in the original any more. Same decisions as the original in emulation. On a board it calibrates and beacons are received as with the original; stored results are within the original's boot-to-boot scatter, with one open question about the TX IQ values (see ROADMAP) |
| Build without the original library (Wi-Fi only) | ✅ | `libphy.a` is not in the link. With the stock Wi-Fi library and with CedarMAC: same beacon counts as the original, association, DHCP, modem sleep and deep sleep work. Checked on two boards without instruments, so nothing is known yet about output power, spectrum or sensitivity beyond that |
| Bluetooth-side entry points | ❌ | |
| Chips other than the original ESP32 | ❌ | |

How it is checked:

- **Host tests** with a fake hardware layer: `make -C tests check`.
- **Emulation**: the original library runs in a small Xtensa interpreter
  against a register model, and the reimplementation runs against the
  same model. Every register read and write, internal I2C access and
  delay must match, in order, as must the resulting state. All cases
  match on every seed tried.
- **Hardware**: two M5StickC (ESP32-PICO-D4). One transmits beacons
  with the PHY under test, the other counts them in monitor mode,
  each run followed by the original on the same board. Results are in
  [ROADMAP.md](ROADMAP.md).

What these checks do not show: output power, spectral mask, EVM or
sensitivity. That needs a cabled setup and instruments, which this
project has not had yet.

## Try the hybrid build

You need ESP-IDF v6.1.1 and an original ESP32 with 4 MB of flash. The
hybrid build links cedarphy and the original library together
([how](spec/hybrid_link.md)); the build stops if your `libphy.a` is not
the pinned one.

```sh
git clone https://github.com/nuclearcat/cedarphy.git
cd cedarphy
make -C tests check                       # host tests, no hardware
. ../esp-idf/export.sh
tests/idf_radio/run.sh tx_hybrid /dev/ttyUSB0 tx -DWITH_CEDARPHY=ON
```

The last line builds and flashes a transmitter: an open access point
"cedarphy-rt" that moves over channels 1, 6 and 11. Flashing replaces
the firmware on that board. A second board built with role `rx`
(and without `-DWITH_CEDARPHY=ON`) counts the beacons. Add
`-DCEDARPHY_PASSTHROUGH=ON` to link cedarphy without letting it take
anything over, for A/B runs, and `-DCEDARMAC_DIR=...` to put CedarMAC
on top instead of the stock Wi-Fi library.

In your own project, add `idf/cedarphy` to `EXTRA_COMPONENT_DIRS` and
require the `cedarphy` component.

### Without the original library

```sh
tests/idf_radio/run.sh tx_alone /dev/ttyUSB0 tx -DCEDARPHY_STANDALONE=ON
```

This links cedarphy in place of `libphy.a`
([how](spec/standalone.md)); the boot log then says
`phy_version cedarphy (no vendor PHY library)`. Wi-Fi only: the build
refuses Bluetooth and the certification test mode. In your own
project, add the directory `idf/cedarphy_standalone` itself to
`EXTRA_COMPONENT_DIRS` and require `cedarphy_standalone`. Use one of
the two components, not both. The version string is the menuconfig
option `CONFIG_CEDARPHY_VERSION_STRING`; its help text says what to
set for tools that expect the original's form of the line.

## How it is made

- [`spec/`](spec/) is the heart of the project: 20 documents that say
  what the PHY does, as numbered steps, register tables and data
  layouts, each with a note on what the numbers probably mean
  (marked *Known*, *Likely* or *Guess*). Start with
  [`spec/interface.md`](spec/interface.md) and
  [`spec/glossary.md`](spec/glossary.md).
- [`src/`](src/) is the portable implementation and
  [`target/esp32/`](target/esp32/) its hardware layer, both written
  from `spec/` alone.
- [`analysis/`](analysis/) holds the scripts that examine the original
  library and the emulator that compares the two. Their output goes to
  `build/` and is never committed. [`analysis/README.md`](analysis/README.md)
  describes the procedure so that it can be repeated.
- [`tests/`](tests/) has the host tests and two small firmwares.
  The [two-board OFDM test](tests/ofdm/README.md) measures spectrum,
  symbol timing and frame checksums using an independent I/Q receiver.
- [`idf/cedarphy/`](idf/cedarphy/) is the ESP-IDF component for the
  hybrid build.

[RESEARCH.md](RESEARCH.md) reports what happened when we changed the
ESP32 transmit sample-rate ratio. Halving the ratio halved the measured
spectrum width while frame duration stayed almost constant. See
[`spec/narrowband.md`](spec/narrowband.md) for the register analysis and
[`spec/cal_data.md`](spec/cal_data.md) for the calibration data ESP-IDF
stores in NVS.

## Clean-room rules

The goal is code that owes nothing to the original except behaviour, so
that it can carry a licence of its authors' choosing.

1. **Nothing derived from the blob is committed.** Disassembly, decompiler
   output and declarations dumped from debug info stay in `build/`.
2. **Knowledge crosses over only as specification.** `spec/` describes
   behaviour in prose, tables and register sequences. It does not contain
   original code, pseudo-code transcribed from it, or the original
   internal structure.
3. **Implementation is written from `spec/` alone**, by someone who has not read the disassembly,
   with its own structure and its own internal names.
4. **Interface facts are allowed everywhere.** Symbol names that open sources
   (ESP-IDF, CedarMAC), public headers or ROM linker scripts already use,
   or that another binary in the image imports, call
   signatures, data layouts shared with other binaries and hardware
   register addresses are needed for interoperability and are recorded as
   facts. Internal names from the original (private functions, variables,
   structure members, file names) are not used anywhere in this repository,
   with one exception: the hybrid shim, `idf/cedarphy/cedar_shim_esp32.c`
   and one line of the CMake file beside it. To exchange state with the
   original library the firmware must link against the original's
   variables, and their link names are the only way to do that. The shim
   takes their addresses and, from M3 on, also forwards to the original's
   calibration routines and its ROM table install by their link names,
   one call each; it contains no logic of its own. It was written on the
   analysis side, not by the implementer, and it disappears together
   with the original library when the standalone build is reached.
5. **Every spec statement is traceable** to an observation (address range
   in the pinned blob, not an original name; register trace, measurement) noted in the analysis
   side, so it can be re-checked.

## Warning

A replacement PHY is outside the FCC/CE certification of any module it
runs on, and a wrong setting can transmit out of band or at the wrong
power. This is for bench and research use, by people who know what
their local rules allow.

## Licence

Copyright (c) 2026 Denys Fedoryshchenko.

Licensed under either of the [MIT License](LICENSE-MIT) or the
[Apache License, Version 2.0](LICENSE-APACHE), at your option
(SPDX: `MIT OR Apache-2.0`). Unless you state otherwise, any
contribution you submit for inclusion is licensed the same way, with no
additional terms.

This project is not affiliated with or endorsed by Espressif Systems
and contains no Espressif code. The original PHY library that the
hybrid build links against comes from your own ESP-IDF checkout under
its own terms and is not distributed here.
