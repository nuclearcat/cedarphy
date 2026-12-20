/*
 * Work that is not specified yet.
 *
 * Initialisation from stored calibration data is implemented; the
 * calibrations themselves, and the comparison and export of their
 * results, are not.  Where the init sequence would run one of them it
 * calls a hook from this file instead.  A build that keeps the
 * original library beside this code routes each hook to the original's
 * routine; a host test supplies stubs.  The portable code attaches no
 * behaviour to a hook beyond what its comment states.
 *
 * Each hook's comment names the step of spec/init_overview.md section
 * 3 it stands for and the calibration-done flag that guards it.
 *
 * Written from the specifications in spec/.
 */
#ifndef CEDAR_HOOKS_H
#define CEDAR_HOOKS_H

#include "cedar_phy.h"

/* Step A6, flag bit 4: calibrate the synthesiser at every frequency
 * and fill the frequency memory.  Sets the flag itself. */
void cedar_hook_synth_calibrate_all(struct cedar_phy *phy);

#endif /* CEDAR_HOOKS_H */
