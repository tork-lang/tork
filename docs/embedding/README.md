# Embedding Tork

libtork is the smallest thing that runs Tork: the core an application
copies into its project to run scripts. The host decides what scripts can
touch. Start with [libtork/README.md](../../libtork/README.md) for building
it, and with the hosts in [examples/](../../examples).

## Contents

| Part | Contents | Optional? |
|---|---|---|
| Runtime | values, allocator, GC, strings, tables, functions, interpreter, coroutines, errors, finalizers, sandbox, interrupts, bytecode loader, C API ([C API](c-api.md)) | no |
| Standard library | base, `string`, table methods, `Bit32`, `Int`, `Vector`, `buffer`, `Coroutine`, UTF-8 members of `String`, `os` (clock, time and date), `Debug` | each library can be left out |
| Task scheduler | the scheduler behind `async`/`await` ([Task scheduler](../library/task.md)) | yes |
| Compiler | Tork source to bytecode ([Compiler](../internals/compiler.md)) | yes |

The standard library is these libraries and nothing more. Anything beyond
them is a battery.

## Rules

- **Pure C99** and the C standard library only. No platform calls in the core.
- **Runs under WebAssembly.** libtork works fully when compiled to wasm32: 32-bit pointers, no executable memory, no threads, and
  only C features that compile well to wasm. Tork is built and tested in CI on
  macOS (arm64, x64), Linux (x64, arm64), and Windows (x64, MSVC), and runs under
  WebAssembly in the Playground at [tork-lang.org](https://tork-lang.org).
- **No ambient authority.** No file system, process, network or environment
  access. A host grants capabilities by registering functions or batteries.
- **No build system required.** It compiles with one command, and the same
  sources also provide a CMake file and a plain Makefile.
- **Configuration by macros** in `torkconf.h` or on the compiler command line:
  `TORK_NO_COMPILER`, `TORK_NO_TASK`, `TORK_NO_LIB_<NAME>`,
  `TORK_USE_COMPUTED_GOTO`, `TORK_ASSERT`, `TORK_PROFILE_HEADER`. A build
  without the compiler loads bytecode only; a build without Task has coroutines
  but no scheduler; `TORK_PROFILE_HEADER` names a build-profile header emitted
  by `tork build --profile` to diversify the VM's bytecode encoding and decrypt
  protected bundles at load time.
- **Budgets** ([Goals and budgets](../internals/README.md#goals-and-budgets)): runtime without compiler under 20K lines and
  300 KB of machine code; bare state under 48 KB
  live.

## Adding it to a project

Three ways, from simplest to most flexible:

1. **Amalgamation.** Copy two files, `tork.c` and `tork.h`, into the project
   and compile `tork.c` with any C99 compiler. `make dist` generates them into
   `build/dist/`.
2. **Source folder.** Copy the `libtork/` folder and build its `src/vm/`,
   `src/lib/` and `src/compiler/` sources, or use its CMake file to select
   the sources and include paths.
3. **Library.** Link the prebuilt static or shared library, or use
   `add_subdirectory(libtork)` from CMake.

```c
#include <stdio.h>
#include "tork.h"

int main(void) {
    tk_State *L = tk_newstate(NULL, NULL, NULL);   /* default allocator */
    if (L == NULL) return 1;
    tk_openlibs(L);
    tk_sandbox(L);
    int status = tk_dostring(L, "print(\"hello from Tork\")");
    if (status != TK_OK) {
        const char *message = tk_tostring(L, -1);
        fprintf(stderr, "%s\n", message ? message : "Tork error");
    }
    tk_close(L);
    return status == TK_OK ? 0 : 1;
}
```

## Versioning

This is Tork 0.3.0. `tork.h` defines `TORK_VERSION` (`"0.3.0"`) and
`TORK_VERSION_MAJOR`, `TORK_VERSION_MINOR` and `TORK_VERSION_PATCH`; the
global `_VERSION` is `"Tork 0.3.0"`, and `tork --version` prints it.

There is no compatibility promise before 1.0: the language, the C API and
the bytecode format may change between versions. Bytecode carries a format
version byte ([Bytecode file format](../internals/bytecode-format.md)); a
runtime loads only its own version. Batteries are released with Tork.

## Embedded standard-library sources

Standard-library Tork chunks are compiled by a native
bootstrap embedder linked only with VM/compiler objects. They are then
compiled into the target standard archive and amalgamation. The runtime
compiler can remain disabled. Generated C, objects and bootstrap executables
stay under root `build/`; the core never links a battery archive.

Native Make uses `HOSTCC` / `HOSTCFLAGS` for the bootstrap; cross builds may
supply `NATIVE_EMBED`. CMake cross builds supply `TORK_NATIVE_EMBED` with a
previously built native embedder. The amalgamation prepares the same native
bootstrap and includes the generated chunks, honoring existing component
switches. The Math battery's userdata-tag base remains `TORK_MATH_UTAG`, default 100.

## Deployment and multi-target AOT

- **Standard hybrid host (`hosts/torkhost/`):** `tork_host.h` (`libtorkhost.a`)
  registers AOT C modules alongside hot-reloadable VM modules in one `tk_State`
  so AOT core state persists across live gameplay reloads, and provides a
  zero-overhead dev-mode per-frame GC allocation profiler
  (`tkh_frame_profiler_attach`, `tkh_frame_begin`, `tkh_frame_end`,
  `tkh_frame_profiler_detach`) built on `onallocate`
  ([AOT compiler](../toolchain/aot.md#spotting-allocations-struct-vs-class-and-large-struct-copies)).
- **Multi-target AOT packaging:** `tork targets`, `tork doctor`, `tork kit`,
  and `tork build --aot --target <id> --kind <kind>` build native executables,
  static/shared libraries, Apple XCFrameworks, WebAssembly modules, and
  zero-POSIX portable C99 projects ([builds](../toolchain/build.md#ahead-of-time-c99-compilation---aot)).
- The [deployment architecture reference](deployment.md) documents both the
  shipped C99 AOT multi-target pipeline and future design notes (app shells,
  Swift/Kotlin bindings, worker states, and remote debugging).
