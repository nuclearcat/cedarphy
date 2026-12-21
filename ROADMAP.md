# cedarphy roadmap

Goal: an open-source replacement for Espressif's `libphy.a` (the PHY/RF
init and calibration library in `esp-idf/components/esp_phy/lib/`),
buildable as a drop-in for ESP-IDF, written as a clean-room
reimplementation so that it can be licensed freely.

Status: analysis tooling in place, specification of the channel-change
path complete but unverified, nothing implemented yet. This file
records the survey of the blobs and tools (2026-12-19) and the planned
order of work.

## 1. Survey of the blobs

Source: ESP-IDF v6.1.1, `esp_phy/lib` submodule at `20f1db0` (2026-09-22).
Licence of the blobs: Apache 2.0 (`esp_phy/lib/LICENSE`).

| Target   | Arch   | Objects | .text (bytes) | Functions | External undefined | ...resolved by ROM ld | Defined, also in ROM ld | DWARF |
|----------|--------|--------:|--------------:|----------:|-------------------:|----------------------:|------------------------:|-------|
| esp32    | Xtensa |  6 | 66053 | 287 |  15 |   8 |   0 | **yes** |
| esp32s2  | Xtensa |  6 | 40856 | 206 |  15 |  11 |   0 | no |
| esp32s3  | Xtensa | 22 | 51319 | 281 |  16 |  11 |  22 | no |
| esp32c2  | RISC-V | 20 | 23779 | 127 |  65 |  63 |   3 | no |
| esp32c3  | RISC-V | 20 | 52743 | 287 |  25 |  19 |  55 | no |
| esp32c5  | RISC-V | 20 | 72035 | 503 |  17 |  15 | 300 | no |
| esp32c6  | RISC-V | 21 | 44578 | 263 |  94 |  91 |   1 | no |
| esp32c61 | RISC-V | 21 | 70468 | 425 |  14 |  11 | 278 | no |
| esp32h2  | RISC-V | 19 | 40664 | 318 |   9 |   4 |   0 | no |
| esp32h21 | RISC-V | 19 | 40274 | 322 |   7 |   4 |   0 | no |
| esp32h4  | RISC-V | 19 | 30214 | 320 |   6 |   4 |   0 | no |
| esp32s31 | RISC-V | 21 | 39491 | 184 | 146 | 143 |   1 | no |

"Functions" counts text symbols (global and local). "Defined, also in ROM ld"
are library symbols whose names also appear in `esp_rom/<target>/ld/*.ld`,
i.e. functions the library overrides or duplicates from ROM.

Observations:

- All archives are unstripped: function and object-file names survive.
- **esp32 has full debug info** (built with GCC 5.2.0 at `-O2` with
  inlining of functions disabled): parameter types, structure layouts and
  local names. No other target has debug info.
- esp32c3 is split into 20 objects by topic: initialisation, public API,
  synthesiser, hardware frequency switching, TX calibration, RX
  calibration, TX gain, RX gain, power detector, temperature sensor,
  analogue trims, internal I2C, parallel bus, register access, runtime
  tracking, feature flags, ROM glue, debug and factory-test calibration.
- esp32c3 is nearly self-contained: besides ROM symbols it needs only
  `phy_enter_critical`, `phy_exit_critical`, `phy_printf`, `atan`,
  `sprintf` and one coexistence debug-print hook.
- Targets differ in how much lives in ROM: c2, c6 and s31 lean heavily on ROM
  (small library, many ROM imports); h2/h21/h4 carry almost everything in the
  library. ROM code must be read (from `esp-rom-elfs`) but not reimplemented.
- Out of scope for now, same directory: `libbtbb.a`, `librftest.a`,
  `libbttestmode.a`, and `librtc.a` (esp32 only).

## 2. Tools

Present:

- Toolchains: `xtensa-esp-elf` and `riscv32-esp-elf` 15.2.0 (objdump, nm,
  readelf, ar, gdb) under `~/.espressif/tools`.
- ROM ELFs: `esp-rom-elfs/20260528`, covering every target except h21 and h4.
- ESP-IDF v6.1.1 (and v5.3.3) with Python env (`esptool` 5.7, `pyelftools` 0.33).
- `openocd-esp32`, cmake, ninja, git, Java (for Ghidra).
- Python `capstone` on the system interpreter.
- Reference trees next to this one: `esp32-open-mac`, `esp32-wifi-test`.

Missing:

- **Ghidra** (or radare2/rizin): no decompiler installed. Not strictly
  required, objdump plus manual reading works, but Ghidra speeds up RISC-V
  work a lot and has Xtensa support.
- Espressif QEMU: not installed. Low value here, it does not model the RF.
- Python `unicorn` (for emulating pure-computation functions in tests);
  `pyelftools` is only in the IDF env, not on the system interpreter.
- ROM ELFs for esp32h21 and esp32h4.

Hardware: two M5Stick (ESP32) units, see section 3. No SDR or spectrum
analyser confirmed yet; needed for the RF checks in Phase 3.

## 3. First target: esp32 (decided 2026-12-19)

Classic ESP32, chosen because the hardware is on hand (two M5Stick units)
and it is the only blob with DWARF. It also matches `esp32-open-mac`.

What the esp32 archive contains:

| Object | .text (bytes) | Role |
|--------|--------------:|------|
| main        | 35928 | init, channel set, public API, BT/Wi-Fi register data, TX power |
| calibration | 15542 | TX IQ/DC, RX DC offset, power detector, TX capacitor tuning |
| analogue    | 14516 | RF PLL, internal I2C, parallel bus, SAR ADC, temperature sensor |
| glue        |    67 | three channel-change wrappers |
| FPGA stubs (2) |  0 | empty |

- 287 functions. The three largest are 1392, 1096 and 723 bytes; most
  are under 250 bytes.
- The debug info includes line tables for every unit, so instructions
  map to original source line numbers (no source text), which helps
  recover statement boundaries.
- Little inlining, so the function structure is close to the original
  source.
- ROM coupling goes through a table of function pointers that ROM
  exposes via `phy_get_romfuncs`. The library keeps a pointer to that
  table, calls most ROM PHY code through it, and carries its own
  replacements for some entries. The table layout and which entries the
  library replaces are the first things to pin down.
- Chip revisions: ROM ELFs exist for rev0 and rev300; both must be handled.

Hardware: two M5Stick (ESP32) units. They are in use for other work for
now, so Phases 0 to 2 and the host-side part of Phase 3 are done without
touching them. M5Stick has no exposed JTAG by default, so on-device tracing
will go over UART rather than OpenOCD.

## 4. Milestones

The consumer is CedarMAC (`../esp32-wifi-test`, an open Wi-Fi MAC for the
classic ESP32), which calls the PHY through a small interface, listed in
`spec/interface.md`. Of the 25 symbols its image imports, boot-time
initialisation with calibration accounts for 151 of the 177 reachable
functions. So the order is by how much of the original still runs, not
by Wi-Fi feature.

Acceptance test for every milestone: board A, running CedarMAC with the
PHY under test, transmits a known frame on a fixed channel; board B, on
stock firmware in monitor mode, receives it. Then the reverse direction.
Later milestones add RSSI at a fixed distance and packet error rate as
pass criteria, compared against the original library on the same boards.

| # | Milestone | Original library still does | Ours |
|---|-----------|-----------------------------|------|
| M0 | Baseline and rig | everything | test firmware pair, register-trace capture of the original |
| M1 | Channel change | init, calibration, tracking | `chip_v7_set_chan_nomac`, AGC enable/disable (about 44 functions) |
| M2 | Runtime | init, calibration | plus noise floor, TX power tracking, watchdog, low-rate control, antenna config (about 25 more) |
| M3 | Init from stored calibration | calibration, run once to produce the data | `register_chipv7_phy` in "no calibration" mode, wake and close paths |
| M4 | Calibration | nothing in the Wi-Fi-only image | full and partial calibration; `libphy.a` removed from the link |
| M5 | Bluetooth-side entry points | | the symbols `librtc.a` imports, coexistence paths |

M1 and M2 are linked as replacements beside the original (Phase 2
scaffold), so each can be tested on its own. M3 is the first point where
a frame goes out with no original PHY code having run since boot, given
a calibration blob captured earlier on the same board. M4 removes that
dependency.

Device-free work available now: specs for M1 and the scaffold. M0's
capture and every acceptance test need the boards.

### M1 specification progress

Written (`spec/`): `interface.md`, `rom_table.md`, `channel_change.md`
(top level, AGC, retune, per-channel settings, channel-14 filter,
baseband reset), `synthesiser.md`, `bandwidth.md`, `spur.md`,
`init_data.md`, `state.md` (layout of the original's state that hybrid
builds must read), `tx_power.md` (power levels, limits, gain tables), `rx_gain.md`.

Every step of a channel change is now specified. RX sensitivity is left
out because nothing in the target firmware can reach it. Remaining
related spec: `cal_data.md`, the stored calibration format (needed from
M3).

An emulation harness (`analysis/emu/`) runs the original functions on
the host against a register model and records every peripheral access.

The channel-change path is implemented in `src/`, written from the
specs alone, with host tests in `tests/`. `analysis/emu/compare.py`
runs it beside the original from the same randomised state: channel set
(channels 1..14, every bandwidth configuration), AGC gating and
hardware frequency switching produce identical access traces and final
state. The comparison found and fixed several spec errors on the way.

The retune path through the ROM, used before initialisation has
prepared the synthesiser data, is included (one seed in four).

Not covered by that comparison: RX sensitivity, channel arguments outside
1..14, and anything about real hardware: the register model is our own.
The hybrid build exists: `idf/cedarphy/` is an ESP-IDF component that
links `src/` and `target/esp32/` beside the original and redirects the
five M1 entry points (`spec/hybrid_link.md`). `tests/idf_app/` builds
with it for esp32; it has not been run.

Hardware results, two M5StickC (ESP32-PICO-D4 rev 1.0), 2026-12-20:

- `tests/idf_app`: on both boards, 42 channel and bandwidth cases, the
  original and cedarphy leave identical registers, I2C registers and
  saved state (original-against-original baseline also identical;
  control confirms the check sees a channel difference). The gain
  memory and the frequency memory are not read back.
- `tests/idf_radio`: one board is an access point cycling channels 1,
  6, 11; a stock board in monitor mode counts its beacons. Beacons per
  pass (about 150 expected), three passes each:

  | Wi-Fi library | original PHY | with cedarphy |
  |---------------|--------------|---------------|
  | stock | 149, 146, 152 | 151, 153, 149 |
  | CedarMAC | 158, 159, 154 | 158, 158, 158 |

  Mean RSSI was -48 to -68 dBm in all four, with no visible difference;
  the boards were not in a controlled RF setup, so this shows the right
  channel and a working transmitter, not equal output power.

With `--wrap` the original's own initialisation also runs the
replacements, so they are exercised during init as well.

M1 is met for the entry points taken over.

### M2 status

Specified (`spec/runtime.md`, `spec/tx_tracking.md`), implemented and
compared with the original in emulation, all identical:

- the 18 run-time entry points (noise floor, watchdog, antenna, holding
  the Wi-Fi channel, option setters, TX power ceiling, RX sensitivity):
  24 seeds each, 150 for the seven most complex;
- background TX power tracking, with the four ROM routines it needs
  reimplemented: 400 seeds, steered through the measurement gate.

The hybrid build wraps 23 entry points (`spec/hybrid_link.md`).

Hardware results with the M2 build, 2026-12-20, same two boards:

- `tests/idf_app`: 42 cases, no difference from the original. Full
  calibration at boot now runs through the replacements as well.
- `tests/idf_radio`, beacons per pass: CedarMAC with cedarphy 157,
  159, 158 (original 158, 159); stock Wi-Fi with cedarphy 153, 151 and
  later 151, 151 (original 150, 152, 152, 152).
- Noise floor in force, read every 5 s: -389 with CedarMAC and -384
  with stock Wi-Fi, the same with the original and with cedarphy.
- TX power tracking, read from the original's state every 5 s in a
  build with cedarphy tracking and in a build where cedarphy is linked
  but takes over nothing (`CEDARPHY_PASSTHROUGH`): detector readings
  278..304 in both, correction stepping 0, 1, 2 over the first 20
  passes in both. The two runs are not sample-for-sample comparable
  (different frames are measured), so this shows the same behaviour,
  not identity.

A scare worth recording: one cedarphy run showed many more beacons
leaking onto the neighbouring test channel than the preceding original
run. Leaked beacons arrive about 40 dB down, at the receiver's limit,
so their count swings with a few dB of path loss; the original shows
the same counts when run directly afterwards. Comparisons of this kind
need the two builds run back to back, and a cabled setup to say
anything about output power.

Not yet measured: the PA code that is not in the table
(`spec/tx_power.md` 9), RX sensitivity on air, antenna switching (the
boards have one antenna), long range.

M3 status, 2026-12-20: initialisation from stored calibration
(`cal_mode` none), wake and close are specified
(`spec/init_overview.md`, `init_entry.md`, `init_defaults.md`,
`init_baseband.md`, `cal_data.md`) and implemented. In the emulator
all 34 comparison cases, 11 of them init, wake and close, are
identical to the original on every seed tried: traces, return values,
calibration buffer, register and memory model, and state. The
calibration bodies are hooks until M4.

The hybrid wiring of the init entry points is specified
(`spec/hybrid_link.md`, "Entry points taken over in M3") and
implemented: our entry point drives the phases, the calibration hooks
go to the original, and the wrapper raises the two bytes the
original's I2C routines consult. In the emulator this arrangement is
identical to the original in mode none, wake and close, and in the
calibrating modes apart from 30 repeated filter set-up accesses.

M3 on hardware, 2026-12-20, stock Wi-Fi, `tests/idf_radio`, beacons
per pass (about 150 expected), each cedarphy run followed directly by
the original on the same board:

| Calibration mode | cedarphy init | original |
|------------------|---------------|----------|
| partial (ESP-IDF default; everything recalibrated through the hooks) | 141, 149 | 146, 147 |
| none (`sdkconfig.calnone`, data from NVS) | 153, 153, 153 | 146, 150, 150 |

Noise floor read-out and TX power tracking state are the same in all
four. That mode none took the stored-data path, and not the fallback
to a full calibration, is inferred from the configuration and the
emulator, not yet shown by a trace on the chip.

Further M3 checks on hardware, same day, one board
(`tests/idf_radio`):

- **No calibration in mode none.** The wrappers count their calls
  (`target/esp32/cedar_wrap_stats.h`). A mode-none boot reports one
  init with mode 1 and result 0 and only the four hooks that return at
  once; a default boot reports every hook once and RX DC twice.
- **On-chip comparison of the init result** (role `initdump`): the
  PHY register ranges (1 153 words), four internal I2C blocks, the 85
  frequency memory records, the 196-byte saved block, the board block
  and the source map are printed after a mode-none boot and again
  after five Wi-Fi stop/start cycles, by a build with cedarphy and by
  one where it takes over nothing. Of 1 502 items, 54 differ between
  two boots of the same build (receiver status); the other 1 448 are
  the same in both builds, after boot and after the cycles.
- **Wake and close.** Each stop/start cycle runs them (13 of each in
  the dump run, 20 in a radio run with `-DRT_RESTART=ON`); beacons
  after 20 cycles: 153 and 152 per pass, the original 148 and 149.
  So the frequency memory, gain memory and sequencer set-up do
  survive a close, as the wake path assumes.
- **Latency.** Stop 4.75 ms and start 5.57 ms per cycle against 3.8
  and 4.2 ms with the original; the first start 25.9 ms against
  21.3 ms. About 1 ms more per wake or close, from running in flash
  and from the state copies of the hybrid wrappers; nothing was moved
  to IRAM for it.
- **CedarMAC on top** (it restarts the PHY on every channel move, 21
  wakes and closes per run): 158, 158, 157, 159, 158, 157 beacons per
  pass; the original 157, 155, 156, 159, 156, 156. The noise floor
  read-out moves between -384 and -392 from run to run with either.

- **Modem sleep and deep sleep** (role `sleeper` against the second
  board as access point, `-DRT_FIXED=ON`): a station in maximum
  modem sleep stays associated for 20 s with an address from DHCP and
  no disconnect, while the PHY is closed and woken about 3.4 times a
  second (68 to 73 wakes per 20 s). After each of two deep sleeps
  ESP-IDF asks for mode none by itself; our init reports mode 1,
  result 0 and no calibration, the station associates again and gets
  its address. The original, run the same way, behaves the same;
  first start after deep sleep 28.6 ms against 24.1 ms.

- **No MAC at all** (role `phyonly`: only `esp_phy_enable` and
  `esp_phy_disable`, no Wi-Fi library call): init and five
  disable/enable cycles complete, so the MAC protection wait, which
  has no time-out, does end when nothing has started the MAC; the
  register it polls reads 0 throughout.
- **Latency, measured without a MAC in the way**: close 124 us and
  wake 372 us, against 112 and 321 us with the original. That is 12
  and 50 us more, not the millisecond the Wi-Fi stop/start figures
  above suggested (those include the Wi-Fi library's own work, which
  varies). At 3.4 wakes a second it keeps the chip awake 0.02 % longer,
  so no current measurement was made and nothing was moved to IRAM.
  First enable with full calibration: 78 ms against 93 ms.
- **Automatic light sleep configured** (`sdkconfig.lightsleep`): the
  sleep test passes the same way with it, with our init and with the
  original. That the chip really entered light sleep between beacons
  was not checked.

**A defect found afterwards in M1/M2 code** (2026-12-20). When a TX
power ceiling pushes the PA code off the original's table, the
original uses a stale register as its reference
(`spec/cal_tx_power.md`); the emulator zeroed that register, so the
spec and our code said 0. `tests/idf_app` now sweeps the ceiling on
the chip: for 7 of 21 values (44, 40, 28, 24, 20, 16, 0 in 0.25 dBm
steps) cedarphy writes different TX gain words than the original
(0x3ff46004 and 0x3ff46008, three steps apart). Ceilings of 48 and
above, which is what the earlier tests used, agree. Being fixed: the
emulator's register model, `spec/tx_power.md` 9, then the code.

Fixed the same day (reference = floor level on that path,
`spec/tx_power.md` 9.1): the sweep shows 0 differences in 21 cases.
The emulator now keeps the register window as the hardware does
(`--stale real`, the default), has cases that reach the table miss,
and `analysis/uninit.py` scans for other registers read before they
are written: one more read was found, in ROM entry 89, whose value is
never used.

M4 in the emulator, same day: with the synthesiser calibration, RC
measurement, TX capacitor tuning, supply reference, TX power
calibration, compare and export ours, each alone and all together,
every case is identical to the original (38 plain cases, 17 hybrid
cases per arrangement, 8 seeds, also with per-read varying readings).

**M4 on hardware, first look** (2026-12-20, one board, role
`initdump`, default calibration mode, four boots per build, the
196-byte saved block compared). Ours: synthesiser calibration, RC
measurement, TX capacitor tuning, supply reference, TX power
calibration, compare and export; the original's: TX DC/IQ, RX DC,
Bluetooth TX.

- Everything boots and the station test still associates. Most
  calibration bytes scatter by a count or two from boot to boot in
  both builds, with overlapping ranges.
- **RC result differs by a count.** The original alone gives 38 on
  every boot; all ours gives 37, 36, 37, 37; only the RC measurement
  ours (`-DCEDARPHY_ORIG_CALS=...`) gives 37 four times; only the RC
  measurement the original's, after our synthesiser calibration, gives
  38, 36, 36, 38. So the result depends on what ran before the
  measurement and how, not only on who measures: probably settling
  time of the analogue block (**Guess**; the original itself gave 37
  once at a 240 MHz CPU clock). One count is 1.5 % of the filter
  corner.
  A sweep on the chip (role `rcsweep`, 48 boots, our measurement)
  does not support the settling guess: with nothing added the result
  is 38, 38, 36, 36; a delay of 20 us to 10 ms before the measurement
  gives 38 in 21 boots, 36 in 6 and 37 in 1, with no trend (100, 200
  and 500 us gave 38 twelve times, 2 ms and 10 ms were mixed again);
  10 or 200 us more conversion time gives 37 four times each, 50 us
  gives 38, 38, 38, 36, 1 ms gives 36, 37, 38, 37. So the measurement
  has three outcomes on this board, 36 to 38, that follow its timing
  in a way that is neither monotonic nor fully repeatable: it looks
  like a count caught at an arbitrary phase (**Guess**). The original
  sits at one such phase and reads 38; any reimplementation with
  different code timing will sit at another. Matching it would need
  cycle-exact timing and would not make the filter more right. An
  improvement over the original would be to measure several times and
  take the median, as a deliberate deviation; not done.
- **TX power calibration has two outcomes** on this board: a PA code of
  0x5a or 0x7a on the reference channel, with the per-level
  attenuations three steps apart. The original produced each on
  different occasions today; ours produced the other one on one boot
  of four. Whether ours picks them with the same odds needs many more
  boots.
- One boot of ours stored a backoff of 6 (offset 178 = 122) where all
  others have 128.

**M4, every calibration ours** (2026-12-21). TX DC, TX IQ, RX DC, RX
IQ and the Bluetooth TX calibrations are implemented; by default no
hook is reached any more.

- Emulator: every case identical to the original, native and as
  Xtensa code, with the stock model and with models of the DC
  comparators, detector, estimator and bus read-back; the calibrating
  cases run to the end with no code of the original on our side (48
  plain cases, 17 hybrid cases in nine arrangements, 8 seeds). Of 62
  one-line mutations of the new code, all 58 that can change a trace
  were shown.
- Hardware, saved block, boots interleaved between the two builds
  (an earlier comparison against captures from another hour was
  misleading: the TX power outcome and the temperature byte had
  moved): no byte whose range in 12 boots of ours is disjoint from
  the range in 16 boots of the original. The RC code was 38 on every
  boot of both this time.
- Hardware, beacons: 150 and 153 per pass with every calibration
  ours, 151 and 153 with the original, same RSSI.
- **Open: the TX IQ words.** The original alone stores values that
  scatter from boot to boot (first field -1..-3, second -2..+2). With
  our init they are steady (-3 or -4, and 0 or 1), and they are just
  as steady when our init calls the original's own TX IQ routine
  through the hook. So the difference is not in our TX IQ code but in
  something before or around it that the comparison of register
  accesses does not show.
  **It is not our code.** A build with the original PHY alone, in
  which the only change is that calls of `ets_delay_us` from outside
  the ROM pass through a wrapper that does nothing but forward
  (`initdump` with `-DDELAY_TRACE=ON -DDELAY_TRACE_FWD=ON`), gives the
  steady values too: 16 of 16 boots at -3 (one word -2 twice), against
  16 interleaved boots of the unchanged original that all scattered.
  So the original's TX IQ result on this board has two regimes, and a
  change as small as one more call level around its delays (a fraction
  of a microsecond per delay, or the shift in code layout; not told
  apart) moves it from one to the other. The emulator finds no
  uninitialised memory or register behind it, and the state at every
  calibration boundary is the same. The hybrid build and ours land in
  the steady regime. Which regime is nearer the true IQ error cannot
  be told without an instrument (image rejection or EVM). The TX
  capacitor code varies between 6 and 7 by session in every build and
  is not part of this.

**Without the original library** (2026-12-21). Our own table install,
the six remaining table entries, seven more entry points and a link
layer that defines the library's names; component
`idf/cedarphy_standalone` (`spec/standalone.md`). No member of
`libphy.a` is in the link map.

- Emulator: with our install no routine of the original runs on our
  side in any compared call; all cases identical.
- Stock Wi-Fi library: 153 and 153 beacons per pass (original 151,
  153); with 20 wake/close cycles 152 and 154.
- CedarMAC on top: 158 and 158.
- Station in modem sleep for 20 s, DHCP, no disconnect, then two deep
  sleeps with the short init after each (23 ms; first start 88 ms).
- The two watchdog functions and everything they reach are in RAM
  (`analysis/iram_check.py`).
- Not checked: the RAM-with-cache-off closure of the wake class, the
  RAM budget, light sleep, and everything that needs an instrument.

M3 is complete as far as these two boards and no instruments can show.
Not done: proof that light sleep is entered, and anything about
output power or sensitivity after our init beyond "the registers and
state are the same as after the original's".

Narrower channels: `spec/narrowband.md`; the read-only survey
(experiment A) is done, the experiments that transmit are not.

## 5. Phases

### Phase 0: project setup
- git repo; licence: MIT OR Apache-2.0.
- `analysis/` scripts: pin blob version by hash, extract objects, dump
  disassembly, symbols and debug-info declarations into `build/ref/`
  (generated, never committed).
- Optionally install Ghidra; import library objects plus the ROM ELF.

### Phase 1: map (analysis side, output stays in build/)
- Function inventory per object: size, callers/callees, ROM vs library,
  which ROM functions are overridden.
- Call graph from the public entry points, i.e. the functions that
  `esp_phy/src/phy_init.c` and the Wi-Fi/BT libraries call
  (`register_chipv7_phy`, `phy_wakeup_init`, `phy_close_rf`, channel
  set, TX power and so on).
- Register map: every MMIO address and internal-I2C block touched,
  cross-referenced with SoC headers.
- Global state: layout of the library's data structures.

### Phase 1b: specification
- `spec/interface.md`: what the rest of the firmware requires of the
  library (exported symbols, signatures, shared data layouts, the ROM
  function table and which entries the library replaces) and what the
  library requires of the firmware.
- `spec/registers.md`: register and internal-I2C map with field meanings.
- One spec per functional area (synthesiser, RX calibration, TX
  calibration, power control, tracking, sleep/wake, init sequence),
  written as behaviour: inputs, outputs, register sequences, numeric
  algorithms, timing.

### Phase 2: build scaffold
- IDF component that links the original `libphy.a` with selected symbols
  replaced by ours (per-object, then per-function via `objcopy --weaken` or
  `--strip-symbol`), so the radio keeps working at every step.
- Host unit-test harness for pure functions (table lookups, fixed-point
  maths), comparing against the original code run under emulation.

### Phase 3: verification rig
- Register-write trace: log every MMIO and I2C write during init and channel
  change, original vs replacement, and diff. This is the main correctness
  check and needs only a dev board.
- RF checks where equipment allows: TX power, frequency error, spectral mask,
  EVM, RX sensitivity. Conducted or shielded, not over the air, until the
  trace diff is clean.

### Phase 4: reimplementation, leaf first (esp32)
Written from `spec/` only, in sessions that have not seen the analysis
output. Where a spec turns out to be incomplete, the gap goes back to the
analysis side as a question and comes back as a spec change. The order:

1. Analogue layer: internal I2C and parallel-bus access, then the RF
   synthesiser (frequency set, lock wait, capacitor tracking), SAR ADC,
   temperature sensor, supply-voltage measurement.
2. Calibration: RX DC offset, TX DC and IQ, power detector, TX
   capacitor tuning, RC filter calibration.
3. Data paths: gain tables, TX power control and backoff, per-rate power
   offsets, BT TX gain and attenuation.
4. Channel paths: 20 and 40 MHz channel set, channel 14 handling,
   hardware frequency-hopping memory, switching the shared analogue
   registers between Wi-Fi and BT.
5. Top level: `register_chipv7_phy`, RF and baseband init, calibration
   data store/restore, wake and sleep (`phy_wakeup_init`,
   `phy_close_rf`), init-data parsing.
6. Glue and the replacements for ROM table entries.

Each step ends with the original functions removed from the link and the
register trace matching.

### Phase 5: standalone
- Link with no original objects. Wi-Fi (STA, AP), BLE and coexistence
  smoke tests; light-sleep and modem-sleep wake paths; full vs partial
  calibration; all supported chip revisions.

### Phase 6: more targets
- Factor common code; port to the next target (s2/s3 stay on Xtensa; c3 is
  the cleanest RISC-V one; c2 and c6 are small because ROM does most of the
  work). Add `libbtbb` if wanted.

## 6. Clean-room process

The rules are in README.md. How they are applied here:

- Two roles. The **analyst** reads the blob and writes `spec/`. The
  **implementer** reads `spec/`, public Espressif headers and datasheets,
  and writes `src/`. When both roles are played by AI sessions, they are
  separate sessions; the implementer session is given no access to
  `build/`, the blob or the analyst's conversation.
- Verification compares behaviour (register traces, RF measurements),
  not code.
- Naming. Committed files use only names that are public interface:
  symbols that open sources (ESP-IDF, CedarMAC), public headers or ROM
  linker scripts already name, or that another binary staying in the
  image imports, because the replacement must export or import them to
  link. Internal names from the original (private functions,
  variables, structure members, object and source file names) are not
  written into this repository, not in specs, code, scripts or this
  roadmap. Specs refer to internal things by what they do; the trace
  back to the binary is by address range in the pinned library.
- Limits, stated plainly: an AI model playing both roles in separate
  sessions is weaker separation than two human teams. Whether the result is free of the original's Apache 2.0 terms is
  a legal question this process is designed to support, not one it can
  settle. Worth a lawyer's review before choosing a licence that depends
  on it.

## 7. Risks

- Calibration algorithms are undocumented analogue procedures; behaviour
  equivalence can be shown by traces, RF quality only by measurement.
- A replacement PHY is outside the module's FCC/CE certification. Bench and
  research use only unless re-certified.
- Blob versions move with each IDF release; the work is pinned to one hash
  and re-diffed on update.
- Chip revisions (ECO) change ROM contents and which functions are patched.

## 8. Related public work

Looked up on 2026-12-20; none of it covers the PHY library itself.

- esp32-open-mac (github.com/esp32-open-mac): an open Wi-Fi MAC for the
  ESP32. It documents the MAC-side registers needed to send and receive
  and keeps Espressif's PHY library for initialisation and calibration;
  its authors name PHY init as the hard part and mention a mechanical
  translation as a possible future route. Its QEMU fork models enough
  Wi-Fi registers for a station to associate.
- "Reverse Engineering the ESP32-C3 Wi-Fi Drivers ..." (arXiv
  2501.17684): the same approach on the ESP32-C3.
- Cayre et al., WOOT '23: analysis of the ESP32 Bluetooth Low Energy
  stack and its hardware interface.
- ESP-IDF's own `soc/bb_reg.h` and the Rust `esp32` peripheral crate
  name one baseband register; Espressif's ESP8266 "PHY init bin
  parameter configuration guide" documents an older 128-byte init data
  layout that may help with the init-data fields still unexplained.

No public description of the RF synthesiser, the internal I2C blocks or
the calibration algorithms was found, and no openly licensed
implementation of this PHY. Anything that is leaked vendor source is
out of bounds for this project and must not be read.
