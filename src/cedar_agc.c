/*
 * Receiver gating around a retune.
 *
 * While the synthesiser is moving, the receiver sees garbage.  Left
 * alone, the automatic gain control would chase it and the packet
 * detector could fire on it.  So every channel change is bracketed by
 * "disable AGC" at the start and "enable AGC" at the end, and a MAC
 * does the same around anything else that disturbs the radio
 * (disable_wifi_agc / enable_wifi_agc are exported for that).
 *
 * Four register fields in the receiver front end are involved.  Their
 * exact roles are inferred from how they are used here, not documented:
 * a detection threshold, the AGC run mode, a hold bit, and a bit that
 * is set on both paths and looks like a restart request.
 *
 * Neither procedure is in the ROM function table.  The table's four
 * "AGC" entries hold two much smaller routines, at the end of this
 * file.
 *
 * spec/channel_change.md section 2.
 * Written from the specifications in spec/.
 */
#include "cedar_phy.h"
#include "cedar_reg.h"

/* Detection threshold while the AGC is disabled: the largest positive
 * signed byte, which nothing reaches, so nothing is detected. */
#define DETECT_THRESHOLD_NEVER   0x7fu
/* The working threshold.  Our best guess is 12 dB above the noise
 * floor; the unit is unverified. */
#define DETECT_THRESHOLD_NORMAL  0x0cu

#define AGC_STOPPED  0u
#define AGC_RUNNING  1u

/*
 * Stop the receiver reacting to its input.
 *
 * The order appears deliberate: the threshold goes up first, so nothing
 * new is detected while the loop is being stopped, and the hold comes
 * last.
 *
 * spec/channel_change.md section 2, disable_wifi_agc.
 */
CEDAR_RAM_ALWAYS
void cedar_agc_disable(void)
{
    cedar_reg_set_field(CEDAR_REG_AGC_DETECT, CEDAR_AGC_DETECT_THRESHOLD,
                        DETECT_THRESHOLD_NEVER);
    cedar_reg_set_field(CEDAR_REG_AGC_RESTART, CEDAR_AGC_RESTART_REQ, 1);
    cedar_reg_set_field(CEDAR_REG_AGC_MODE, CEDAR_AGC_MODE_RUN, AGC_STOPPED);
    cedar_reg_set_field(CEDAR_REG_AGC_HOLD, CEDAR_AGC_HOLD_BIT, 1);
}

/*
 * Let the receiver run again: the mirror image.  The hold is released
 * first and the normal threshold is restored only once the loop is
 * running.  The restart bit is set again; software never clears it.
 *
 * spec/channel_change.md section 2, enable_wifi_agc.
 */
CEDAR_RAM_ALWAYS
void cedar_agc_enable(void)
{
    cedar_reg_set_field(CEDAR_REG_AGC_HOLD, CEDAR_AGC_HOLD_BIT, 0);
    cedar_reg_set_field(CEDAR_REG_AGC_MODE, CEDAR_AGC_MODE_RUN, AGC_RUNNING);
    cedar_reg_set_field(CEDAR_REG_AGC_DETECT, CEDAR_AGC_DETECT_THRESHOLD,
                        DETECT_THRESHOLD_NORMAL);
    cedar_reg_set_field(CEDAR_REG_AGC_RESTART, CEDAR_AGC_RESTART_REQ, 1);
}

/*
 * ROM-table entries 0 to 3.
 *
 * The ROM table has two "disable AGC" and two "enable AGC" entries.
 * What the firmware installs there is not the pair of procedures
 * above but two one-bit routines: a lighter hold of the receiver,
 * used only while the MAC is kept from transmitting around a channel
 * change (cedar_mac_protect_on / _off).  What the bit does exactly is
 * not established; "freeze the gain control" is our best guess.
 *
 * spec/init_entry.md section 3.1.
 */

/* ROM-table entries 0 and 2 (rom_phy_disable_agc, rom_disable_agc),
 * void (void). */
CEDAR_RAM_ALWAYS
void cedar_rom0_phy_disable_agc(void)
{
    cedar_reg_set_field(CEDAR_REG_AGC_MODE, CEDAR_AGC_MODE_RX_HOLD, 1);
}

CEDAR_RAM_ALWAYS
void cedar_rom2_disable_agc(void)
{
    cedar_rom0_phy_disable_agc();
}

/* ROM-table entries 1 and 3 (rom_phy_enable_agc, rom_enable_agc),
 * void (void). */
CEDAR_RAM_ALWAYS
void cedar_rom1_phy_enable_agc(void)
{
    cedar_reg_set_field(CEDAR_REG_AGC_MODE, CEDAR_AGC_MODE_RX_HOLD, 0);
}

CEDAR_RAM_ALWAYS
void cedar_rom3_enable_agc(void)
{
    cedar_rom1_phy_enable_agc();
}
