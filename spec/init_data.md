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
| 0 | uint8_t | parameter version | 3 | |
| 1 | uint8_t | crystal select, see below | 3 | synthesiser, spur |
| 32..34 | int8_t[3] | RX gain compensation `C[g]` for channels 1..3, 4..8, 9..14 | -4, -4, -2 | channel change 7.2 |
| 35..37 | int8_t[3] | second RX compensation, stored as `P[32+g] + P[35+g]` | -16 each | |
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
set to -30 for all three groups.

## Crystal select

`P[1]`: 0, 1, 2 are used as given. 3 means "detect": the library calls
`rtc_get_xtal()` and maps a result of 24 to 2, 26 to 1, anything else
to 0. The stored value is therefore 0 (40 MHz), 1 (26 MHz) or 2 (24 MHz).

## Spur source fields

For source k the 16-bit values are assembled high byte first. The
enable mask has its top bit cleared, so bits 0..13 are the per-channel
bits for channels 1..14 and bit 14 is the overall enable
(`spec/spur.md`).

## Open points

- Purpose of the second and third RX compensation triples.
- Exact effect of the regulatory limit mode and tables (TX power spec).
- Whether other procedures read `P` directly. This one is the only
  reader found so far.
