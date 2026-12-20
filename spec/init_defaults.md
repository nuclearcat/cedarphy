# Initialisation: reset, defaults, internal I2C, parallel bus, sequencer programming

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.
Addresses in "Observed at" are in the reference ELF built by
`analysis/extract.py`. ROM functions are named by their public
ROM linker-script name and their ROM-table entry number
(`spec/rom_table.md`); they were read in the ROM ELF
(`esp32_rev0_rom.elf`).

This file is the step-exact specification of units 2 and 4 of
`spec/init_overview.md` section 4:

- unit 2: reset of the RF digital part, TX/RX force, internal I2C
  access (the replaced low-level entries 37 and 39, the ROM wrappers
  38, 40, 41, 42, the burst write, the master reset), the parallel bus
  primitives (replaced entries 43, 46, 48, 54; ROM entries 44, 45, 47,
  49..53, 55), the sample clock gates (entries 15, 16), the register
  and internal I2C defaults, the gain memory defaults (entry 12) and
  the analogue gain words: steps A1..A5, A8, B1, B13 and the first
  half of B14 of `spec/init_overview.md` section 3;
- unit 4: programming of the hardware channel sequencer (step A7),
  with the tables it loads.

Everything here runs on every boot, with or without stored calibration
data; the two modes differ for these units only in step A6 (section
6.8), which belongs to unit 3. The entry point that sequences the
phases (unit 1) is in `spec/init_entry.md`; the baseband half
that calls sections 8, 9 and 4.2 is in `spec/init_baseband.md`.

## Contents

1. Conventions, registers
2. Internal I2C access
3. Parallel bus primitives
4. Sample clock gates and the TX/RX force
5. Reset of the RF digital part
6. The RF half: steps A1..A8
7. Hardware channel sequencer programming (step A7)
8. Gain memory defaults (step B1, ROM-table entry 12)
9. Analogue gain words (step B13)
10. State
11. How this was checked
12. Open points

## 1. Conventions, registers

As in `spec/channel_change.md`:

- "Read" of a peripheral register means through
  `esp_dport_access_reg_read(address)`. Where a step says
  **plain load** the original reads the address directly, and the
  address is given in the form the original uses (0x6000xxxx is the
  second view of 0x3ff4xxxx, `spec/glossary.md` 1.1).
- Writes are plain 32-bit stores.
- `R[h:l] <- v` and "bit n <- b" are one read followed by one write
  that replaces that field and keeps the rest. **Every such line is its
  own read-modify-write**, also when several follow each other on the
  same register. "write `R <- v`" is a store without a read.
- Delays are `ets_delay_us`.
- "Entry n" is a call through the ROM function table
  (`g_phyFuns`), so a replaced entry is reached also from ROM code.
- Internal I2C registers are written block/host/register, for example
  0x62/1/0.
- "Diagnostic print" is a call of `phy_printf`; the wording is free
  and it has no effect on the hardware.

Registers (labels of existing specs reused; new labels are
provisional):

| Label | Address | Fields used here |
|-------|---------|------------------|
| `BBCFG` | 0x3ff00024 (`DPORT_WIFI_BB_CFG_REG`) | bit 1 |
| `CRST` | 0x3ff000d0 (`DPORT_CORE_RST_EN_REG`) | bits 1:0 |
| `ANA` | 0x3ff48030 (`RTC_CNTL_ANA_CONF_REG`) | bits 31..27 |
| `SYSCLK` | 0x3ff66000 (`APB_CTRL_SYSCLK_CONF_REG`) | bit 10 |
| `MC`, `MD` | 0x3ff45034, 0x3ff45038 | gain memory port: `MC` [17:8]; `MD` data |
| | 0x3ff450d8, 0x3ff450dc, 0x3ff45114 | one bit each (section 6.3) |
| `PL0..PL5` | 0x3ff46030 + 4k, k = 0..5 | two 16-bit list descriptors each (section 8) |
| | 0x3ff4604c | [15:8] |
| `PF` | 0x3ff46094 | parallel bus force: bit 0 forced mode, bit 1 strobe, [5:2] bus, [14:6] value, [16:15] word |
| | 0x3ff4609c | bits 14, 27 |
| `TRX` | 0x3ff460a0 | [9:8], [11:10], [13:12] TX/RX force; [15:14] RX sample clock; [17:16] TX sample clock; bit 24; bit 31 force strobe busy |
| `PRD0..PRD3` | 0x3ff460a8, +4, +8, +0xc (used as 0x600060a8..) | read-back of parallel bus words |
| | 0x3ff460b8 | bit 29 |
| `I2CM(h)` | 0x3ff4e000 + 4h, h = 0..4 | command word of internal I2C master h: [7:0] block, [15:8] register, [23:16] data, bit 24 write, bit 25 busy |
| `ANACFG` | 0x3ff4e044 (`ANA_CONFIG_REG`) | [17:8] |
| `FSW`, `FST` | 0x3ff4e0c4, 0x3ff4e168 | as in `spec/channel_change.md`; here also [14:10], [19:16], [23:20], bits 24, 29, 30 |
| | 0x3ff4e0c8..0x3ff4e12c, 0x3ff4e164 | sequencer configuration (section 7) |
| | 0x3ff5c02c | [31:24], bit 23 |
| | 0x60033c00 | microsecond counter, plain loads |
| | 0x60033d38 | [31:16] |

**Meaning (not normative).**

- `CRST` bit 0 is `DPORT_WIFIBB_RST` and bit 1 `DPORT_FE_RST`
  (**Known**, `soc/dport_reg.h`): reset of the Wi-Fi baseband and of
  the RF front-end digital part.
- `ANA`: bit 31 `RTC_CNTL_PLL_I2C_PU`, bit 30
  `RTC_CNTL_CKGEN_I2C_PU`, bit 28 `RTC_CNTL_RFRX_PBUS_PU`, bit 27
  `RTC_CNTL_TXRF_I2C_PU` (**Known**, `soc/rtc_cntl_reg.h`); bit 29
  has no public name (**Guess**: the power-up of a fifth analogue
  interface). They power the internal I2C and parallel bus interfaces
  of the analogue blocks (**Likely**).
- `SYSCLK` bit 10 is `APB_CTRL_CLK_320M_EN` (**Known**,
  `soc/apb_ctrl_reg.h`).
- `ANACFG`: `ANA_CONFIG_REG` with the 10-bit field
  `ANA_CONFIG_M` at [17:8]; public headers say "clear bit 17 to
  enable BBPLL", "clear bit 14 to enable APLL", and "all ten bits set
  disables the internal I2C bus for all blocks" (**Known**,
  `soc/regi2c_defs.h`, `hal/regi2c_ctrl_ll.h`). So each bit gates
  the I2C slave of one analogue block, active low (**Known** for two
  bits, **Likely** for the rest, table in 2.2).
- `I2CM(h)`: one store performs a whole register access; bit 25 is
  set while it is in progress (**Likely**).
- `PF`, `PRD`, `TRX`: see the notes in sections 3 and 4.
- `MC` [17:8]: see the note in section 8.

## 2. Internal I2C access

Four layers. The library and ROM code call entries 38, 40, 41 and 42
(ROM functions, kept); these call entries 37 and 39, which the library
replaces. The I2C defaults of section 6.6 bypass all of them and store
command words directly (2.4).

### 2.1 Entry 39 (replaced): write one register

`void (uint8_t block, uint8_t host, uint8_t reg, uint8_t data)`,
ROM name `rom_chip_i2c_writeReg`. Observed at
0x400836e8..0x40083795. Each argument is truncated to 8 bits.

1. `s <- phy_enter_critical()`.
2. `pause` <- 1 if `host < 2`, else 0.
3. If the initialised flag (0x3ffb0044) is 0 and `pause` is 1:
   `phy_dis_hw_set_freq()` (`spec/channel_change.md` 6, "Off"), then
   `FSW` bit 8 <- 0 (one more read-modify-write, although "Off" has
   just cleared the bit).
4. `M` = `I2CM(host)` = 0x3ff4e000 + 4 x `host` (no range check).
   Read `M` until bit 25 is 0 (at least one read, no limit).
5. Write `M <- block | 0x01000000 | (reg << 8) | (data << 16)`.
6. Read `M` until bit 25 is 0 (at least one read, no limit).
7. If the initialised flag (read again) is 0 and `pause` is 1:
   `phy_en_hw_set_freq()` (`spec/channel_change.md` 6, "On").
8. `phy_exit_critical(s)`.

With nothing busy and the initialised flag set this is 3 accesses:
read, write, read.

### 2.2 Entry 37 (replaced): read one register

`uint8_t (uint8_t block, uint8_t host, uint8_t reg)`, ROM name
`rom_chip_i2c_readReg`. Observed at 0x400835dc..0x400836bf. Each
argument is truncated to 8 bits.

1. `s <- phy_enter_critical()`.
2. `pause` and the sequencer pause exactly as 2.1 steps 2 and 3.
3. `sel` <- the select bit of `block` from the table below; 0 for a
   block outside 0x62..0x6d.
4. `ANACFG`: read, write `(value AND 0xfffc00ff) OR 0x0003f000`
   (bits [17:12] set, bits [11:8] cleared).
5. `ANACFG`: read, write `value AND NOT sel`.
6. `M` = `I2CM(host)`. Read `M` until bit 25 is 0 (at least one
   read, no limit).
7. Write `M <- block | (reg << 8)` (bit 24 clear: a read command).
8. Read `M` until bit 25 is 0 (at least one read, no limit).
9. Read `M` once more; the result is bits [23:16] of this last
   value.
10. If the initialised flag (read again) is 0 and `pause` is 1:
    `phy_en_hw_set_freq()`.
11. `phy_exit_critical(s)`. Return the result.

With nothing busy and the initialised flag set this is 8 accesses.

Select bits (a read-only table of twelve words, observed at
0x3f400978):

| Block | 0x62 | 0x63 | 0x64 | 0x65 | 0x66 | 0x67 | 0x68 | 0x69 | 0x6a | 0x6b | 0x6c | 0x6d |
|-------|------|------|------|------|------|------|------|------|------|------|------|------|
| `sel` | 0x800 | 0x200 | 0x100 | 0x10000 | 0x20000 | 0x400 | 0x8000 | 0 | 0x2000 | 0x1000 | 0 | 0x4000 |

Oddities, reproduced as observed:

- Step 4 already clears bits [11:8], so step 5 changes nothing for
  blocks 0x62, 0x63, 0x64 and 0x67; both read-modify-writes are made
  all the same.
- Only the read touches `ANACFG`; the write of 2.1 does not.
- The sequencer is paused for hosts 0 and 1 only, and never while the
  initialised flag is set, i.e. never during `register_chipv7_phy`
  or `phy_wakeup_init`, which park the sequencer themselves.

**Meaning (not normative).** The hardware sequencer uses masters 0
and 1 for its own writes (section 7), so software must stop it before
using them and let it go afterwards (**Likely**). Steps 4 and 5 of
the read enable the slave of the addressed block: for 0x66 and 0x6d
the bits are the public `I2C_BBPLL_M` and `I2C_APLL_M`
(**Known**); blocks 0x62, 0x63, 0x64, 0x67 have their bits in [11:8],
which are left enabled all the time (**Likely**: the RF blocks the
sequencer must always reach). Bit 24 of the command word selects
write (**Known** from use), the data byte of a read comes back in
[23:16] (**Known** from use).

### 2.3 ROM entries 38, 40, 41, 42

Kept ROM functions, described because their internal calls go through
the table to 2.1 and 2.2.

- Entry 38, `rom_i2c_readReg(block, host, reg)` (ROM 0x40004148):
  entry 37 with the three arguments truncated to 8 bits; returns its
  result.
- Entry 40, `rom_i2c_writeReg(block, host, reg, data)` (ROM
  0x400041a4): entry 39 with the four arguments truncated to 8 bits.
- Entry 41, `rom_i2c_readReg_Mask(block, host, reg, msb, lsb)` (ROM
  0x400041c0): `v` <- entry 38 (called through the table, not
  entry 37 directly); returns
  `(v >> lsb) AND ((1 << (msb - lsb + 1)) - 1)`, 8 bits.
- Entry 42, `rom_i2c_writeReg_Mask(block, host, reg, msb, lsb, data)`
  (ROM 0x400041fc): `v` <- entry 38; `mask` =
  `((1 << (msb - lsb + 1)) - 1) << lsb`; entry 40 with
  `((v AND NOT mask) OR (data << lsb)) AND 0xff`. `data` is
  truncated to 8 bits but **not** to the field width, so bits of
  `data` above the field are ORed into the register above the
  field. The pointers of entries 38 and 40 are both fetched from the
  table before the read.

One masked write is therefore 11 accesses when nothing is busy (8 for
the read, 3 for the write).

### 2.4 Burst write to the I2C masters

Observed at 0x40083d48..0x40083db9. Input: `n` (8 bits) and four
byte arrays of `n` items: block, host, register, data. Called
directly, not through the table; only section 6.6 uses it.

1. If `n` is 0, return.
2. For `i` = 0..n-1 in order: write
   `I2CM(host[i]) <- block[i] | 0x01000000 | (data[i] << 16) | (reg[i] << 8)`.
   No read before or between the stores.
3. For `i` = 0..n-1 in order: read `I2CM(host[i])` until bit 25 is
   0 (at least one read each, no limit).

No critical section of its own, no sequencer pause, no `ANACFG`
access. The hosts within one call are all different in practice,
which is what lets the commands overlap.

**Meaning (not normative).** Starts one write on each of several
masters and then waits for all of them, instead of one at a time: the
five masters work in parallel (**Likely**). It saves time on wake
from sleep, where the defaults are rewritten on every wake
(**Likely**).

### 2.5 I2C master reset

Observed at 0x40081ba0..0x40081bf9. Called from
`register_chipv7_phy` phase 2 and from `phy_wakeup_init`.

For `h` = 0, 1, 2, 3, 4 in order:

1. `t0` <- plain load of 0x60033c00.
2. Read `I2CM(h)`. If bit 25 is 0, this master is done; continue
   with the next `h`.
3. `t` <- plain load of 0x60033c00. If `t - t0` (unsigned 32-bit
   difference) is less than 3, go back to step 2.
4. Otherwise: diagnostic print (with `h`); write `I2CM(h) <- 0`;
   then read `I2CM(h)` until bit 25 is 0 (at least one read, no
   limit). Continue with the next `h`.

With no master busy this is ten accesses: for each master one plain
load and one read.

**Meaning (not normative).** A master that is still busy 3 us after
the check started is considered stuck (a transfer cut off by the reset
of section 5 or by sleep) and its command word is zeroed to abort it
(**Likely**). `t0` is taken once per master, not per poll
(**Known**).

## 3. Parallel bus primitives

The parallel bus carries 9-bit control words from the digital part to
the analogue blocks. A word is addressed by (bus, word): bus 0..5,
word 1 or 2. In normal operation the words come from the gain memory;
in forced mode software sets them one at a time through `PF`.

### 3.1 Entry 43 (replaced): forced mode on or off

`void (bool on)`, ROM name `rom_pbus_force_mode`. Observed at
0x400d8ea8..0x400d8f71. `on` is truncated to 8 bits.

`on` not 0:

1. 0x3ff4609c bit 27 <- 0.
2. `PF` bit 0 <- 1.

`on` = 0:

1. `PF` bit 0 <- 0.
2. 0x3ff4609c bit 27 <- 0.
3. Read `BBCFG`. If bit 1 is 0, return.
4. Delay 1 us.
5. 0x3ff5c02c [31:24] <- 0x32.
6. 0x3ff5c02c bit 23 <- 1.
7. Delay 2 us.
8. 0x3ff5c02c bit 23 <- 0.

### 3.2 Entry 48 (replaced): enter forced mode

`void (void)`, ROM name `rom_pbus_debugmode`. Observed at
0x40083dd0..0x40083df6.

1. Entry 43 with 1.
2. Read `PF`. If bit 0 is 0: diagnostic print.

### 3.3 Entry 49 (ROM): back to memory-driven mode

`rom_pbus_workmode()`, ROM 0x4000446c: entry 43 with 0.

### 3.4 Entry 46 (replaced): force one word

`void (uint8_t bus, uint8_t word, uint16_t value)`, ROM name
`rom_pbus_force_test`. Observed at 0x40083e14..0x40083e74. `bus` and
`word` are truncated to 8 bits, `value` to 16.

1. Read `PF`; write
   `(old AND 0xfffe0001) OR (((value << 6) OR (bus << 2) OR (word << 15)) AND 0x1fffc) OR 2`.
   So [5:2] <- `bus`, [14:6] <- `value` (low 9 bits), [16:15] <-
   `word`, bit 1 <- 1; bit 0 and bits [31:17] are kept. Bits of an
   argument that do not fit its field spill into the next field before
   the mask is applied (a `bus` above 15 reaches the value field);
   callers stay inside the ranges.
2. Read `TRX` until bit 31 is 0 (at least one read, no limit).
3. `PF` bit 1 <- 0.

Five accesses when the strobe is not busy.

### 3.5 Entries 44, 45, 47 (ROM): read a word back

- Entry 44, `rom_pbus_rd_addr(bus, word)` (ROM 0x40004334): the
  address in the table below.
- Entry 45, `rom_pbus_rd_shift(bus, word)` (ROM 0x40004374): the
  shift in the table below.
- Entry 47, `uint16_t rom_pbus_rd(bus, word)` (ROM 0x40004414):
  entry 44, then entry 45 (both through the table), then one **plain
  load** of the address, and returns `(value >> shift) AND 0x1ff`.
  The address is in the 0x6000xxxx form.

| bus | word | Address | Shift |
|----:|-----:|---------|------:|
| 0 | any | 0x600060a8 | 9 |
| 1 | 1 | 0x600060a8 | 0 |
| 1 | not 1 | 0x600060ac | 18 |
| 2 | 1 | 0x600060ac | 9 |
| 2 | not 1 | 0x600060ac | 0 |
| 3 | 1 | 0x600060b0 | 18 |
| 3 | not 1 | 0x600060b0 | 9 |
| 4 | 1 | 0x600060b0 | 0 |
| 5 | 1 | 0x600060b4 | 0 |

For bus 4 or 5 with a word other than 1, and for a bus above 5, the
ROM functions return values that mean nothing (the shift is whatever
a register happened to hold). No caller does that; an implementation
may do anything memory-safe.

### 3.6 Entry 55 (ROM): force the four DC words

`rom_pbus_set_dco(uint16_t *p)`, ROM 0x40004638. Four calls of
entry 46, in this order:

| Call | bus | word | value |
|-----:|----:|-----:|-------|
| 1 | 2 | 1 | `p[0]` |
| 2 | 3 | 1 | `p[1]` |
| 3 | 2 | 2 | `p[2]` |
| 4 | 3 | 2 | `p[3]` |

### 3.7 Entries 51, 52, 53 (ROM): receive and transmit chain words

All are sequences of entry 46 calls (bus, word, value), in the order
given.

- Entry 51, `rom_pbus_xpd_rx_off()` (ROM 0x40004508): (0, 1, 0);
  (1, 1, 0); (1, 2, 0).
- Entry 52, `rom_pbus_xpd_rx_on(uint16_t g)` (ROM 0x4000453c):
  (4, 1, 0); (5, 1, 0); (0, 1, 0x184); (1, 1, 0x189); (1, 2, `g`).
- Entry 53, `rom_pbus_xpd_tx_off()` (ROM 0x40004590): (4, 1, 0);
  (5, 1, 0); (1, 1, 0); (1, 2, 0); (0, 1, 0).

### 3.8 Entry 50 (ROM): force an RX gain code

`rom_pbus_set_rxgain(uint32_t v)`, ROM 0x40004480. Not used by the
procedures of this file (unit 12 uses it); specified here with the
other bus primitives.

1. `r` <- entry 47 with (0, 1).
2. `w2` <- the bits of `v` rearranged:

   | `w2` bit | 8:6 | 5 | 4 | 3 | 2 | 1 | 0 |
   |----------|-----|---|---|---|---|---|---|
   | from `v` bit | 2:0 | 3 | 4 | 5 | 6 | 7 | 8 |

3. `w1` <- `(r AND 0x185) OR (v[10] << 1) OR (v[14:11] << 3)`.
4. Entry 46 with (1, 2, `w2`).
5. Entry 46 with (0, 1, `w1`).

Bits 9 and 15..31 of `v` are not used.

### 3.9 Entry 54 (replaced): transmit chain on

`void (uint16_t pa, uint16_t bb)`, ROM name `rom_pbus_xpd_tx_on`.
Observed at 0x400d8f7c..0x400d901b. Both arguments are truncated to
16 bits. Not used by the procedures of this file (units 7 to 10 use
it).

1. Entry 46 with (0, 1, 1).
2. Entry 46 with (1, 1, 124).
3. Entry 55 with the four words 0x100, 0x100, 0x100, 0x100.
4. Entry 46 with (1, 2, `bb`).
5. If bit 8 of `pa` is set: `r` <- entry 47 with (1, 1); entry 46
   with (1, 1, `r OR 2`).
6. Entry 46 with (4, 1, 127).
7. Entry 46 with (5, 1, `pa`) (all 16 bits are passed; entry 46
   keeps the low 9).

**Meaning (not normative).**

- `PF`: bit 0 selects software-forced words instead of the gain
  memory; a word is latched by the pulse on bit 1, and `TRX` bit 31
  is the "transfer in progress" flag of that latch (**Likely**, from
  the sequence; the wait has no time-out).
- 0x3ff4609c bit 27: **Guess** a second force or test select that
  must be off in both modes; it is only ever cleared.
- Leaving forced mode while the baseband is enabled (`BBCFG` bit 1,
  **Likely** the baseband enable that `phy_close_rf` clears) pulses
  a forced RX gain index: 0x3ff5c02c [31:24] is the forced index and
  bit 23 its enable (`spec/glossary.md`), so index 50 is applied for
  2 us. **Likely** this makes the hardware reload the bus from the
  gain memory, which it otherwise does only when the gain index
  changes. During init the bit is 0 at steps A5 and B13 (the reset of
  section 5 cleared it), so the pulse does not happen there.
- What the words are (**Likely** unless marked, from which procedure
  forces what):

  | bus, word | Content | Values seen |
  |-----------|---------|-------------|
  | 0, 1 | chain enables | 0x184 receive on, 1 transmit on, 0 all off; entry 50 keeps bits 8, 7, 2, 0 and sets the RF gain bits 6:3 and bit 1 |
  | 1, 1 | second enable word | 0x189 receive on (0x18b in section 9), 124 transmit on (bit 1 added when bit 8 of the PA code is set), 0 off |
  | 1, 2 | baseband gain | RX gain bits in receive, the TX baseband gain code in transmit |
  | 2, 1; 3, 1; 2, 2; 3, 2 | four DC offset correction words | 0x100 is neutral (`spec/state.md`, "RX DC tables") |
  | 4, 1 | transmit driver setting | 127 on, 0 off (**Guess**: a 7-bit gain or bias code) |
  | 5, 1 | PA code | the PA code of `spec/tx_power.md` 9 |

  The read-back registers pack three 9-bit words each (shifts 0, 9,
  18), which fixes the word width (**Known** arithmetic).

## 4. Sample clock gates and the TX/RX force

### 4.1 Entries 15 and 16 (replaced)

- Entry 15, `void (bool en)`, ROM name `rom_set_txclk_en`.
  Observed at 0x400800e0..0x40080108. `TRX[17:16]` <- 3 if `en`
  (truncated to 8 bits) is not 0, else 0.
- Entry 16, `void (bool en)`, ROM name `rom_set_rxclk_en`.
  Observed at 0x4008011c..0x40080144. `TRX[15:14]` <- 3 if `en`
  (truncated to 8 bits) is not 0, else 0.

One read-modify-write each. Neither is called by the procedures of
this file; units 7 to 13 use them.

### 4.2 TX/RX force on or off

Observed at 0x40083eb0..0x40083f64. Input `on`, truncated to 8
bits. Called with 1 at the end of the reset (section 5) and with 0 by
the baseband half (step B14).

`on` not 0:

1. `TRX[13:12]` <- 2. Delay 1 us.
2. `TRX[11:10]` <- 2. Delay 1 us.
3. `TRX[9:8]` <- 2. Delay 1 us.

`on` = 0:

1. `TRX[11:10]` <- 0.
2. `TRX[9:8]` <- 0.
3. `TRX[13:12]` <- 0.

No delays when releasing.

**Meaning (not normative).** Three two-bit "force" fields, each
**Likely** {force enable, forced value} with 2 = "forced to off".
[11:10] and [9:8] are the transmitter and receiver pair that
`spec/glossary.md` describes as "8, 0xa parks first one then
both" (**Likely**); [13:12] is a third chain element forced off first
and released last (**Guess**: the PA or the antenna switch control).
The clock gates of 4.1 sit next to them in the same register
(**Likely**).

## 5. Reset of the RF digital part

Observed at 0x400d3e04..0x400d3e79. Called once, from
`register_chipv7_phy` phase 1, after the ROM table replacements
are installed.

1. `disable_wifi_agc()` (`spec/channel_change.md` 2).
2. `BBCFG` bit 1 <- 0.
3. `CRST[1:0]` <- 3. Delay 1 us.
4. `CRST[1:0]` <- 0.
5. `ANA`: read, write `value AND 0x27ffffff` (bits 31, 30, 28, 27
   cleared; bit 29 kept). Delay 1 us.
6. TX/RX force on (4.2 with 1).

27 accesses, counting the five delays.

**Meaning (not normative).** Stop the receiver logic, gate the
baseband, pulse the baseband and front-end resets for 1 us, remove
the supplies of the analogue interfaces so the analogue blocks fall
back to their power-on register values, and hold transmitter and
receiver off until the defaults are in place (**Likely**; register
names **Known**, section 1).

## 6. The RF half: steps A1..A8

Observed at 0x400daa94..0x400dab19. Called from
`register_chipv7_phy` phase 7. No arguments.

1. (A1) Bias (6.1).
2. (A2) Power-up and clock enables (6.2) with `wake` = 0.
3. (A3) Synthesiser register probe (6.5).
4. (A4) Internal I2C defaults (6.6).
5. (A5) If the re-entry flag (0x3ffb0042) is 0 or the initialised flag
   (0x3ffb0044) is 0 (always true here): park the parallel bus (6.7).
6. (A6, A7, A8) The sequencer driver (6.8). The original passes two
   arguments (2 and 4) that the callee does not use.

### 6.1 Bias (A1)

Observed at 0x400d9510..0x400d953e. Two writes through entry 40:

1. 0x6a/2/2 <- 0x68.
2. 0x6a/2/0 <- the bias value (0x3ffb002f; 38 unless a probe has
   changed it).

### 6.2 Power-up and clock enables (A2)

Observed at 0x40081c1c..0x40081c77. Input `wake` (8 bits): 0 from
the RF half, 1 from `phy_wakeup_init`.

1. 0x66/4/12 <- 0 through entry 40.
2. `ANA`: read, write `value OR 0xf8000000`.
3. `SYSCLK` bit 10 <- 1.
4. If `wake` is 0: front-end register defaults (6.3), then
   sequencer register defaults (6.4).

### 6.3 Front-end register defaults

Observed at 0x400d3688..0x400d3736. Seven read-modify-writes in this
order:

| # | Register | Update |
|--:|----------|--------|
| 1 | `TRX` (0x3ff460a0) | bit 24 <- 1 |
| 2 | 0x3ff45114 | bit 9 <- 1 |
| 3 | 0x3ff450dc | [31:30] <- 3 |
| 4 | 0x3ff450d8 | bit 25 <- 1 |
| 5 | 0x3ff460b8 | bit 29 <- 1 |
| 6 | 0x3ff4609c | bit 14 <- 1 |
| 7 | 0x3ff4604c | [15:8] <- 0xc8 |

### 6.4 Sequencer register defaults (A2 and A8)

Observed at 0x400d35a4..0x400d3632. Six read-modify-writes of
`FSW`, in this order:

| # | Update |
|--:|--------|
| 1 | [19:16] <- 2 |
| 2 | [23:20] <- 4 |
| 3 | bit 24 <- 1 |
| 4 | bit 30 <- 1 |
| 5 | bit 29 <- 0 |
| 6 | [14:10] <- 11 |

### 6.5 Synthesiser register probe (A3)

Observed at 0x400d954c..0x400d95ba.

1. `bad` <- 0. For `i` = 0, 1, 2, 3 in order: read 0x62/1/`i`
   through entry 38; if the value differs from `E[i]`, `bad` <-
   `bad + 1`. `E` = {0x30, 0x80, 0x08, 0x71} (read-only data,
   observed at 0x3f400914). All four reads are always made.
2. If `bad` is not 0: the bias value (0x3ffb002f) <- 0x2a, and
   0x6a/2/0 <- 0x2a through entry 40.

### 6.6 Internal I2C defaults (A4)

Observed at 0x40084154..0x40084426. Also called from
`phy_wakeup_init`.

1. `s <- phy_enter_critical()`.
2. Three reads through entry 38, in this order: `r10` <- 0x66/4/10,
   `r11` <- 0x66/4/11, `r9` <- 0x66/4/9.
3. Eight burst writes (2.4), batches 1 to 8 of the table below, each
   batch one call with its rows in the order given.
4. Bluetooth filter registers (below).
5. If the crystal select (board parameter block offset 1,
   0x3ffb01a9) is 1: baseband PLL trim for the 26 MHz crystal
   (below).
6. `phy_exit_critical(s)`.

| Batch | Block/host | Register | Data |
|------:|------------|---------:|------|
| 1 | 0x63/0 | 1 | 0xf3 |
| 1 | 0x6b/2 | 3 | 0xa8 |
| 1 | 0x62/1 | 3 | 0x77 |
| 2 | 0x62/1 | 8 | 0x00 |
| 2 | 0x6b/2 | 4 | 0x07 |
| 2 | 0x66/4 | 10 | `(r10 AND 0xcf) OR 0x10` |
| 3 | 0x62/1 | 10 | 0xb0 |
| 3 | 0x6b/2 | 5 | 0x08 |
| 3 | 0x66/4 | 11 | `r11 AND 0xfe` |
| 4 | 0x62/1 | 9 | 0x07 |
| 4 | 0x6b/2 | 6 | 0xb8 |
| 5 | 0x62/1 | 0 | 0x30 |
| 5 | 0x6b/2 | 7 | 0x5d |
| 6 | 0x62/1 | 4 | 0xbf |
| 6 | 0x6b/2 | 10 | 0x74 |
| 7 | 0x67/1 | 9 | 0x71 |
| 7 | 0x68/3 | 0 | 0x63 |
| 7 | 0x6a/2 | 2 | 0x68 |
| 7 | 0x66/4 | 8 | 0x21 |
| 8 | 0x67/1 | 11 | 0x61 |
| 8 | 0x68/3 | 1 | 0x80 |
| 8 | 0x6a/2 | 0 | the bias value (0x3ffb002f), read when batch 8 is built |
| 8 | 0x66/4 | 9 | `(r9 AND 0xf0) OR 4` |

That is 23 command words; with nothing busy, 23 writes and 23 reads
after the 24 accesses of step 2.

Bluetooth filter registers, observed at 0x40084080..0x40084115. Seven
writes through entry 40, with `b0` = saved block offset 88 and `b1`
= saved block offset 89 (both uint8_t):

| # | Register | Data |
|--:|----------|------|
| 1 | 0x67/1/11 | 0x61 |
| 2 | 0x67/1/12 | 0x10 |
| 3 | 0x67/1/15 | 0xea |
| 4 | 0x67/1/7 | `(b0 - 2) AND 0xff` |
| 5 | 0x67/1/8 | `b0` |
| 6 | 0x67/1/5 | `(b1 - 2) AND 0xff` |
| 7 | 0x67/1/6 | `b1` |

Baseband PLL trim for the 26 MHz crystal, observed at
0x40083148..0x4008318f. Three masked writes through entry 42 (block,
host, register, msb, lsb, data):

1. (0x66, 4, 2, 7, 7, 1)
2. (0x66, 4, 5, 2, 0, 0)
3. (0x66, 4, 5, 7, 6, 1)

Oddities, reproduced as observed:

- 0x6a/2/2 and 0x6a/2/0 are written in A1 and again in batches 7 and
  8; 0x67/1/11 is written in batch 8 and again as the first Bluetooth
  filter write.
- With a zeroed saved block (first boot, before the RC calibration of
  unit 6 has run) `b0` and `b1` are 0 and registers 7 and 5
  receive 0xfe. Unit 6 writes the four registers again after it.
- The Bluetooth filter writes and the 26 MHz trim go through entries
  40 and 42 inside the critical section; these take the nested
  critical section of 2.1 and 2.2.

### 6.7 Parking the parallel bus (A5)

In the body of the RF half.

1. Entry 48 (forced mode).
2. Entry 55 with the four words 0x100, 0x100, 0x100, 0x100 (read-only
   data, observed at 0x3f40090c).
3. Entry 53 (transmit chain off).
4. Entry 51 (receive chain off).
5. Entry 49 (memory-driven mode).

70 accesses when the strobe is not busy and `BBCFG` bit 1 is 0.

### 6.8 Sequencer driver (A6, A7, A8)

Observed at 0x400da9c4..0x400daa6f. `flags` is the
calibration-done word, saved block offset 0.

1. (A6) If `flags` bit 4 is 0: synthesiser calibration at every
   frequency and frequency memory fill (unit 3, 0x400d9934; it sets
   bit 4). `flags` is read again afterwards.
2. (A7) If `flags` bit 13 is 0:
   1. Program the sequencer (section 7).
   2. Load the per-channel data for channel code 12
      (`spec/synthesiser.md` 2).
   3. 0x60033d38: read (through `esp_dport_access_reg_read`), write
      `(value AND 0x0000ffff) OR 0x0c800000`.
   4. `flags` bit 13 <- 1.
3. (A8) Sequencer register defaults (6.4), always.

**Meaning (not normative).**

- A1: 0x6a is the bias and reference block (`spec/glossary.md` 2).
  Register 0 is **Guess** the setting of a 1.2 V regulator that
  supplies the synthesiser: the probe of A3 changes it from 38 to 42,
  and the probe looks at the synthesiser block.
- A2: 0x66/4/12 is `I2C_BBPLL_BBADC_CAL_7_0` (**Known**,
  `soc/regi2c_bbpll.h`); ESP-IDF's clock code writes the same 0
  there. Then the supplies of the analogue interfaces come back and
  the 320 MHz clock is enabled (**Known** names).
- 6.3: all **Guess**. `TRX` bit 24, 0x3ff45114 bit 9, 0x3ff450d8
  bit 25, 0x3ff460b8 bit 29 and 0x3ff4609c bit 14 are single enables
  nothing else in the specified code touches; 0x3ff450dc [31:30] sits
  beside bits 27, 28, 11, 12 that the RX gain set-up sets (unit 11);
  0x3ff4604c [15:8] = 200 has the size of a delay or a count.
- 6.4: `FSW` [19:16] = 2 and [23:20] = 4 are the two timing fields
  the software retune zeroes and restores
  (`spec/channel_change.md` 5, **Likely**); [14:10] = 11 is the
  number of sequencer steps (**Likely**, the same field section 7
  writes); bits 24 and 30 set and bit 29 clear are **Guess** enables
  of the sequencer's I2C path. The defaults are applied twice because
  the sequencer programming in between rewrites [14:10] (**Likely**).
- A3: the four expected values are **Likely** the power-on contents
  of registers 0..3 of the synthesiser block, which the block has
  again after the reset of section 5 removed its supply. When they do
  not read back as expected the library selects the other bias value.
  **Guess**: this separates two silicon variants or detects a block
  that did not restart; which case is normal can only be seen on a
  board (open point). Note that the defaults written afterwards put
  0x30 into register 0 (the expected value) but 0x77 into register 3
  (expected 0x71).
- A4, blocks (**Likely**, `spec/glossary.md` 2): 0x62 synthesiser
  VCO (registers 0, 3, 4, 8, 9, 10), 0x63 divider (register 1), 0x6b
  transmitter (registers 3..7, 10), 0x67 channel filters (register 9
  = 0x71 is the 20 MHz bandwidth switch of `spec/bandwidth.md` 3;
  registers 11, 12, 15 fixed settings; 5..8 the Bluetooth filter
  capacitor codes, each written as code - 2 and code, **Guess** for
  the transmit and receive side), 0x68 (**Guess** the ADC/DAC block),
  0x6a bias. The values themselves are bias currents, gains and trims
  with no public documentation (**Guess** for every one).
- A4, block 0x66 (names **Known** from `soc/regi2c_bbpll.h`):
  register 10 [5:4] is `BBADC_DIV` (<- 1), register 11 bit 0
  `DIV_DAC` (<- 0), register 9 [1:0] and [3:2] `BBADC_DELAY5` and
  `BBADC_DELAY6` (<- 0 and 1), register 8 `BBADC_DELAY1..4` (<-
  1, 0, 2, 0). These are the clock dividers and sampling delays of
  the baseband ADC and DAC; the other bits of registers 9, 10, 11
  belong to the system PLL set-up and are preserved, which is why
  they are read first (**Likely**). For the 26 MHz crystal: register
  2 bit 7 `OC_LREF` <- 1, register 5 [2:0] `OC_DCUR` <- 0 and
  [7:6] `OC_BW` <- 1 (**Known** names; **Likely** loop settings
  for the lower reference frequency).
- A5: with the supplies back, every forced word is set to "off" and
  the DC words to neutral before the bus is handed to the gain memory,
  so the first use of forced mode starts from known words
  (**Likely**).
- A7 step 3: 0x60033d38 is a MAC register; [31:16] <- 0x0c80 = 3200.
  **Guess**: a time in microseconds or ticks that the MAC allows for a
  hardware-triggered channel switch.

## 7. Hardware channel sequencer programming (step A7)

Observed at 0x400da454..0x400da89b (builds the step table) and
0x400d9d04..0x400da273 (writes it to the registers). The driver of 6.8
calls them with `n` = 11 steps; no other caller and no other `n`
exists, so the procedure is given for the table below. The second
function is generic in `n` up to 20 and the rules in 7.2 are its
rules.

### 7.1 The step table

| Step `i` | Host | Block | Register | Source `S[i]` | Constant `C[i]` | Flag `F[i]` |
|---------:|-----:|-------|---------:|--------------:|----------------|----------:|
| 0 | 0 | 0x63 | 0 | 15 | 0x00 | 1 |
| 1 | 1 | 0x62 | 1 | 16 | 0 | 0 |
| 2 | 1 | 0x62 | 2 | 17 | 0 | 0 |
| 3 | 0 | 0x63 | 0 | 0 | 0x07 | 0 |
| 4 | 0 | 0x63 | 3 | 22 | 0 | 0 |
| 5 | 0 | 0x63 | 5 | 20 | 0 | 0 |
| 6 | 0 | 0x63 | 4 | 21 | 0 | 0 |
| 7 | 0 | 0x63 | 0 | 1 | 0x17 | 0 |
| 8 | 1 | 0x62 | 0 | 2 | `c8` (step 2 of 7.2) | 0 |
| 9 | 0 | 0x64 | 4 | 24 | 0 | 0 |
| 10 | 0 | 0x64 | 7 | 25 | 0 | 0 |

A source of 0..15 names one of sixteen constant bytes held by the
sequencer; `C[i]` is the value that constant is given. A source of
16..27 names byte `S[i] - 16` of the frequency memory record
(`spec/synthesiser.md` 1, 2); `C[i]` is then 0 and is not written
to a register.

### 7.2 Procedure

1. Entry 42 with (0x62, 1, 0, 7, 7, 1): bit 7 of 0x62/1/0 <- 1.
2. `v` <- 0x62/1/0 through entry 38. `c8` <-
   `(v AND 0x9f) OR 0x20`.
3. The channel data source map (0x3ffb02c0) <- `S[0..10]`.
4. `FSW[14:10]` <- 11 (`n`, 5 bits).
5. Write 0x3ff4e164 <- 0x00000001 (bit `i` set for every step with
   `F[i]` = 1; a store without a read).
6. Hosts. For `i` = 0..10: one read-modify-write of the 4-bit field
   at bit `4 x (i mod 8)` of 0x3ff4e100 (`i` < 8), 0x3ff4e104
   (8..15) or 0x3ff4e108 (16 and above) <- host.
7. Targets. For `i` = 0..10: one read-modify-write of the 16-bit
   field at bit `16 x (i mod 2)` of target register `i div 2` <-
   `(register << 8) OR block`. Target registers 0..9 are
   0x3ff4e0d8, 0x3ff4e0dc, 0x3ff4e0e0, 0x3ff4e0e4, 0x3ff4e0e8,
   0x3ff4e0ec, 0x3ff4e0f0, 0x3ff4e0f4, 0x3ff4e10c, 0x3ff4e110.
8. Sources. For `i` = 0..10, four read-modify-writes per step, in
   this order:
   1. 0x3ff4e128 bit `i` <- bit 4 of `S[i]`;
   2. 0x3ff4e12c bit `i` <- bit 4 of `S[i]`;
   3. the 4-bit field at bit `4 x (i mod 8)` of 0x3ff4e0d0 (`i` <
      8) or 0x3ff4e0d4 (8..15) <- `S[i] AND 0xf`;
   4. the same field of 0x3ff4e11c (`i` < 8) or 0x3ff4e120 (8..15)
      <- `S[i] AND 0xf`.

   (For steps 16 and above, which do not occur, the generic code uses
   0x3ff4e124 for both: the field at `4 x (i mod 8)` and then the
   field at `4 x (i mod 8) + 16`.)
9. Constants. For `i` = 0..10: if `S[i]` < 16, **two** identical
   read-modify-writes, one after the other, of the byte at bit
   `8 x (S[i] mod 4)` of constant register `S[i] div 4` <- `C[i]`.
   Constant registers 0..3 are 0x3ff4e0c8, 0x3ff4e0cc, 0x3ff4e114,
   0x3ff4e118. Steps with `S[i]` of 16 or more write nothing here.
   With the table of 7.1 that is, in order: 0x3ff4e118 [31:24] <- 0
   (twice), 0x3ff4e0c8 [7:0] <- 7 (twice), 0x3ff4e0c8 [15:8] <- 0x17
   (twice), 0x3ff4e0c8 [23:16] <- `c8` (twice).
10. The channel data image (0x3ffb02ac) bytes 0..10 <- `C[0..10]`.

Steps 4 to 9 are 151 accesses; the two I2C accesses before them 19
when nothing is busy.

The original keeps two source lists and two constant lists, one
written to 0x3ff4e128, 0x3ff4e0d0, 0x3ff4e0d4 and one to 0x3ff4e12c,
0x3ff4e11c, 0x3ff4e120, and fills both with the same values; that is
why step 8 writes each source twice and step 9 each constant twice.
The source map and the image of steps 3 and 10 are the second list.

### 7.3 Field values afterwards

For checking an implementation; fields not listed keep what they
held.

| Register | Field | Value |
|----------|-------|-------|
| `FSW` | [14:10] | 11 |
| 0x3ff4e164 | all | 0x00000001 |
| 0x3ff4e100 | [31:0] | 0x00000110 |
| 0x3ff4e104 | [11:0] | 0x001 |
| 0x3ff4e0d8 | [31:0] | 0x01620063 |
| 0x3ff4e0dc | [31:0] | 0x00630262 |
| 0x3ff4e0e0 | [31:0] | 0x05630363 |
| 0x3ff4e0e4 | [31:0] | 0x00630463 |
| 0x3ff4e0e8 | [31:0] | 0x04640062 |
| 0x3ff4e0ec | [15:0] | 0x0764 |
| 0x3ff4e128, 0x3ff4e12c | [10:0] | 0x676 |
| 0x3ff4e0d0, 0x3ff4e11c | [31:0] | 0x1546010f |
| 0x3ff4e0d4, 0x3ff4e120 | [11:0] | 0x982 |
| 0x3ff4e0c8 | [23:0] | `c8`, 0x17, 0x07 (high to low byte) |
| 0x3ff4e118 | [31:24] | 0x00 |

**Meaning (not normative).**

- The table is the list of eleven I2C writes that make up a channel
  switch, in the order the hardware performs them (**Likely**; the
  same table with meanings per step is in `spec/synthesiser.md` 2):
  open the divider (0x63 register 0 <- 0, then 7), VCO capacitor code
  and second VCO setting from the record, the three divider bytes,
  latch (0x17), restart the loop (0x62 register 0), the two receive
  capacitor codes.
- `c8`: 0x62 register 0 as it is after the defaults (0x30) with
  bit 7 set by step 1, then bit 6 cleared and bit 5 set: 0xb0 in the
  emulator. Bits 6 and 5 are the pair ROM-table entry 57 pulses to
  restart the VCO calibration and bit 7 enables the tracking
  comparator (`spec/glossary.md` 2, **Likely**), so step 8 of the
  switch is "restart with the comparator on".
- Sources 16..27 are bytes 0..11 of the three-word record: 16, 17 =
  word 0 bytes 0, 1; 20, 21, 22 = word 1 bytes 0, 1, 2; 24, 25 = word
  2 bytes 0, 1 (**Known** arithmetic, matches
  `spec/synthesiser.md` 1).
- The source index is 5 bits, split into a low nibble (0x3ff4e0d0,
  0x3ff4e0d4, 0x3ff4e11c, 0x3ff4e120) and a top bit (0x3ff4e128,
  0x3ff4e12c) (**Known** from the packing). The two identical sets
  are **Guess** one for transmit and one for receive frequencies
  (Bluetooth uses different settings for the two; `FSW` bit 0 would
  select). Which set is which is not known.
- 0x3ff4e164: one bit per step, set for step 0 only. **Guess**: marks
  the first step, or asks for a wait or read-back after it.
- 0x3ff4e100..: 4 bits of host per step; hosts 0 and 1 are the only
  ones the sequencer uses, which is why 2.1 and 2.2 pause it for those
  two (**Likely**).
- After the programming the driver loads the record of channel code
  12 (2412 MHz, channel 1) into the Wi-Fi channel data registers, so
  that the Wi-Fi mode of the sequencer has valid data before the
  first channel change (**Likely**).

## 8. Gain memory defaults (step B1, ROM-table entry 12)

`void (void)`, ROM name `rom_set_pbus_mem`, replaced. Observed at
0x400d0064..0x400d0306. Called through the table by the baseband half
(0x400d2b40) as its first action:

- if bit 16 of the calibration-done flags (saved block offset 0) is
  0: entry 12, then bit 16 <- 1. Otherwise nothing.

Bit 16 is cleared on every boot (`spec/init_overview.md` phase 6), so
this runs on every `register_chipv7_phy`; `phy_wakeup_init` does
not run it.

The procedure writes twelve lists of words, 38 words in all, to
consecutive addresses 0..37 of a memory reached through `MC` and
`MD`, and records where each list lies in one half of `PL0..PL5`.

`pos` <- 0. For each list `k` = 0..11 in the order of the table,
with `len` words `W[0..len-1]`:

1. `d` <- `((pos + len - 1) << 8) OR pos` (16 bits: last address in
   the high byte, first address in the low byte).
2. Read the list's register; write it with the list's half replaced
   by `d`: "low" is [15:0], "high" is [31:16].
3. For `j` = 0..len-1:
   1. write `MD <- W[j]` (no read);
   2. `MC`: read, write
      `(value AND 0xfffc00ff) OR ((0x200 + pos + j) << 8)` (so [17:8]
      <- 0x200 + address: bit 17 set, bit 16 clear);
   3. `MC`: read, write `value AND 0xfffcffff` (bits 17 and 16
      cleared).
4. `pos` <- `pos + len`.

`MC[7:0]` is never changed by this procedure.

| List | Register, half | First..last address | Descriptor `d` | Words |
|-----:|----------------|--------------------:|---------------:|-------|
| 0 | `PL0` 0x3ff46030, low | 0..3 | 0x0300 | 0x000709ff, 0x001713ff, 0x00f50000, 0x00f60000 |
| 1 | `PL0`, high | 4..6 | 0x0604 | 0x000401ff, 0x001401ff, 0x001801ff |
| 2 | `PL1` 0x3ff46034, low | 7..11 | 0x0b07 | 0x000403ff, 0x0014f9ff, 0x00f00000, 0x00f10000, 0x00f20000 |
| 3 | `PL1`, high | 12..14 | 0x0e0c | 0x000401ff, 0x001401ff, 0x001801ff |
| 4 | `PL2` 0x3ff46038, low | 15..16 | 0x100f | 0x0044ffff, 0x00f30000 |
| 5 | `PL2`, high | 17..18 | 0x1211 | 0x004401ff, 0x005401ff |
| 6 | `PL3` 0x3ff4603c, low | 19..22 | 0x1613 | 0x000709ff, 0x001717ff, 0x00f50000, 0x00f60000 |
| 7 | `PL3`, high | 23..25 | 0x1917 | 0x000401ff, 0x001401ff, 0x001801ff |
| 8 | `PL4` 0x3ff46040, low | 26..30 | 0x1e1a | 0x000403ff, 0x0014fdff, 0x00f00000, 0x00f10000, 0x00f20000 |
| 9 | `PL4`, high | 31..33 | 0x211f | 0x000401ff, 0x001401ff, 0x001801ff |
| 10 | `PL5` 0x3ff46044, low | 34..35 | 0x2322 | 0x0044ffff, 0x00f30000 |
| 11 | `PL5`, high | 36..37 | 0x2524 | 0x004401ff, 0x005401ff |

214 accesses: 12 x 2 for the descriptors and 38 x 5 for the words.
The word tables are read-only data observed at 0x3f400000..0x3f400063.

**Meaning (not normative).**

- The public ROM name says "parallel bus memory". **Likely** these
  are the lists of parallel bus words the hardware applies by itself
  on each change of radio state, and each half of `PL0..PL5` tells
  it which addresses to play for one kind of change. Twelve lists in
  two groups of six: lists 0..5 and 6..11 are the same except for one
  bit in two words (0x1713ff / 0x1717ff and 0x14f9ff / 0x14fdff), so
  **Guess** one group for Wi-Fi and one for Bluetooth, each with
  something like "receive on", "receive off", "transmit on",
  "transmit off" and two more.
- Word format (**Guess**): [23:16] selects what is written (a value
  like 0x04, 0x14, 0x18, 0x44, 0x54 looks like bus number in the high
  nibble and word or lane select in the low nibble; 0xf0..0xf6 with
  zero data look like markers that pull a value from elsewhere, for
  example the gain-dependent words from the gain memory), [15:0] is
  data or a mask (0x01ff is nine ones, the width of a bus word).
- `MC` [17:8]: `spec/glossary.md` reads [15:8] as an address, bit
  16 as a write strobe and bit 17 as unknown. This procedure treats
  [17:8] as one 10-bit field holding 0x200 + address. Two readings
  fit both uses (**Guess** for either): bits 16 and 17 are the write
  strobes of two memories (gain memory, parallel bus memory) sharing
  one address and data port; or the address is 10 bits wide, the gain
  memory sits at 0x100..0x1ff, this memory at 0x200.., and a write
  happens when the address leaves the idle range 0x000..0x0ff.
- No byte-lane field is set here (`MC[7:0]` keeps its value), so
  this memory **Likely** does not use the lanes: its words are 24
  bits and fit one `MD`.

## 9. Analogue gain words (step B13)

Observed at 0x400d29d4..0x400d2a92. Called by the baseband half after
the RX gain set-up (unit 11) and before the TX/RX force is released
(4.2 with 0). No arguments, no state.

All through the table; (bus, word, value) are entry 46 calls:

1. Entry 48 (forced mode).
2. (4, 1, 0).
3. (5, 1, 0).
4. (0, 1, 0x184).
5. (1, 1, 0x189); (1, 2, 0); entry 55 with 0x100, 0x100, 0x100,
   0x100.
6. (1, 1, 0x18b); (1, 2, 0); entry 55 with 0x100, 0x100, 0x100,
   0x100.
7. Entry 49 (memory-driven mode).

The four words of step 5 and 6 are read-only data observed at
0x3f4000a0. 85 accesses when the strobe is not busy and `BBCFG` bit
1 is 0.

**Meaning (not normative).** Steps 2 to 5 are what entry 52 does with
baseband gain 0: transmit words off, receive chain on. Step 6 repeats
the receive words with bit 1 of the second enable word set.
**Guess**: the two passes latch the neutral DC words for both states
of that bit (two receive paths or two mixer settings), so that the
forced-mode registers hold defined values before the first RX
calibration or the first hand-over to the gain memory.

## 10. State

Addresses in the reference ELF. All are global symbols in the
original.

| Address | Type | Meaning | Initial | Read / written here |
|---------|------|---------|---------|---------------------|
| 0x3ffb0058 + 0 | uint32_t | calibration-done flags (`spec/state.md`) | 0 | bit 4 read (6.8); bit 13 read and set (6.8); bit 16 read and set (8) |
| 0x3ffb0058 + 88 | uint8_t | Bluetooth filter code, first (`spec/init_overview.md` 8) | 0 | read (6.6) |
| 0x3ffb0058 + 89 | uint8_t | Bluetooth filter code, second | 0 | read (6.6) |
| 0x3ffb002f | uint8_t | bias register 0 value | 38 | read (6.1, 6.6); written 0x2a (6.5) |
| 0x3ffb0042 | uint8_t | re-entry (`spec/state.md`) | 0 | read (6 step 5) |
| 0x3ffb0044 | uint8_t | initialised (`spec/state.md`) | 0 | read (2.1, 2.2, 6 step 5) |
| 0x3ffb0043 | uint8_t | keep hardware switching off | 0 | read inside `phy_en_hw_set_freq` (2.1, 2.2) |
| 0x3ffb01a9 | uint8_t | crystal select, board parameter block offset 1 | 0 | read (6.6) |
| 0x3ffb02c0 | uint8_t[11] | channel data source map `S[0..10]` (`spec/state.md`) | 0 | written (7.2 step 3) |
| 0x3ffb02ac | uint8_t[20] | channel data image `D[0..19]` (`spec/state.md`) | 0 | bytes 0..10 written (7.2 step 10), then by `spec/synthesiser.md` 2 |
| 0x3ffb0034 | pointer | `g_phyFuns`, the ROM function table | set at phase 1 | read for every "entry n" call |

After init the source map is {15, 16, 17, 0, 22, 20, 21, 1, 2, 24,
25} and image bytes 0, 3, 7, 8 hold the constants 0x00, 0x07, 0x17
and `c8`; the other seven bytes hold record bytes of the channel
last loaded.

Read-only tables of the original used here (file-local data; an
implementation carries its own copies, the contents are in the
sections named): 0x3f400978 (2.2), 0x3f40090c (6.7, 3.9), 0x3f400914
(6.5), 0x3f400000..0x3f400063 (8), 0x3f4000a0 (9).

File-local function in the original: only 0x40083148 (the 26 MHz
trim of 6.6). It has a global wrapper next to it
(0x40083194..0x400831a4) that the procedures of this file do not
use. Every other procedure here is a global symbol.

## 11. How this was checked

The steps were written from the disassembly and then turned into an
executable model (a scratch script outside the repository) that was
replayed against traces of the original running in the project
emulator (`analysis/emu/machine.py`, model options
`forced,fold,i2c`, so entries 37 and 39 and the burst write act
on modelled master command words). For every call of a procedure the
model had to produce exactly the call's accesses: same order, same
addresses, same written values and delays, given the values the
original read.

Runs: `register_chipv7_phy` with a zeroed calibration structure
(full calibration) and again with the exported structure in mode
none, seeds 0 to 6; the same with never-written registers reading 0;
with crystal select 1 (26 MHz trim); with the synthesiser registers
preset so that the probe of 6.5 passes, and with one of the four
values off; with busy bits that stay set for two or three polls after
every command word and every force strobe; followed by
`phy_wakeup_init`, `phy_close_rf`, `phy_wakeup_init` and a second
`register_chipv7_phy`.

| Procedure | Calls matched (one mode-none run / one full run) | Also checked by direct calls |
|-----------|--------------------------------------------------|------------------------------|
| 2.1 entry 39, 2.3 entry 40 | 41 to 44 / 1117 to 1129 | initialised flag 0 with hosts 0, 1, 2, 4; keep-switching-off flag 0 and 1; arguments wider than 8 bits |
| 2.2 entry 37, 2.3 entry 38 | 15 to 165 / 1013 to 10211 | the same; blocks 0x61, 0x70 (no select bit), 0x6d |
| 2.3 entries 41, 42 | 1 to 148, 5 to 8 / 352 to 9538, 393 to 405 | data wider than the field (entry 42) |
| 2.4 burst write | 8 / 8 (inside 6.6) | |
| 2.5 master reset | 1 / 1, 4 in the wake sequence | busy masters with a counter advancing 9 us and 1 us per load (both branches of step 3, and step 4) |
| 3.1 entry 43, 3.2, 3.3 | 4, 2, 2 / 37, 19, 18 | `BBCFG` bit 1 set (steps 4 to 8) |
| 3.4 entry 46 | 27 / 1479 | arguments outside their fields |
| 3.5 entries 44, 45, 47 | 0 / 131 (entry 47) | entries 44 and 45 for every (bus, word) of the table |
| 3.6 to 3.9 entries 50..55 | 51, 53: 1 / 1; 50: 36; 52: 20; 54: 15; 55 inside 6.7, 9, 3.9 | 54 with and without PA code bit 8 |
| 4.1 entries 15, 16 | 0 / 33, 8 | |
| 4.2, 5 | 2, 1 / 2, 1 | 4.2 with 1, 0 and 0x100 |
| 6 (whole RF half, with 6.1 to 6.8 and 7 in place; the accesses of unit 3 and of `spec/synthesiser.md` 2 left out) | 1 / 1 in every run, including flags, bias value and source map afterwards | |
| 6.2 with `wake` = 1, 6.6 on wake | 3 in the wake sequence | |
| 8 entry 12 | 1 / 1 | |
| 9 | 1 / 1 | |

Not exercised by any run, specified from the code only: the
diagnostic print of 3.2; step 8's rule for steps 16 and above in 7.2;
`n` other than 11 in section 7.

Note for the comparison harness: without the model option `i2c` the
emulator answers entries 38, 40, 41, 42 itself, and its stand-in for
entry 42 masks `data` to the field width, which the ROM function
does not (2.3). No caller in the library passes data wider than the
field, so traces do not differ.

## 12. Open points

- 6.5: which bias value real hardware ends up with (38 or 42), i.e.
  whether registers 0..3 of block 0x62 read 0x30, 0x80, 0x08, 0x71 at
  that point of a cold boot, a warm reset and a boot after deep
  sleep. Needs a read-out on a board. The implementation follows the
  steps either way.
- The time-outs: every wait in 2.1, 2.2, 2.4 and 3.4 is unbounded in
  the original, and 2.5 gives up after 3 us and then waits without
  limit. Reproduced as observed; whether a replacement should bound
  them is a design decision outside this file.
- Meaning of the list words of section 8, of the flag register
  0x3ff4e164 and of the two source sets of section 7, and of every
  bit in 6.3: guesses only. None of it is needed for trace-identical
  behaviour.
- `spec/glossary.md` 1.3 describes `MC` bit 17 as "only ever
  cleared"; section 8 sets it (as part of the 10-bit field). To be
  aligned there.
- Whether the parallel bus memory of section 8 and the sequencer
  configuration of section 7 survive `phy_close_rf` (wake does not
  rewrite them) can only be confirmed on a board; same question as in
  `spec/init_overview.md` 9.
