# cedarphy

An independent, open-source reimplementation of Espressif's PHY library
(`libphy.a`), the binary blob in ESP-IDF that initialises and calibrates
the radio. Built by reverse engineering, under clean-room rules.

**Status: early analysis. Nothing here drives a radio yet.**

First target is the classic ESP32. See [ROADMAP.md](ROADMAP.md) for the
survey of the original library and the planned order of work.

## Layout

- `analysis/`: scripts that unpack and examine the original library.
  Their output goes to `build/` and is never committed.
- `spec/`: written specifications of what the PHY does: registers,
  sequences, algorithms, external interfaces. Start with
  `spec/interface.md`.
- `src/`: the portable implementation, written from `spec/` only.
  `target/esp32/`: its hardware layer and entry points for the ESP32,
  also from `spec/` only.
- `tests/`: host tests with a fake hardware layer (`make -C tests check`)
  and `tests/idf_app/`, a small firmware that links the hybrid build.
- `idf/cedarphy/`: ESP-IDF component for the hybrid build, in which
  cedarphy runs beside the original library (`spec/hybrid_link.md`).

The analysis scripts read the original library from an ESP-IDF checkout;
set `IDF_PATH` or keep it at `../esp-idf`.

## Clean-room rules

The goal is code that owes nothing to the original except behaviour, so
that it can carry whatever licence its authors choose.

1. **Nothing derived from the blob is committed.** Disassembly, decompiler
   output and declarations dumped from debug info stay in `build/`.
2. **Knowledge crosses over only as specification.** `spec/` describes
   behaviour in prose, tables and register sequences. It does not contain
   original code, pseudo-code transcribed from it, or the original
   internal structure.
3. **Implementation is written from `spec/` alone**, by someone (or an
   agent session) that has not read the disassembly, with its own
   structure and its own internal names.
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

A replacement PHY is outside the FCC/CE certification of any module it runs
on, and wrong calibration can transmit out of band. This is for bench and
research use.

## Licence

Not chosen yet. This project is not affiliated with or endorsed by
Espressif Systems and contains no Espressif code.
