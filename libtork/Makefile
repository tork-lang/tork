# libtork: the drop-in core. Builds alone or from the repository root.
CC     ?= cc
AR     ?= ar
CFLAGS ?= -O2
HOSTCC ?= cc
HOSTCFLAGS ?= -O2
# All output goes under the repository's build/ folder (AGENTS.md).
BUILD  ?= ../build/make/libtork
TORK_CFLAGS = -std=c99 -Wall -Wextra -pedantic $(if $(TORK_WERROR),-Werror) \
              $(if $(TORK_PROFILE_HEADER),-DTORK_PROFILE_HEADER=\"$(TORK_PROFILE_HEADER)\") -MMD -MP

VM_SRC       := $(wildcard src/vm/*.c)
LIB_SRC      := $(wildcard src/lib/*.c)
COMPILER_SRC := $(wildcard src/compiler/*.c)
NATIVE_EMBED ?= $(BUILD)/tools/embed
HOST_OBJ := $(patsubst %.c,$(BUILD)/bootstrap/%.o,$(VM_SRC) $(COMPILER_SRC))
STDLIB_CHUNKS := $(BUILD)/stdlib_table.c
OBJ := $(patsubst %.c,$(BUILD)/%.o,$(VM_SRC) $(LIB_SRC) $(COMPILER_SRC)) $(STDLIB_CHUNKS:.c=.o)

all: $(if $(OBJ),$(BUILD)/libtork.a)

stdlib-chunks: $(STDLIB_CHUNKS)

# The native bootstrap has no dependency on the standard library it generates.
$(BUILD)/tools/embed: tools/embed.c $(HOST_OBJ)
	@mkdir -p $(@D)
	$(HOSTCC) $(TORK_CFLAGS) $(HOSTCFLAGS) -UTORK_NO_COMPILER -Iinclude $^ -lm -o $@
$(BUILD)/bootstrap/src/vm/%.o: src/vm/%.c
	@mkdir -p $(@D)
	$(HOSTCC) $(TORK_CFLAGS) $(HOSTCFLAGS) -UTORK_NO_COMPILER -Iinclude -Isrc/bytecode -Isrc/vm -c $< -o $@
$(BUILD)/bootstrap/src/compiler/%.o: src/compiler/%.c
	@mkdir -p $(@D)
	$(HOSTCC) $(TORK_CFLAGS) $(HOSTCFLAGS) -UTORK_NO_COMPILER -Iinclude -Isrc/bytecode -c $< -o $@
$(BUILD)/stdlib_table.c: src/lib/table/algorithms.tork $(NATIVE_EMBED)
	@mkdir -p $(@D)
	$(NATIVE_EMBED) $@ stdlib_table Table $<
$(BUILD)/stdlib_%.o: $(BUILD)/stdlib_%.c
	$(CC) $(TORK_CFLAGS) $(CFLAGS) -Iinclude -Isrc/bytecode -Isrc/vm -c $< -o $@

$(BUILD)/libtork.a: $(OBJ)
	rm -f $@
	$(AR) rcs $@ $^

# Include paths per part (docs/internals/repository.md): vm and lib see src/vm; the compiler
# sees only the public headers; vm and compiler share src/bytecode
# (docs/internals/repository.md).
$(BUILD)/src/vm/%.o: src/vm/%.c
	@mkdir -p $(@D)
	$(CC) $(TORK_CFLAGS) $(CFLAGS) -Iinclude -Isrc/bytecode -Isrc/vm -c $< -o $@
$(BUILD)/src/lib/%.o: src/lib/%.c
	@mkdir -p $(@D)
	$(CC) $(TORK_CFLAGS) $(CFLAGS) -Iinclude -Isrc/bytecode -Isrc/vm -c $< -o $@
$(BUILD)/src/compiler/%.o: src/compiler/%.c
	@mkdir -p $(@D)
	$(CC) $(TORK_CFLAGS) $(CFLAGS) -Iinclude -Isrc/bytecode -c $< -o $@

clean:
	rm -rf $(BUILD)

-include $(OBJ:.o=.d) $(HOST_OBJ:.o=.d)

.PHONY: all clean stdlib-chunks
