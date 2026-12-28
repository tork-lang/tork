# batteries: optional libraries. Builds alone or from the repository root
# (libtork first: the embed tool links it).
CC     ?= cc
AR     ?= ar
CFLAGS ?= -O2
# All output goes under the repository's build/ folder (AGENTS.md).
BUILD  ?= ../build/make/batteries
LIBTORK ?= ../build/make/libtork/libtork.a
NATIVE_EMBED ?= ../build/make/libtork/tools/embed
TORK_CFLAGS = -std=c99 -Wall -Wextra -pedantic $(if $(TORK_WERROR),-Werror) -MMD -MP

BATTERIES := foundation math concurrency testing logging inspect io system networking
PRESENT   := $(foreach b,$(BATTERIES),$(if $(wildcard $(b)/native/*.c),$(b)))
# The module name each battery registers (docs/batteries/README.md).
MODULE_foundation := Foundation
MODULE_testing    := Testing
MODULE_io         := IO
MODULE_system     := System
MODULE_math       := Math
MODULE_concurrency := Concurrency
MODULE_logging    := Logging
MODULE_inspect    := Inspect
MODULE_networking := Networking
# Declared inter-battery header dependencies (batteries/system/README.md).
EXTRA_INC_system  := -Iio/include

all: $(patsubst %,$(BUILD)/libtork_%.a,$(PRESENT))

$(NATIVE_EMBED): ../libtork/tools/embed.c
	$(MAKE) -C ../libtork stdlib-chunks

# A battery sees libtork's public headers and its own include/ only
# (docs/batteries/README.md, docs/internals/repository.md). Its Tork sources, src/*.tork then <name>.tork,
# become embedded bytecode (docs/internals/repository.md).
define battery_rules
$(1)_TORK := $(sort $(wildcard $(1)/src/*.tork)) $(wildcard $(1)/$(1).tork)
$(BUILD)/libtork_$(1).a: $(patsubst %.c,$(BUILD)/%.o,$(wildcard $(1)/native/*.c)) $(BUILD)/$(1)/embedded.o
	rm -f $$@
	$(AR) rcs $$@ $$^
$(BUILD)/$(1)/native/%.o: $(1)/native/%.c $(wildcard $(1)/native/*.h) $(wildcard $(1)/include/*.h)
	@mkdir -p $$(@D)
	$(CC) $(TORK_CFLAGS) $(CFLAGS) -I../libtork/include -I$(1)/include $(EXTRA_INC_$(1)) -c $$< -o $$@
$(BUILD)/$(1)/embedded.c: $$($(1)_TORK) $(NATIVE_EMBED)
	@mkdir -p $$(@D)
	$(NATIVE_EMBED) $$@ $(1) $(MODULE_$(1)) $$($(1)_TORK)
$(BUILD)/$(1)/embedded.o: $(BUILD)/$(1)/embedded.c
	$(CC) $(TORK_CFLAGS) $(CFLAGS) -I../libtork/include -c $$< -o $$@
endef
$(foreach b,$(PRESENT),$(eval $(call battery_rules,$(b))))

# Header dependencies, so a changed libtork header rebuilds the batteries.
-include $(wildcard $(BUILD)/*/native/*.d $(BUILD)/*/*.d)

clean:
	rm -rf $(BUILD)

.PHONY: all clean
