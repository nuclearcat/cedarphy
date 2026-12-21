# Host build and tests of the portable code.
#   make -C tests check
# Output goes to $(O), which is not committed.

CC      ?= gcc
O       ?= .out
STRICT  := -std=c11 -Wall -Wextra -Werror -pedantic
SAN     := -fsanitize=undefined,address -fno-sanitize-recover=all -g
SRC     := $(wildcard ../src/*.c)
TESTS   := test_channel test_runtime test_tracking test_init test_cal \
           test_cal_tx test_cal_dciq test_cal_rx test_init_ours \
           test_standalone

TARGET  := $(wildcard ../target/esp32/*.c)
# The hybrid wrappers and hooks of the target layer, run on the host
# against a stand-in for the shim.
WRAP    := ../target/esp32/cedar_wrap_esp32.c
# The calibrations that exist both here and behind a hook: everything
# is built and tested a second time with all of them routed to their
# hooks (src/cedar_hooks.h).
# The transmitter and receiver calibrations need a radio to give
# sensible results.  test_init_bb follows the init sequence step by
# step with stand-ins that record the calls, so it keeps those
# calibrations behind their hooks (TXHOOK) in both of its builds;
# test_init_ours is its counterpart for the default build, with all
# our calibrations running against a model of the radio
# (radio_model.h).  The wrapper test is built all three ways, and a
# fourth with only the RX IQ step routed out.
TXHOOK  := -DCEDAR_USE_HOOK_TX_CAP -DCEDAR_USE_HOOK_SUPPLY_REF \
           -DCEDAR_USE_HOOK_TX_POWER -DCEDAR_USE_HOOK_TX_DC \
           -DCEDAR_USE_HOOK_TX_IQ -DCEDAR_USE_HOOK_BT_TX_DC \
           -DCEDAR_USE_HOOK_BT_TX_IQ -DCEDAR_USE_HOOK_BT_TX_POWER \
           -DCEDAR_USE_HOOK_RX_DC -DCEDAR_USE_HOOK_RX_IQ
HOOKED  := -DCEDAR_USE_HOOK_SYNTH_CAL -DCEDAR_USE_HOOK_RC_FILTER \
           -DCEDAR_USE_HOOK_CAL_COMPARE -DCEDAR_USE_HOOK_CAL_EXPORT \
           $(TXHOOK)
SEQTESTS := test_init_bb
# Our RX DC calibration with the RX IQ step inside it left to its hook.
RXIQHOOK := -DCEDAR_USE_HOOK_RX_IQ
RXIQTESTS := test_cal_rx
HTESTS  := test_init test_init_bb

.PHONY: check strict test test-link place target-syntax clean

check: strict test test-link place target-syntax

# Every portable file on its own, with no test headers in reach.
strict:
	@mkdir -p $(O)
	@for f in $(SRC); do \
		$(CC) $(STRICT) -c $$f -o $(O)/$$(basename $$f .c).o || exit 1; \
		$(CC) $(STRICT) $(HOOKED) -c $$f -o $(O)/$$(basename $$f .c).h.o \
			|| exit 1; \
		$(CC) $(STRICT) $(RXIQHOOK) -c $$f -o $(O)/$$(basename $$f .c).q.o \
			|| exit 1; \
	done
	@echo "strict build: ok"

test:
	@mkdir -p $(O)
	@for t in $(TESTS); do \
		$(CC) $(STRICT) $(SAN) -I../src $(SRC) fake_hal.c $$t.c \
			-o $(O)/$$t || exit 1; \
		$(O)/$$t || exit 1; \
	done
	@for t in $(SEQTESTS); do \
		$(CC) $(STRICT) $(SAN) $(TXHOOK) -I../src $(SRC) fake_hal.c $$t.c \
			-o $(O)/$$t || exit 1; \
		$(O)/$$t || exit 1; \
	done
	@for t in $(RXIQTESTS); do \
		$(CC) $(STRICT) $(SAN) $(RXIQHOOK) -I../src $(SRC) fake_hal.c $$t.c \
			-o $(O)/$$t.rxiq || exit 1; \
		$(O)/$$t.rxiq || exit 1; \
	done
	@for t in $(HTESTS); do \
		$(CC) $(STRICT) $(SAN) $(HOOKED) -I../src $(SRC) fake_hal.c $$t.c \
			-o $(O)/$$t.hooked || exit 1; \
		$(O)/$$t.hooked || exit 1; \
	done
	@$(CC) $(STRICT) $(SAN) -DFAKE_NO_HOOKS -I../src \
		-I../target/esp32 $(SRC) $(WRAP) fake_hal.c test_wrap.c \
		-o $(O)/test_wrap
	@$(O)/test_wrap
	@$(CC) $(STRICT) $(SAN) $(TXHOOK) -DFAKE_NO_HOOKS -I../src \
		-I../target/esp32 $(SRC) $(WRAP) fake_hal.c test_wrap.c \
		-o $(O)/test_wrap.txhook
	@$(O)/test_wrap.txhook
	@$(CC) $(STRICT) $(SAN) $(RXIQHOOK) -DFAKE_NO_HOOKS -I../src \
		-I../target/esp32 $(SRC) $(WRAP) fake_hal.c test_wrap.c \
		-o $(O)/test_wrap.rxiq
	@$(O)/test_wrap.rxiq
	@$(CC) $(STRICT) $(SAN) $(HOOKED) -DFAKE_NO_HOOKS -I../src \
		-I../target/esp32 $(SRC) $(WRAP) fake_hal.c test_wrap.c \
		-o $(O)/test_wrap.hooked
	@$(O)/test_wrap.hooked

# The link layer of the build without the reference library, as it
# is, against the fake HAL and a stand-in for the ROM's table.
LINK    := ../target/esp32/cedar_link_esp32.c

test-link:
	@mkdir -p $(O)
	@$(CC) $(STRICT) $(SAN) -DFAKE_NO_TABLE_INSTALL -I../src $(SRC) $(LINK) \
		fake_hal.c test_link.c -o $(O)/test_link
	@$(O)/test_link

# The placement words switched on: every portable file must still
# compile, each marked function in a section of its own.
place:
	@mkdir -p $(O)
	@for f in $(SRC) $(LINK) ../target/esp32/cedar_hal_esp32.c; do \
		$(CC) $(STRICT) -DCEDAR_PLACE_SECTIONS -DCEDAR_STANDALONE \
			-I../src -c $$f -o $(O)/place.o || exit 1; \
	done
	@echo "placement build: ok"

# The ESP32 target layer cannot be built here; check that it at least
# parses cleanly with the host compiler.
target-syntax:
	@for f in $(TARGET); do \
		$(CC) $(STRICT) -fsyntax-only -I../src -I../target/esp32 $$f \
			|| exit 1; \
	done
	@echo "target syntax check: ok ($(words $(TARGET)) files)"

clean:
	rm -rf $(O)
