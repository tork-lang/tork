# Fuzzers for outside input (tests/AGENTS.md), built with AddressSanitizer
# and UBSan under the root build/ folder (R5). `make run` fuzzes the front
# end for FUZZ_RUNS inputs.
CC  ?= cc
ROOT  := ../..
BUILD ?= $(ROOT)/build/make/tests/fuzz
CFLAGS ?= -O1 -g
SAN   := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
WARN  := -Wall -Wextra -pedantic -Werror
COMP_SRC := $(wildcard $(ROOT)/libtork/src/compiler/*.c) $(wildcard $(ROOT)/libtork/src/vm/*.c) $(wildcard $(ROOT)/libtork/src/lib/*.c)
COMP_HDR := $(wildcard $(ROOT)/libtork/src/compiler/*.h) $(wildcard $(ROOT)/libtork/include/*.h)
TKT_SRC  := $(ROOT)/libtork/src/compiler/tools/tkt_front.c $(ROOT)/libtork/src/compiler/tools/tkt_outline.c
FUZZ_RUNS ?= 100000

all: $(BUILD)/fuzz_front

$(BUILD)/fuzz_front: fuzz_front.c $(COMP_SRC) $(COMP_HDR) $(TKT_SRC)
	@mkdir -p $(@D)
	$(CC) -std=c99 -D_POSIX_C_SOURCE=200112L $(WARN) $(CFLAGS) $(SAN) -DTORK_ASSERT \
	  -I$(ROOT)/libtork/include -I$(ROOT)/libtork/src/bytecode -I$(ROOT)/libtork/src/vm \
	  -I$(ROOT)/libtork/src/compiler $< $(COMP_SRC) $(TKT_SRC) -o $@

run: all
	$(BUILD)/fuzz_front $(ROOT) $(FUZZ_RUNS)

clean:
	rm -rf $(BUILD)

.PHONY: all run clean
