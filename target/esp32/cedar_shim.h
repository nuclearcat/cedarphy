/*
 * Hybrid link on the ESP32 target: the one function the target layer
 * needs from the shim.
 *
 * The wrapped entry points exchange state with the original PHY
 * library through a map of pointers to its blocks and variables.  The
 * shim that builds that map is the only place that knows the original
 * library's variable names; it is not part of this directory's
 * sources.
 *
 * spec/hybrid_link.md "Entry points taken over in M1".
 * Written from the specifications in spec/.
 */
#ifndef CEDAR_SHIM_H
#define CEDAR_SHIM_H

#include "cedar_hybrid.h"

/* Where the original keeps its state.  The map returned is valid for
 * the life of the program. */
const struct cedar_orig_map *cedar_shim_orig_map(void);

#endif /* CEDAR_SHIM_H */
