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

## 2. Digital width (ROM-table entry 28, replaced)

Observed at 0x400809d4..0x400809f6. Input: one flag.

`BBCFG[3:2] <- 1` if the flag is set, else 0.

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

## 5. 20-in-40 select (ROM-table entry 29, replaced)

Observed at 0x40080a18..0x40080a80. Input: one flag.

1. `BW_C` bit 27 <- flag
2. `BB0` bit 6 <- flag
