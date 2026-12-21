/*
 * Where code goes in a firmware image.
 *
 * Most of a firmware runs from flash through a cache, and the cache
 * is switched off while the flash chip itself is written.  Code that
 * may run then, or that should not pay for the cache, has to be in
 * RAM.  The reference library has two such classes, and this code
 * mirrors them:
 *
 *   CEDAR_RAM_ALWAYS  always in RAM: what runs often or from the MAC's
 *                     interrupt and transmit paths (receiver gating,
 *                     the watchdog acknowledge, power tracking, the
 *                     bus accessors, the gain tables);
 *   CEDAR_RAM_WAKE    what a wake from modem sleep executes; in RAM
 *                     only when the firmware is configured to spend
 *                     RAM on a shorter wake, in flash otherwise.
 *
 * A function is put in a class by one of these words in front of its
 * definition.  The mechanism is the firmware's: the name of the
 * section a function is emitted into decides where the linker puts it
 * (".iram1." sections always go to RAM; ".phyiram." sections follow
 * the firmware's option through a linker fragment).  A build defines
 * CEDAR_PLACE_SECTIONS to switch it on; without it, as on a host, the
 * words mean nothing.
 *
 * CEDAR_INLINE is for the small helpers in headers that RAM-resident
 * functions use: with placement on they must not end up as separate
 * functions in flash, so they are forced inline.
 *
 * Constants need no word of their own: the firmware build maps all
 * read-only data of this code to RAM, as the reference library's is.
 *
 * spec/standalone.md section 4.
 * Written from the specifications in spec/.
 */
#ifndef CEDAR_PLACE_H
#define CEDAR_PLACE_H

#ifdef CEDAR_PLACE_SECTIONS
#define CEDAR_PLACE_STR2(x) #x
#define CEDAR_PLACE_STR(x) CEDAR_PLACE_STR2(x)
/* A section name of its own for every function, so that the linker
 * can still drop the ones nothing uses. */
#define CEDAR_RAM_ALWAYS \
    __attribute__((section(".iram1.cedar." CEDAR_PLACE_STR(__COUNTER__))))
#define CEDAR_RAM_WAKE \
    __attribute__((section(".phyiram.cedar." CEDAR_PLACE_STR(__COUNTER__))))
#define CEDAR_INLINE static inline __attribute__((always_inline))
#else
#define CEDAR_RAM_ALWAYS
#define CEDAR_RAM_WAKE
#define CEDAR_INLINE static inline
#endif

#endif /* CEDAR_PLACE_H */
