/*
 * Hybrid link on the ESP32 target: the one function the target layer
 * needs from the shim.  spec/hybrid_link.md "Entry points taken over
 * in M1".
 *
 * The shim file is the only place that knows the original library's
 * variable names; it is not part of this directory's sources.
 */
#ifndef CEDAR_SHIM_H
#define CEDAR_SHIM_H

#include "cedar_hybrid.h"

/* Where the original keeps its state.  The map returned is valid for
 * the life of the program. */
const struct cedar_orig_map *cedar_shim_orig_map(void);

#endif /* CEDAR_SHIM_H */
