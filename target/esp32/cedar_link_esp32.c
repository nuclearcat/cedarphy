/*
 * The PHY library's link names, for a firmware without the reference
 * library.
 *
 * ESP-IDF's PHY support code, the Wi-Fi library (the stock one or
 * CedarMAC) and the RTC support library call the PHY by 36 function
 * names and read one variable.  This file defines them all, each as a
 * call of the portable function that does the work.  Nothing else of
 * the reference library's interface is defined: a firmware that links
 * the RF test libraries or the Bluetooth controller asks for more
 * names and fails to link, which is intended.
 *
 * State.  There is one state structure, here, for the life of the
 * firmware.  It is brought to its reset values once, by whichever
 * call needs it first, and never again: the firmware sets options
 * before it initialises the radio (phy_init_param_set,
 * phy_wifi_enable_set, with CedarMAC also the power ceiling), and
 * register_chipv7_phy must find them.  No locking is added; the
 * portable functions take the PHY's interrupt lock where it is
 * needed, and the firmware does not enter the PHY from two tasks at
 * once.
 *
 * Placement.  A link name is in the same class as the function it
 * calls (cedar_place.h).  The watchdog status and acknowledge are
 * called from the Wi-Fi interrupt handler, possibly while the flash
 * cache is off; they and the few others whose work needs no state do
 * not look at the "reset done" flag, so that nothing on their path
 * can leave RAM.
 *
 * The ROM function table is installed from here: at every
 * register_chipv7_phy, which the firmware runs after each boot before
 * any other use of the radio.  The table is the ROM's again after a
 * reset; light and modem sleep keep it.  Until the first install
 * g_phyFuns is null and no ROM PHY routine may be used; the names the
 * firmware calls that early do not use any.
 *
 * No ESP-IDF header is included.  The prototypes are those of the
 * ESP-IDF headers and of the importing code, with the opaque init and
 * calibration data taken as bytes.
 *
 * spec/standalone.md sections 1 and 2.5.
 * Written from the specifications in spec/.
 */
#include <stdbool.h>
#include <stdint.h>
#include "cedar_phy.h"
#include "cedar_hal.h"

/* ------------------------------------------------------------------ */
/* The table pointer and the state                                     */
/* ------------------------------------------------------------------ */

typedef void (*cedar_rom_entry)(void);

/* Where the ROM table is, for our hardware layer and for the RTC
 * support library, which reaches the internal I2C accessors through
 * it on its Bluetooth paths.  Null until the first install. */
cedar_rom_entry *g_phyFuns;

/* The ROM's accessor for the table's address.  The ROM's linker
 * script has the symbol; no ESP-IDF header declares it. */
cedar_rom_entry *phy_get_romfuncs(void);

static struct cedar_phy state;
static uint8_t state_ready;

/* A symbol a build can ask the linker for by name, to have this
 * object taken from its archive whatever the order of the link
 * line. */
const uint8_t cedarphy_link_anchor = 1;

/* The state, reset before its first use. */
CEDAR_RAM_ALWAYS
static struct cedar_phy *phy_state(void)
{
    if (!state_ready) {
        cedar_phy_reset(&state);
        state_ready = 1;
    }
    return &state;
}

/* The hardware layer's part of the init sequence: fetch the table,
 * publish it, put our entries in. */
void cedar_hal_rom_table_install(void)
{
    g_phyFuns = phy_get_romfuncs();
    cedar_rom_table_install(phy_state(), g_phyFuns);
}

/* ------------------------------------------------------------------ */
/* Prototypes of the link names                                        */
/* ------------------------------------------------------------------ */

int register_chipv7_phy(const uint8_t *init_data, uint8_t *cal_data,
                        int cal_mode);
void phy_wakeup_init(void);
void phy_close_rf(void);
void phy_init_param_set(uint8_t param);
uint32_t phy_get_rf_cal_version(void);
char *get_phy_version_str(void);
void ant_dft_cfg(bool default_ant);
void ant_tx_cfg(uint8_t ant0);
void ant_rx_cfg(bool auto_en, uint8_t ant0, uint8_t ant1);
void phy_wifi_enable_set(uint8_t enable);
void disable_wifi_agc(void);
void enable_wifi_agc(void);
void noise_check_loop(int unused, int update);
int read_hw_noisefloor(void);
void tx_pwctrl_background(int apply, int print);
void bb_wdt_int_enable(uint8_t enable);
void bb_wdt_timeout_clear(void);
void phy_disable_low_rate(void);
void set_rx_sense(int dbm);
uint32_t bb_wdt_get_status(void);
int phy_change_channel_nomac(uint16_t freq_mhz, bool home, bool reset,
                             int8_t bw_cfg);
void phy_enable_low_rate(void);
int register_chipv7_phy_init_param(const int8_t *init_data);
void chip_v7_set_chan_misc(int8_t channel);
void chip_v7_set_chan_nomac(uint8_t center, uint8_t side);
void phy_set_most_tpw(int8_t power);
int8_t phy_get_most_tpw(void);
void phy_chan_dump_cfg(int manual, int shift, int legacy, int ht, int stbc);
void phy_chan_filt_set(int filter, int merge);
void ant_wifitx_cfg(uint8_t ant0, uint8_t ant1);
void ant_wifirx_cfg(bool auto_en, uint8_t ant0, uint8_t ant1);
void phy_dis_hw_set_freq(void);
void phy_en_hw_set_freq(void);
void phy_force_wifi_chan(void);
void phy_unforce_wifi_chan(void);
uint16_t phy_get_fetx_delay(void);

/* ------------------------------------------------------------------ */
/* Bring-up (ESP-IDF's phy_init.c)                                     */
/* ------------------------------------------------------------------ */

/* init_data: the 128 bytes of board data; cal_data: the 1904-byte
 * calibration data block, which the PHY keeps using after the call;
 * cal_mode: 0 partial, 1 none, 2 full.  Returns non-zero when the
 * block was filled anew and should be stored. */
int register_chipv7_phy(const uint8_t *init_data, uint8_t *cal_data,
                        int cal_mode)
{
    return cedar_register_chipv7_phy(phy_state(), init_data, cal_data,
                                     cal_mode);
}

CEDAR_RAM_WAKE
void phy_wakeup_init(void)
{
    cedar_phy_wakeup_init(phy_state());
}

CEDAR_RAM_ALWAYS
void phy_close_rf(void)
{
    cedar_phy_close_rf(phy_state());
}

void phy_init_param_set(uint8_t param)
{
    cedar_phy_init_param_set(phy_state(), param);
}

/* The number the firmware compares with the one in stored calibration
 * data: the format of that data, which is the reference's. */
uint32_t phy_get_rf_cal_version(void)
{
    return cedar_phy_get_rf_cal_version(phy_state());
}

/* The firmware only logs the string ("phy_version ..." at boot).  By
 * default it says whose PHY this is.  CEDAR_PHY_VERSION_STRING, or
 * the component's option CONFIG_CEDARPHY_VERSION_STRING, replaces it,
 * for tools that parse the reference's form of the line:
 * "<number>,<7 hex digits>,<Mmm dd yyyy>,<hh:mm:ss>". */
#if !defined(CEDAR_PHY_VERSION_STRING) && defined(__has_include)
#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#ifdef CONFIG_CEDARPHY_VERSION_STRING
#define CEDAR_PHY_VERSION_STRING CONFIG_CEDARPHY_VERSION_STRING
#endif
#endif
#endif
#ifndef CEDAR_PHY_VERSION_STRING
#define CEDAR_PHY_VERSION_STRING "cedarphy (no vendor PHY library)"
#endif

char *get_phy_version_str(void)
{
    static char version[] = CEDAR_PHY_VERSION_STRING;

    return version;
}

/* The board data alone, for a firmware that switches between several
 * sets.  The reference's result is a leftover that its one caller
 * ignores; 0 here. */
int register_chipv7_phy_init_param(const int8_t *init_data)
{
    cedar_parse_init_data(phy_state(), (const uint8_t *)init_data);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Channel                                                             */
/* ------------------------------------------------------------------ */

void chip_v7_set_chan_nomac(uint8_t center, uint8_t side)
{
    cedar_set_channel(phy_state(), center, side);
}

int phy_change_channel_nomac(uint16_t freq_mhz, bool home, bool reset,
                             int8_t bw_cfg)
{
    return cedar_phy_change_channel_nomac(phy_state(), freq_mhz, home, reset,
                                          bw_cfg);
}

void chip_v7_set_chan_misc(int8_t channel)
{
    cedar_channel_settings(phy_state(), channel);
}

CEDAR_RAM_ALWAYS
void disable_wifi_agc(void)
{
    cedar_agc_disable();
}

CEDAR_RAM_ALWAYS
void enable_wifi_agc(void)
{
    cedar_agc_enable();
}

CEDAR_RAM_ALWAYS
void phy_dis_hw_set_freq(void)
{
    cedar_hw_freq_switch_off();
}

CEDAR_RAM_ALWAYS
void phy_en_hw_set_freq(void)
{
    cedar_hw_freq_switch_on(phy_state());
}

CEDAR_RAM_ALWAYS
void phy_force_wifi_chan(void)
{
    cedar_phy_force_wifi_chan(phy_state());
}

CEDAR_RAM_ALWAYS
void phy_unforce_wifi_chan(void)
{
    cedar_phy_unforce_wifi_chan(phy_state());
}

CEDAR_RAM_ALWAYS
uint16_t phy_get_fetx_delay(void)
{
    return cedar_phy_get_fetx_delay(&state);
}

/* ------------------------------------------------------------------ */
/* Receiver                                                            */
/* ------------------------------------------------------------------ */

CEDAR_RAM_ALWAYS
void phy_wifi_enable_set(uint8_t enable)
{
    cedar_phy_wifi_enable_set(&state, enable);
}

void noise_check_loop(int unused, int update)
{
    cedar_noise_check_loop(phy_state(), unused, update);
}

int read_hw_noisefloor(void)
{
    return cedar_read_hw_noisefloor(phy_state());
}

void set_rx_sense(int dbm)
{
    cedar_set_rx_sense(phy_state(), dbm);
}

void phy_enable_low_rate(void)
{
    cedar_phy_enable_low_rate(phy_state());
}

void phy_disable_low_rate(void)
{
    cedar_phy_disable_low_rate(phy_state());
}

/* The three watchdog functions do their work on registers alone. */
CEDAR_RAM_ALWAYS
void bb_wdt_int_enable(uint8_t enable)
{
    cedar_bb_wdt_int_enable(&state, enable);
}

CEDAR_RAM_ALWAYS
void bb_wdt_timeout_clear(void)
{
    cedar_bb_wdt_timeout_clear(&state);
}

CEDAR_RAM_ALWAYS
uint32_t bb_wdt_get_status(void)
{
    return cedar_bb_wdt_get_status(&state);
}

/* The two importers declare these with different parameter types, the
 * stock library with flags and a byte, CedarMAC with ints.  Taking
 * ints and using the bits the reference uses serves both. */
void phy_chan_dump_cfg(int manual, int shift, int legacy, int ht, int stbc)
{
    cedar_phy_chan_dump_cfg(phy_state(), (manual & 1) != 0, (uint8_t)shift,
                            (legacy & 1) != 0, (ht & 1) != 0,
                            (stbc & 1) != 0);
}

void phy_chan_filt_set(int filter, int merge)
{
    cedar_phy_chan_filt_set(phy_state(), (filter & 0xff) != 0,
                            (merge & 0xff) != 0);
}

/* ------------------------------------------------------------------ */
/* Transmitter                                                         */
/* ------------------------------------------------------------------ */

CEDAR_RAM_ALWAYS
void tx_pwctrl_background(int apply, int print)
{
    cedar_tx_pwctrl_background(phy_state(), apply, print);
}

void phy_set_most_tpw(int8_t power)
{
    cedar_phy_set_most_tpw(phy_state(), power);
}

int8_t phy_get_most_tpw(void)
{
    return cedar_phy_get_most_tpw(phy_state());
}

/* ------------------------------------------------------------------ */
/* Antennas                                                            */
/* ------------------------------------------------------------------ */

void ant_dft_cfg(bool default_ant)
{
    cedar_ant_dft_cfg(phy_state(), default_ant);
}

void ant_tx_cfg(uint8_t ant0)
{
    cedar_ant_tx_cfg(phy_state(), ant0);
}

void ant_rx_cfg(bool auto_en, uint8_t ant0, uint8_t ant1)
{
    cedar_ant_rx_cfg(phy_state(), auto_en, ant0, ant1);
}

void ant_wifitx_cfg(uint8_t ant0, uint8_t ant1)
{
    cedar_ant_wifitx_cfg(phy_state(), ant0, ant1);
}

void ant_wifirx_cfg(bool auto_en, uint8_t ant0, uint8_t ant1)
{
    cedar_ant_wifirx_cfg(phy_state(), auto_en, ant0, ant1);
}
