# Host build and tests of the portable code.
#   make -C tests check
# Output goes to $(O), which is not committed.

CC      ?= gcc
O       ?= .out
STRICT  := -std=c11 -Wall -Wextra -Werror -pedantic
SAN     := -fsanitize=undefined,address -fno-sanitize-recover=all -g
SRC     := $(wildcard ../src/*.c)
TESTSRC := fake_hal.c test_channel.c

.PHONY: check strict test clean

check: strict test

# Every portable file on its own, with no test headers in reach.
strict:
	@mkdir -p $(O)
	@for f in $(SRC); do \
		$(CC) $(STRICT) -c $$f -o $(O)/$$(basename $$f .c).o || exit 1; \
	done
	@echo "strict build: ok"

test:
	@mkdir -p $(O)
	$(CC) $(STRICT) $(SAN) -I../src $(SRC) $(TESTSRC) -o $(O)/test_channel
	$(O)/test_channel

clean:
	rm -rf $(O)
