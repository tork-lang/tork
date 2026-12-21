# libtork

The Tork core: runtime, standard library, `task` scheduler and compiler, in
pure C99 ([docs/embedding](../docs/embedding/README.md)). Three ways to add it to a project:

1. **Amalgamation.** `python3 libtork/amalgamate.py` (or `make dist` at the
   repository root) writes `build/dist/tork.c` and `build/dist/tork.h`. Copy
   both and compile `tork.c` with any C99 compiler: `cc -O2 -c tork.c`.
2. **Source folder.** Copy `libtork/` and compile `src/vm/*.c`,
   `src/lib/*.c` and `src/compiler/*.c` with `-Iinclude -Isrc/bytecode
   -Isrc/vm`.
3. **Library.** `make -C libtork` builds `libtork.a`; from CMake,
   `add_subdirectory(libtork)` and link `tork::tork`.

```c
#include <stdio.h>
#include "tork.h"

int main(void) {
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    if (!L)
        return 1;
    tk_openlibs(L);
    tk_sandbox(L);
    if (tk_dostring(L, "print(\"hello from Tork\")") != TK_OK) {
        const char *msg = tk_tostring(L, -1);
        fprintf(stderr, "%s\n", msg ? msg : "error");
    }
    tk_close(L);
}
```

## Configuration

Define these in `include/torkconf.h` or on the compiler command line; they
work the same on the amalgamation and on the sources.

| Macro | Effect |
|---|---|
| `TORK_NO_COMPILER` | no compiler: the host loads precompiled bytecode with `tk_load` |
| `TORK_NO_TASK` | no `task` scheduler; `async` code cannot run |
| `TORK_NO_LIB_<NAME>` | leaves out one library: `BASE`, `COROUTINE`, `STRING`, `TABLE`, `BIT32`, `INTEGER`, `VECTOR`, `BUFFER`, `UTF8`, `OS`, `DEBUG` |
| `TORK_USE_COMPUTED_GOTO` | `0` for the plain `switch` interpreter; on by default where the compiler has computed goto |
| `TORK_ASSERT` | internal consistency checks (slow; for testing) |

`python3 tests/libtork/dist.py` builds every configuration from the
amalgamation and runs the conformance scripts that apply to it.

Math and Concurrency are optional batteries, enabled by registering their loaders.
They are absent from this archive and from `tk_openlibs`.
