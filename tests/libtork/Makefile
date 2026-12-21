# libtork unit tests (tests/AGENTS.md): built from source with
# AddressSanitizer, UBSan and TORK_ASSERT. All output goes under the root
# build/ folder (R5).
CC  ?= cc
.DEFAULT_GOAL := all
CXX ?= c++
ROOT  := ../..
BUILD ?= $(ROOT)/build/make/tests/libtork
CFLAGS ?= -O1 -g
SAN   := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
WARN  := -Wall -Wextra -pedantic -Werror
INC   := -I$(ROOT)/libtork/include -I$(ROOT)/libtork/src/bytecode -I$(ROOT)/libtork/src/vm
VM_SRC := $(wildcard $(ROOT)/libtork/src/vm/*.c)
VM_HDR := $(wildcard $(ROOT)/libtork/src/vm/*.h) $(wildcard $(ROOT)/libtork/src/bytecode/*.h) $(wildcard $(ROOT)/libtork/include/*.h)
COMP_SRC := $(wildcard $(ROOT)/libtork/src/compiler/*.c)
LIB_SRC  := $(wildcard $(ROOT)/libtork/src/lib/*.c)
STDLIB_CHUNKS := $(ROOT)/build/make/libtork/stdlib_table.c
LIB_SRC += $(STDLIB_CHUNKS)
$(STDLIB_CHUNKS): $(wildcard $(ROOT)/libtork/src/lib/table/*.tork) $(ROOT)/libtork/tools/embed.c
	$(MAKE) -C $(ROOT)/libtork stdlib-chunks

BATTERIES := math concurrency foundation
BAT_INC := $(foreach b,$(BATTERIES),-I$(ROOT)/batteries/$(b)/include)
BAT_SRC := $(foreach b,$(BATTERIES),$(wildcard $(ROOT)/batteries/$(b)/native/*.c))
BAT_CHUNKS := $(foreach b,$(BATTERIES),$(ROOT)/build/make/batteries/$(b)/embedded.c)
$(BAT_CHUNKS): $(wildcard $(ROOT)/batteries/math/src/*.tork $(ROOT)/batteries/concurrency/*.tork $(ROOT)/batteries/foundation/src/*.tork) $(ROOT)/libtork/tools/embed.c
	$(MAKE) -C $(ROOT)/batteries all

TOOLS_SRC := $(wildcard $(ROOT)/libtork/src/compiler/tools/*.c)
TOOLS_HDR := $(wildcard $(ROOT)/libtork/src/compiler/tools/*.h) $(wildcard $(ROOT)/libtork/src/compiler/tools/*.def)
COMP_HDR := $(wildcard $(ROOT)/libtork/src/compiler/*.h)
TESTS := mem string table gc
CASES := $(wildcard $(ROOT)/tests/conformance/*.cases)
all: $(TESTS:%=$(BUILD)/%_test) $(BUILD)/front_test $(BUILD)/vm_test $(BUILD)/api_test $(BUILD)/headers_cpp.o

test: all
	@for t in $(TESTS); do echo "$$t"; $(BUILD)/$${t}_test || exit 1; done
	@echo "front"; $(BUILD)/front_test $(ROOT)
	@echo "vm"; $(BUILD)/vm_test $(ROOT)
	@echo "api"; $(BUILD)/api_test
	@echo "all libtork tests passed"

$(BUILD)/%_test: %_test.c util.h $(VM_SRC) $(VM_HDR)
	@mkdir -p $(@D)
	$(CC) -std=c99 $(WARN) $(CFLAGS) $(SAN) -DTORK_ASSERT $(INC) $< $(VM_SRC) -o $@ -lm

# docs/internals/compiler.md: the compiler front end, with its case files.
$(BUILD)/front_test: $(TOOLS_SRC) $(TOOLS_HDR) front_test.c util.h $(VM_SRC) $(LIB_SRC) $(COMP_SRC) $(COMP_HDR) $(VM_HDR)
	@mkdir -p $(@D)
	$(CC) -std=c99 $(WARN) $(CFLAGS) $(SAN) -DTORK_ASSERT $(INC) -I$(ROOT)/libtork/src/compiler front_test.c $(VM_SRC) $(LIB_SRC) $(COMP_SRC) $(TOOLS_SRC) -o $@ -lm

# docs/internals/instructions.md: compiling and running, with the conformance scripts.
$(BUILD)/vm_test: $(BAT_SRC) $(BAT_CHUNKS) vm_test.c util.h $(VM_SRC) $(LIB_SRC) $(COMP_SRC) $(VM_HDR) $(COMP_HDR) $(wildcard $(ROOT)/tests/conformance/*)
	@mkdir -p $(@D)
	$(CC) -std=c99 -D_POSIX_C_SOURCE=200809L $(WARN) $(CFLAGS) $(SAN) -DTORK_ASSERT $(INC) -I$(ROOT)/libtork/src/compiler $(BAT_INC) vm_test.c $(BAT_SRC) $(BAT_CHUNKS) $(VM_SRC) $(LIB_SRC) $(COMP_SRC) -o $@ -lm

# docs/embedding/c-api.md: a host using only the public headers.
API_OBJ := $(patsubst %,$(BUILD)/obj/%.o,$(notdir $(basename $(VM_SRC) $(LIB_SRC) $(COMP_SRC))))
$(BUILD)/api_test: api_test.c $(API_OBJ) $(BAT_SRC) $(BAT_CHUNKS)
	@mkdir -p $(@D)
	$(CC) -std=c99 -D_POSIX_C_SOURCE=200809L $(WARN) $(CFLAGS) $(SAN) -DTORK_ASSERT -I$(ROOT)/libtork/include $(BAT_INC) $^ -o $@ -lm

# The library's objects for api_test, each with its own part's include paths.
$(BUILD)/obj/%.o: $(ROOT)/libtork/src/vm/%.c $(VM_HDR)
	@mkdir -p $(@D)
	$(CC) -std=c99 $(WARN) $(CFLAGS) $(SAN) -DTORK_ASSERT $(INC) -c $< -o $@
$(BUILD)/obj/%.o: $(ROOT)/libtork/src/lib/%.c $(VM_HDR)
	@mkdir -p $(@D)
	$(CC) -std=c99 $(WARN) $(CFLAGS) $(SAN) -DTORK_ASSERT $(INC) -c $< -o $@
$(BUILD)/obj/stdlib_%.o: $(ROOT)/build/make/libtork/stdlib_%.c $(VM_HDR)
	@mkdir -p $(@D)
	$(CC) -std=c99 $(WARN) $(CFLAGS) $(SAN) -DTORK_ASSERT $(INC) -c $< -o $@
$(BUILD)/obj/%.o: $(ROOT)/libtork/src/compiler/%.c $(COMP_HDR) $(VM_HDR)
	@mkdir -p $(@D)
	$(CC) -std=c99 $(WARN) $(CFLAGS) $(SAN) -DTORK_ASSERT -I$(ROOT)/libtork/include -I$(ROOT)/libtork/src/bytecode -c $< -o $@

# docs/embedding/c-api.md: the headers also compile as C++.
$(BUILD)/headers_cpp.o: headers.cpp $(VM_HDR)
	@mkdir -p $(@D)
	$(CXX) -std=c++11 $(WARN) $(INC) -c $< -o $@

clean:
	rm -rf $(BUILD)

.PHONY: all test clean
