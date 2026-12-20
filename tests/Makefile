# Host build and tests of the portable code.
#   make -C tests check
# Output goes to $(O), which is not committed.

CC      ?= gcc
O       ?= .out
STRICT  := -std=c11 -Wall -Wextra -Werror -pedantic
SAN     := -fsanitize=undefined,address -fno-sanitize-recover=all -g
SRC     := $(wildcard ../src/*.c)
TESTS   := test_channel test_runtime test_tracking test_init test_init_bb

TARGET  := $(wildcard ../target/esp32/*.c)
# The hybrid wrappers and hooks of the target layer, run on the host
# against a stand-in for the shim.
WRAP    := ../target/esp32/cedar_wrap_esp32.c

.PHONY: check strict test target-syntax clean

check: strict test target-syntax

# Every portable file on its own, with no test headers in reach.
strict:
	@mkdir -p $(O)
	@for f in $(SRC); do \
		$(CC) $(STRICT) -c $$f -o $(O)/$$(basename $$f .c).o || exit 1; \
	done
	@echo "strict build: ok"

test:
	@mkdir -p $(O)
	@for t in $(TESTS); do \
		$(CC) $(STRICT) $(SAN) -I../src $(SRC) fake_hal.c $$t.c \
			-o $(O)/$$t || exit 1; \
		$(O)/$$t || exit 1; \
	done
	@$(CC) $(STRICT) $(SAN) -DFAKE_NO_HOOKS -I../src -I../target/esp32 \
		$(SRC) $(WRAP) fake_hal.c test_wrap.c -o $(O)/test_wrap
	@$(O)/test_wrap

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
