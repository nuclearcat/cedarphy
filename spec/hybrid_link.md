# Hybrid link on the ESP32 target

How the portable code is built into firmware beside the original
library (milestones M1 and M2). Everything named here is public: the
exported link names of `spec/interface.md`, ESP-IDF functions, and the
ROM table of `spec/rom_table.md`.

## Mechanism

The firmware is linked with the linker option `--wrap=NAME` for every
entry point taken over. A call to `NAME` then reaches `__wrap_NAME`, which the target code defines. The original
stays reachable as `__real_NAME`.

This includes the calls the original library makes to these functions
itself, wherever the call goes through the symbol (calls between its
object files, and between separately placed functions of one file). So
the original's initialisation and its other code run the replacements
too, and a replacement can be entered before initialisation has
finished.

## Entry points taken over in M1

| Link name | Signature | Does |
|-----------|-----------|------|
| `chip_v7_set_chan_nomac` | `void (uint8_t channel, uint8_t bw_cfg)` | channel set, `spec/channel_change.md` 1 |
| `disable_wifi_agc` | `void (void)` | AGC disable |
| `enable_wifi_agc` | `void (void)` | AGC enable |
| `phy_dis_hw_set_freq` | `void (void)` | hardware frequency switching off |
| `phy_en_hw_set_freq` | `void (void)` | hardware frequency switching on |

Each `__wrap_` function that needs state:

1. resets a statically allocated state structure,
2. imports the original's state (`spec/state.md`) through the map
   returned by `const struct cedar_orig_map *cedar_shim_orig_map(void)`,
3. runs the portable entry point,
4. exports the state back through the same map.

Step 4 is done only by wrappers whose portable entry point can change
state. Of the five, that is the channel set alone;
`phy_en_hw_set_freq` reads one flag and does steps 1 to 3, and the
other three use no state. An export writes back everything it covers,
so a needless one could undo a change the original made in between.

`cedar_shim_orig_map` is supplied by a separate shim file, which is the
only place that knows the original's variable names. It returns a
pointer to a map that is valid for the life of the program.

The original gives no protection against two tasks being inside these
entry points at once, and none is added.

## Hardware layer on the target

| HAL function | Target implementation |
|--------------|-----------------------|
| register read | `esp_dport_access_reg_read(addr)` |
| raw register read | one volatile 32-bit load |
| register write | one volatile 32-bit store |
| delay | `ets_delay_us(us)` |
| internal I2C read, write, masked read, masked write | ROM-table entries 38, 40, 41, 42 |
| kept ROM entries (11, 24, 61, 99) | the same entry of the ROM table |
| critical section enter, exit | `phy_enter_critical()`, `phy_exit_critical(level)` |
| crystal query | `rtc_get_xtal()` |
| log | `phy_printf`, printf-style: format exactly `"%s"`, the message as its argument |

The ROM table is reached through the exported variable `g_phyFuns`: a
pointer to an array of 106 function pointers, indexed by entry number.
It is set early in the original's initialisation, before that
initialisation first calls any of the entry points above. Each entry is called with the
signature `spec/rom_table.md` gives for it; the calls use the normal C
calling convention.

Declarations for the ESP-IDF functions above are written out in the
target file (prototypes as in the ESP-IDF sources); the target code
includes no ESP-IDF header, so it also builds outside ESP-IDF.
`rtc_get_xtal` returns an enumeration there; declare it as returning
`int`, which has the same size and calling convention on this target.

None of this code has to be in RAM: the original's versions of these
entry points call into flash-resident code themselves.
