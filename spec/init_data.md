# Init data: board parameters

Target: classic ESP32, library pinned in `ref/esp32/libphy.a.sha256`.

`esp_phy_init_data_t` is 128 bytes, `P[0..127]`, supplied by the
firmware (ESP-IDF's default is in
`components/esp_phy/esp32/phy_init_data.c`). The library copies the
bytes it uses into its own parameter block once, at init. This file
lists which bytes are used and what for.

Observed at 0x400d2d8c..0x400d2f9f. Bytes not listed are not read by
this procedure.

Power values are in units of 0.25 dBm.

| Bytes | Type | Parameter | Default | Used by |
|-------|------|-----------|---------|---------|
| 0 | uint8_t | parameter version; copied to board block offset 0 | 3 | |
| 1 | uint8_t | crystal select, see below | 3 | synthesiser, spur |
| 32..34 | int8_t[3] | RX gain compensation `C[g]` for channels 1..3, 4..8, 9..14 | -4, -4, -2 | channel change 7.2 |
| 35..37 | int8_t[3] | second RX compensation, stored as `P[32+g] + P[35+g]` (low 8 bits) at board block offsets 5..7 | -16 each | |
| 41..43 | int8_t[3] | Bluetooth RX offset `B[g]` | 24 each | channel change 7.2 |
| 44..49 | uint8_t[6] | target TX power table, highest first | 78, 72, 66, 60, 56, 52 | TX power |
| 50..57 | uint8_t[8] | per-rate index into the target power table | 0, 1, 1, 2, 2, 3, 4, 5 | TX power |
| 58 | uint8_t | 802.11b power index override enable | 0 | TX power |
| 59..60 | uint8_t[2] | 802.11b power indexes | 0, 0 | TX power |
| 61 | uint8_t | regulatory limit mode (0 off; 2 and 3 select limit tables) | 0 | TX power |
| 62..75 | uint8_t[14] | per-channel limit, 20 MHz, channels 1..14 | 0 | TX power |
| 76..80 | uint8_t[5] | per-channel limit, 40 MHz, first table | 0 | TX power |
| 81 | uint8_t | power-detector option | 0 | TX power tracking |
| 82..85 | uint8_t[4] | per-channel limit, 40 MHz, second table | 0 | TX power |
| 90..91 | uint16_t, big-endian | spur source 1 numerator | 0 | spur |
| 92 | uint8_t | spur source 1 denominator | 0 | spur |
| 93..94 | uint16_t, big-endian, top bit dropped | spur source 1 enable mask | 0 | spur |
| 95..99 | as 90..94 | spur source 2 | 0 | spur |
| 100..104 | as 90..94 | spur source 3 | 0 | spur |
| 105 | uint8_t | forced frequency offset enable | 0 | init |
| 106 | int8_t | forced frequency offset | 0 | init |
| 107..120 | uint8_t[14] | per-channel limit, second 20 MHz table, channels 1..14 | 0 | TX power |

A third RX compensation triple is not taken from the init data; it is
set to -30 for all three groups (board block offsets 8..10). Where
every parsed value is kept is in `spec/state.md`, "Board parameter
block".


### Meaning of the fields (not normative)

Public facts used here: ESP-IDF's default table
(`components/esp_phy/esp32/phy_init_data.c`), the macros in
`phy_init_data.h`, and the per-country tables shipped as
`components/esp_phy/esp32/phy_multiple_init_data.bin` (one 128-byte
record per regulatory type). Record contents quoted below were read
from that public file.

| Bytes | Meaning | Confidence |
|-------|---------|------------|
| 0 | Layout version of the parameter block. 3 in the compiled-in default, 6 in the per-country records. The procedure only copies it. | **Known** (values), **Likely** (role) |
| 1 | Crystal frequency selector, see "Crystal select" | **Known** |
| 2..31 | Not read by the library version analysed here. **Guess**: analogue trim values inherited from an older layout and no longer used. | **Guess** |
| 32..34 | Receive gain correction per third of the band (channels 1..3, 4..8, 9..14), added to the baseband's gain/RSSI offset. Defaults 0xfc, 0xfc, 0xfe = -4, -4, -2. Units **Guess** 0.25 dB. | **Likely** |
| 35..37 | A second correction, relative to the first (default 0xf0 = -16, stored as the sum, -20, -20, -18). **Guess**: the gain lost in an alternative receive mode with reduced front-end gain, so RSSI stays right when that mode is selected. | **Guess** |
| (fixed -30) | The third triple. **Guess**: the same for a further mode; the library has a mode that detunes the receive front end and then applies an offset of -28. | **Guess** |
| 38..40 | Not read (default 0xe0 = -32). **Guess**: where the third triple used to come from. | **Guess** |
| 41..43 | Extra offset for Bluetooth reception per third of the band; default 24. | **Likely** |
| 44..49 | Target output power of the six power levels in 0.25 dBm: 78, 72, 66, 60, 56, 52 = 19.5, 18, 16.5, 15, 14, 13 dBm. ESP-IDF builds each as `CONFIG_ESP_PHY_MAX_TX_POWER * 4` limited to these ceilings and to a floor of 40 (10 dBm), and names offset 44 `PHY_TX_POWER_OFFSET`. | **Known** |
| 50..57 | Power level used by each OFDM modulation, in the order MCS0..MCS7 (802.11g rates share the entry of the MCS with the same modulation; see `spec/glossary.md` 3.4). Default 0, 1, 1, 2, 2, 3, 4, 5: the faster the rate, the lower the power, because higher-order modulation needs a more linear PA. The per-country records use 1, 1, 1, 2, 2, 3, 4, 5. | **Likely** |
| 58 | Enables a separate power level for 802.11b. 0 in the default (802.11b then uses level 0), 1 in the per-country records. | **Likely** |
| 59..60 | The 802.11b power level(s). Only byte 59 is used on the channel path. **Guess**: byte 60 was for a second group of 802.11b rates. | **Likely** / **Guess** |
| 61 | Format of the regulatory limit tables: 0 none, 2 nibbles, 3 whole bytes. The per-country records all use 0 or 2. Any other value behaves as 0. | **Known** (values in public records), **Likely** (role) |
| 62..75 | One byte per channel 1..14. In format 2: low nibble = highest power level allowed for OFDM in 20 MHz, high nibble = the same for 802.11b. Example, the CE record: 0x42 on every channel, so OFDM at most level 2 (16.5 dBm) and 802.11b at most level 4 (14 dBm). Example, the FCC record: 2 on channels 1 and 11..14, 1 elsewhere, i.e. lower power next to the band edges. | **Known** (data), **Likely** (reading) |
| 76..80 | Format 2: nine nibbles, the 40 MHz limit for centre channels 3..11. FCC record: 3, 1, 1, 1, 1, 1, 3, 3, 3. In format 3: five bytes for centre channels 3..7. | **Likely** |
| 81 | An option for the TX power detector, used by tracking (M2). | **Guess** |
| 82..85 | Format 3 only: 40 MHz limits for centre channels 8..11. | **Likely** |
| 86..89 | Not read. | |
| 90..104 | Three interference source descriptors, five bytes each; `spec/spur.md`. | **Likely** |
| 105 | Enables the forced frequency offset. | **Likely** |
| 106 | Forced crystal correction, signed. The library multiplies it by 8 and adds it to the frequency offset, whose unit is 1/1024 MHz, so one step is about 7.8 kHz at the carrier. (Espressif's published description of the equivalent ESP8266 field gives its unit as 8 kHz.) | **Likely** |
| 107..120 | Format 3 only: per-channel OFDM limit, 20 MHz. In format 3 bytes 62..75 are the 802.11b limits instead. | **Likely** |
| 125, 126 | Not read by the library. `phy_init_data.h` names them `PHY_SUPPORT_MULTIPLE_BIN_OFFSET` and `PHY_INIT_DATA_TYPE_OFFSET`; the `esp_phy` component uses them to pick a per-country record. | **Known** |

A limit value is a power level number (0 = highest power), or, from 6
upward, "level 5 minus (n - 5) dB" (`spec/tx_power.md` section 4). The
cap of 25 in format 3 therefore means at most 20 dB below level 5
(**Known** arithmetic).

## Crystal select

`P[1]`: 0, 1, 2 are used as given. 3 means "detect": the library calls
`rtc_get_xtal()` and maps a result of 24 to 2, 26 to 1, anything else
to 0. The stored value is therefore 0 (40 MHz), 1 (26 MHz) or 2 (24 MHz).


**Meaning (not normative).** 40, 26 and 24 MHz are the crystal
frequencies the ESP32 supports (**Known**: `rtc_get_xtal` returns the
frequency in MHz and ESP-IDF offers 26 and 40 MHz in its
configuration; 24 MHz exists in the RTC clock code). 3 = "detect" is
the default so one firmware image suits boards with either crystal
(**Likely**). The crystal frequency matters to the PHY in two places:
the synthesiser divider is `VCO / crystal`, and the frequency-offset
scaling depends on it (`spec/synthesiser.md`). The order 0 = 40,
1 = 26, 2 = 24 is the library's own encoding.

## Spur source fields

For source k the 16-bit values are assembled high byte first. The
enable mask has its top bit cleared, so bits 0..13 are the per-channel
bits for channels 1..14 and bit 14 is the overall enable
(`spec/spur.md`).


**Meaning (not normative).** Big-endian 16-bit values are unusual in
this otherwise byte-oriented block; **Guess** the fields were defined
as "high byte, low byte" pairs by hand. Dropping the top bit of the
mask leaves 15 usable bits: 14 channels and the master enable
(**Known** arithmetic).

## Open points

- Purpose of the second and third RX compensation triples.
- Exact effect of the regulatory limit mode and tables (TX power spec).
- Whether other procedures read `P` directly. This one is the only
  reader found so far.
