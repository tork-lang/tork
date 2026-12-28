# toolchain: the tork command. Builds alone or from the repository root.
CC     ?= cc
CFLAGS ?= -O2
# All output goes under the repository's build/ folder (AGENTS.md).
BUILD  ?= ../build/make/toolchain
TORK_CFLAGS = -std=c99 -Wall -Wextra -pedantic $(if $(TORK_WERROR),-Werror) -MMD -MP

TOOLS := cli repl build check fmt lint doc debug lsp package aot aot/backends/tork2c target
SRC   := $(filter-out %win32.c,$(foreach t,$(TOOLS),$(wildcard $(t)/*.c)))
# The developer tools' front end (docs/toolchain/README.md) lives beside the
# compiler but is built into this command only.
TKT   := ../libtork/src/compiler/tools
TKT_SRC := $(wildcard $(TKT)/*.c)
OBJ   := $(patsubst %.c,$(BUILD)/%.o,$(SRC)) $(patsubst $(TKT)/%.c,$(BUILD)/tkt/%.o,$(TKT_SRC)) \
         $(BUILD)/check/defs.o $(BUILD)/target/srcfiles.o
INC   := -I../libtork/include -I$(TKT) $(patsubst %,-I%,$(wildcard ../batteries/*/include))

# The checker's definition files and the batteries' Tork sources, embedded
# (docs/toolchain/check.md): per battery, its module name, its types.tork (or -)
# and its sources in load order, src/*.tork then <name>.tork.
BATTERIES := foundation:Foundation math:Math concurrency:Concurrency testing:Testing logging:Logging inspect:Inspect system:System io:IO
bdir = ../batteries/$(word 1,$(subst :, ,$(1)))
bargs = -- $(word 2,$(subst :, ,$(1))) $(or $(wildcard $(call bdir,$(1))/types.tork),-) \
        $(sort $(wildcard $(call bdir,$(1))/src/*.tork)) $(wildcard $(call bdir,$(1))/$(word 1,$(subst :, ,$(1))).tork)
PRESENT_B := $(foreach b,$(BATTERIES),$(if $(wildcard $(call bdir,$(b))/native/*.c),$(b)))
DEFS_IN := check/types.tork $(foreach b,$(PRESENT_B),$(wildcard $(call bdir,$(b))/types.tork $(call bdir,$(b))/src/*.tork $(call bdir,$(b))/*.tork))
# The libraries it links, named rather than found, so a fresh tree builds
# them first (libtork last: the batteries use it).
LIBTORK := ../build/make/libtork/libtork.a
BLIBS := $(foreach b,$(PRESENT_B),../build/make/batteries/libtork_$(word 1,$(subst :, ,$(b))).a)
LIBS  := $(BLIBS) $(LIBTORK)

# The C sources AOT builds need, embedded (docs/toolchain/aot.md, "Where the
# runtime comes from"). The CMake build lists the same ones.
AOT_SRC := $(patsubst ../%,%,$(wildcard ../libtork/include/*.h $(foreach d,vm lib compiler bytecode,../libtork/src/$(d)/*.[ch]) \
           ../libtork/src/compiler/tools/*.def aot/runtime/*.[ch] ../hosts/torkhost/*/*.[ch] ../batteries/*/include/*.h ../batteries/*/native/*.[ch]))
AOT_SRC := $(patsubst aot/%,toolchain/aot/%,$(AOT_SRC))
AOT_GEN := build/make/libtork/stdlib_table.c $(foreach b,$(PRESENT_B),build/make/batteries/$(word 1,$(subst :, ,$(b)))/embedded.c)

AR     ?= ar
AOT_BUILD ?= ../build/make/aot
AOT_LIB   := $(AOT_BUILD)/libtork_aot.a
AOT_OBJ   := $(AOT_BUILD)/tork_aot_rt.o
HOST_BUILD ?= ../build/make/hosts
HOST_LIB   := $(HOST_BUILD)/libtorkhost.a
HOST_OBJ   := $(HOST_BUILD)/tork_host.o

all: $(if $(OBJ),$(BUILD)/tork) $(AOT_LIB) $(HOST_LIB)

$(AOT_OBJ): aot/runtime/tork_aot_rt.c aot/runtime/tork_aot.h
	@mkdir -p $(@D)
	$(CC) $(TORK_CFLAGS) $(CFLAGS) -I../libtork/include -I../libtork/src/vm -I../libtork/src/bytecode -Iaot/runtime -c $< -o $@

$(AOT_LIB): $(AOT_OBJ)
	rm -f $@
	$(AR) rcs $@ $^

$(HOST_OBJ): ../hosts/torkhost/src/tork_host.c ../hosts/torkhost/include/tork_host.h
	@mkdir -p $(@D)
	$(CC) $(TORK_CFLAGS) $(CFLAGS) -I../libtork/include -I../hosts/torkhost/include -c $< -o $@

$(HOST_LIB): $(HOST_OBJ)
	rm -f $@
	$(AR) rcs $@ $^

$(BUILD)/tork: $(OBJ) $(LIBS)
	$(CC) $(CFLAGS) $(OBJ) $(LIBS) -lm -lpthread -o $@

# One recipe for every library, so a parallel build makes them once, in order.
$(LIBS) $(addprefix ../,$(AOT_GEN)): layers ;
layers: FORCE
	$(MAKE) -C ../libtork all
	$(MAKE) -C ../batteries all

$(BUILD)/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(TORK_CFLAGS) $(CFLAGS) $(INC) -c $< -o $@

$(BUILD)/tkt/%.o: $(TKT)/%.c $(wildcard $(TKT)/*.h) $(wildcard ../libtork/src/compiler/*.h)
	@mkdir -p $(@D)
	$(CC) $(TORK_CFLAGS) $(CFLAGS) -I../libtork/include -c $< -o $@

$(BUILD)/check/embeddefs: check/gen/embeddefs.c
	@mkdir -p $(@D)
	$(CC) $(TORK_CFLAGS) $(CFLAGS) $< -o $@

$(BUILD)/check/defs.c: $(BUILD)/check/embeddefs $(DEFS_IN)
	$(BUILD)/check/embeddefs $@ check/types.tork $(foreach b,$(PRESENT_B),$(call bargs,$(b)))

$(BUILD)/check/defs.o: $(BUILD)/check/defs.c
	$(CC) $(TORK_CFLAGS) $(CFLAGS) -I$(TKT) -c $< -o $@

$(BUILD)/target/srcfiles.c: $(BUILD)/check/embeddefs $(addprefix ../,$(AOT_SRC) $(AOT_GEN))
	@mkdir -p $(@D)
	$(BUILD)/check/embeddefs --files $@ .. $(AOT_SRC) $(AOT_GEN)

$(BUILD)/target/srcfiles.o: $(BUILD)/target/srcfiles.c target/srcfiles.h
	$(CC) $(TORK_CFLAGS) $(CFLAGS) -Itarget -c $< -o $@

# Header dependencies, so a changed public or compiler header rebuilds.
-include $(OBJ:.o=.d)
-include $(BUILD)/check/cli_main_test.d $(BUILD)/check/session_test.d

clean:
	rm -rf $(BUILD)

# The completed-result host with deterministic failures, reusing production
# objects. Only its driver allocation sites are interposed by the test.
$(BUILD)/check/cli_main_test.o: cli/tork.c cli/cli.h
	@mkdir -p $(@D)
	$(CC) $(TORK_CFLAGS) $(CFLAGS) $(INC) -Dmain=tork_main -c $< -o $@

$(BUILD)/check/session_test.o: ../tests/toolchain/check_session.c check/run.c check/contract.h check/check.h cli/cli.h
	@mkdir -p $(@D)
	$(CC) $(TORK_CFLAGS) $(CFLAGS) $(INC) -c $< -o $@

$(BUILD)/check/session_test: $(BUILD)/check/session_test.o $(BUILD)/check/cli_main_test.o $(OBJ) $(LIBS)
	$(CC) $(CFLAGS) $(BUILD)/check/session_test.o $(BUILD)/check/cli_main_test.o \
		$(filter-out $(BUILD)/check/run.o $(BUILD)/cli/tork.o,$(OBJ)) $(LIBS) -lm -lpthread -o $@

test-check: $(BUILD)/tork $(BUILD)/check/session_test
	$(BUILD)/check/session_test $(BUILD)/check/session-fixture

FORCE:

.PHONY: all clean FORCE layers test-check
