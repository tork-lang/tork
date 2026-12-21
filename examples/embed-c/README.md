# embed-c

The smallest useful host. `main.c` gives the script one C function, `add`,
runs `script.tork`, then calls the `greet` function the script defined
([docs/embedding/c-api.md](../../docs/embedding/c-api.md)).

Quick start:

```
./run.sh
```

Or manually from the repository root, after `make`:

```
cc -std=c99 -O2 -Ilibtork/include examples/embed-c/main.c build/make/libtork/libtork.a -lm -o build/make/examples/embed-c
cd examples/embed-c && ../../build/make/examples/embed-c script.tork
```

It prints:

```
2 + 3 =	5
hello from Tork, C
```

`.torkrc` tells `tork lint` and `tork check` that the host gives the global
`add`.
