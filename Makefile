# Tork: builds every layer. Each layer also builds alone from its own folder.
LAYERS := libtork batteries toolchain

all:
	@for d in $(LAYERS); do $(MAKE) -C $$d all || exit 1; done

TORK := $(CURDIR)/build/make/toolchain/tork
SAN  := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

# Unit tests (sanitized builds under build/make/tests), the tork command's
# tests (a package, a bundle run by a host without the compiler, a scripted
# REPL session), the batteries' tests through `tork test`, and the
# conformance suite run through the Testing battery (docs/batteries/testing.md).
test:
	$(MAKE) -C tests/libtork test
	$(MAKE) all
	cd tests/toolchain/modules && ../../../build/make/toolchain/tork run main.tork
	cd tests/toolchain/package && $(TORK) run app x > /dev/null && $(TORK) test > /dev/null && \
		$(TORK) bench > /dev/null && $(TORK) build -o $(CURDIR)/build/make/tests/toolchain/package > /dev/null
	@mkdir -p build/make/tests/toolchain
	$(CC) -std=c99 -Wall -Wextra -pedantic -Werror -O1 -g $(SAN) -DTORK_NO_COMPILER -Ilibtork/include -Ibatteries/math/include -Ilibtork/src/vm -Ilibtork/src/bytecode \
		libtork/src/vm/*.c libtork/src/lib/*.c build/make/libtork/stdlib_table.c batteries/math/native/*.c build/make/batteries/math/embedded.c tests/toolchain/bundle_host.c -lm -o build/make/tests/toolchain/bundle_host
	build/make/tests/toolchain/bundle_host build/make/tests/toolchain/package/app.tkb > /dev/null
	build/make/toolchain/tork < tests/toolchain/repl.in 2>&1 | diff -u tests/toolchain/repl.out -
	build/make/toolchain/tork repl --json < tests/toolchain/repl.json.in | sed 's/,"seconds":[0-9.e+-]*//' | diff -u tests/toolchain/repl.json.out -
	build/make/toolchain/tork fmt - < tests/toolchain/fmt/input.tork | diff -u tests/toolchain/fmt/expected.tork -
	build/make/toolchain/tork fmt --check tests/toolchain/fmt/expected.tork
	python3 tests/toolchain/fmt_repo.py build/make/toolchain/tork
	python3 tests/toolchain/lint_repo.py build/make/toolchain/tork
	python3 tests/toolchain/docref.py build/make/toolchain/tork
	python3 tests/toolchain/docexamples.py build/make/toolchain/tork
	python3 tests/toolchain/samples.py build/make/toolchain/tork build/make/tests/samples > /dev/null
	python3 tests/toolchain/skill_examples.py build/make/toolchain/tork
	(build/make/toolchain/tork lint tests/toolchain/lint; echo "exit $$?") | diff -u tests/toolchain/lint/lint.out -
	python3 tests/toolchain/check.py build/make/toolchain/tork
	$(MAKE) -C toolchain test-check
	python3 tests/toolchain/check.py build/make/toolchain/tork tests/conformance batteries
	cd tests/toolchain/package && $(TORK) doc -o $(CURDIR)/build/make/tests/doc
	cat build/make/tests/doc/Shapes.md build/make/tests/doc/index.md | diff -u tests/toolchain/doc.md -
	cd tests/toolchain/debug && ../../../build/make/toolchain/tork debug program.tork < session.in | diff -u session.out -
	python3 tests/toolchain/dap.py build/make/toolchain/tork > /dev/null
	python3 tests/toolchain/lsp.py build/make/toolchain/tork > /dev/null
	python3 tests/toolchain/harden.py build/make/toolchain/tork build/make/tests/toolchain/harden
	build/make/toolchain/tork test --check-contracts tests/toolchain/contracts/contracts_test.tork > /dev/null
	build/make/toolchain/tork test tests/toolchain/contracts/erased_test.tork > /dev/null
	@echo "toolchain tests passed"
	build/make/toolchain/tork test $(wildcard batteries/*/tests) > /dev/null
	build/make/toolchain/tork run tests/batteries/runner.tork scripts tests/conformance build/make/tests/libtork/vm_test --run > /dev/null
	@echo "battery tests passed; the conformance suite passed through Testing"
	SAN="$(SAN)" python3 tests/libtork/dist.py
	$(MAKE) examples

# The examples (docs/internals/repository.md): each C host is built against libtork's public
# headers and run, and the CLI tool runs with `tork run`; together they must
# print tests/examples.out.
EXAMPLES := build/make/examples
examples:
	$(MAKE) -C libtork all
	$(MAKE) -C batteries all
	$(MAKE) -C toolchain all
	@mkdir -p $(EXAMPLES)
	$(CC) -std=c99 -Wall -Wextra -pedantic -Werror -O2 -Ilibtork/include examples/embed-c/main.c build/make/libtork/libtork.a -lm -o $(EXAMPLES)/embed-c
	$(CC) -std=c99 -Wall -Wextra -pedantic -Werror -O2 -Ilibtork/include examples/embed-game/game.c build/make/libtork/libtork.a -lm -o $(EXAMPLES)/embed-game
	$(CC) -std=c99 -Wall -Wextra -pedantic -Werror -O2 -DENGINE_HEADLESS -Ilibtork/include -Ibatteries/math/include -Iexamples/embed-game-engine -Iexamples/common examples/embed-game-engine/*.c examples/common/live_editor.c build/make/libtork/libtork.a build/make/batteries/libtork_math.a -lm -o $(EXAMPLES)/embed-game-engine-headless
	$(CC) -std=c99 -Wall -Wextra -pedantic -Werror -O2 -DENGINE_HEADLESS -Ilibtork/include -Ibatteries/math/include examples/embed-gear-swarm/swarm.c build/make/libtork/libtork.a build/make/batteries/libtork_math.a -lm -o $(EXAMPLES)/embed-gear-swarm
	$(CC) -std=c99 -Wall -Wextra -pedantic -Werror -O2 -DENGINE_HEADLESS -Ilibtork/include -Ibatteries/math/include examples/embed-obby/obby.c build/make/libtork/libtork.a build/make/batteries/libtork_math.a -lm -o $(EXAMPLES)/embed-obby
	(cd examples/embed-c && ../../$(EXAMPLES)/embed-c script.tork && \
	 cd ../embed-game && ../../$(EXAMPLES)/embed-game game.tork && \
	 cd ../embed-game-engine && ../../$(EXAMPLES)/embed-game-engine-headless --headless Sources/Shapes/*.tork && \
	 cd ../embed-gear-swarm && ../../$(EXAMPLES)/embed-gear-swarm --headless swarm.tork && \
	 cd ../embed-obby && ../../$(EXAMPLES)/embed-obby --headless obby.tork && \
	 cd ../cli-tool && $(TORK) run wordcount.tork --top 3 sample.txt) | diff -u tests/examples.out -
	@echo "examples passed"

# The amalgamation, build/dist/tork.c and tork.h (docs/embedding/README.md).
dist:
	python3 libtork/amalgamate.py

# Fuzzes the compiler front end (FUZZ_RUNS inputs, default 100000).
fuzz:
	$(MAKE) -C tests/fuzz run

# AOT conformance, specialization, structs/zero-GC, and multi-target verification.
# The parts are independent: make -j3 test-aot runs them side by side.
test-aot: test-aot-suite test-aot-targets test-aot-structs
test-aot-suite: all
	python3 tests/toolchain/aot.py build/make/toolchain/tork build/make/tests/aot
test-aot-targets: all
	python3 tests/toolchain/aot_targets.py build/make/toolchain/tork build/make/tests/aot-targets
test-aot-structs: all
	python3 tests/toolchain/struct_parity.py build/make/toolchain/tork build/make/tests/struct-parity

# Removes every generated file: all output lives under build/.
clean:
	rm -rf build

.PHONY: all test test-aot test-aot-suite test-aot-targets test-aot-structs examples dist fuzz clean
