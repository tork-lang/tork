# Bytecode

`tork build` compiles ahead of time: a single file to bytecode, or a package
to one bundle per product.

## Single files

`tork build --bytecode file.tork` writes the chunk `tk_load` takes, compiled
at optimization level 1 (or `-O level`) and named `@file.tork`. A host runs it
as it runs any chunk. It can import only what the host's `require` provides.

## Bundles

In a package, `tork build` writes `.build/<product>.tkb` for each product. A
bundle holds:

- every source file the product can reach (its targets and their dependency
  targets), compiled, under its path from the package root
  (`Sources/GreetCore/greeting.tork`);
- each library target's name and the files it merges;
- the root `.torkrc` aliases, as paths from the package root;
- the entry: an executable product's `main.tork`, or the library a library
  product names first.

Its format, with every integer a little-endian `u32` and every string a
`u32` length and its bytes:

```
"TKBN" version:u8 count:u32 record...       the entry record first
record: 'f' path:string size:u32 chunk[size]       a compiled file
        'F' id:string size:u32 chunk[size]         a stripped compiled file (opaque module id, no .tork suffix)
        'l' name:string n:u32 path:string × n      a library target
        'a' name:string path:string                an alias
        'e' kind:u8 name:string                    the entry: kind 'f' (a file), 'F' (a stripped file) or 'l' (a library)
```

In a stripped bundle (`--strip`), static relative (`./`, `../`), alias (`@alias/...`),
and internal library imports are resolved at build time to opaque module IDs
(`m0`, `m1`, ...), `'f'` records become `'F'` records (whose chunk names are
`"=m0"`, `"=m1"`, ...), and `'a'` alias records are omitted.

In a profiled/encrypted bundle (`--profile`, `--encrypt`), the 4-byte `"TKBN"`
magic is replaced by the profile's bundle magic, and version `2` adds a flags
byte (`0x01` encrypted, `0x02` profiled), optional 1-byte profile fingerprint,
and optional 12-byte ChaCha20 nonce protecting record headers and module IDs while
keeping individual chunks encrypted until lazily loaded.

## Loading a bundle

```c
int tkL_loadbundle(tk_State *L, const char *data, size_t size);
void tkL_openrequire(tk_State *L);
```

- `tkL_loadbundle` registers each file as a module named by its path without
  `.tork` and each library target by its name (`tkL_registermodule`), adds
  the aliases to the registry, and pushes the entry function: the main
  chunk, or for a library product a function returning the library's
  module. It returns `TK_OK`, or an error status with the message pushed, as
  `tk_load` does. Nothing is compiled; a host built with `TORK_NO_COMPILER`
  loads bundles.
- `tkL_openrequire` sets the global `require` to require-by-string over
  registered modules ([import and require](../language/modules.md#import-and-require)): a `./` or `../` path is resolved
  against the requiring chunk's name and found as `path` or `path/init`, an
  `@alias` path through the bundle's aliases, and any other path is a module
  name. It reads no files. A file module that declares public names gives a
  cyclic importer a locked placeholder, as the `tork` command's
  `require` does. The `tork` command uses this `require` for packages and its
  file-reading one for single files.
- A bundle loads in any host linked with the libtork of the same release:
  the chunks carry the bytecode version, which `tk_load` checks.

## C arrays

`--c-array` writes `.build/<product>.c` (or `file.c` for a single file):

```c
const unsigned char tork_<name>[] = { 0x54, 0x4b, ... };
const size_t tork_<name>_size = sizeof tork_<name>;
```

where `<name>` is the product or file name with each character other than a
letter or digit replaced by `_`.

## Release hardening

`tork build` accepts optional release-hardening flags for shipping bytecode to
players without AOT compilation:

| Flag | Effect |
|---|---|
| `--strip` | omits prototype names (keeping `TK_PF_NAMED` label lists), line tables, local/upvalue debug info, and bundle source paths; rewrites static package imports to opaque IDs (`m0`, `m1`, ...); stripped runtime errors report `<chunk>#<bcid>+<pc>` |
| `--symbol-map <file>` | writes an off-device symbol map (module IDs, prototype names, `pc -> line` tables, and mangled-name mappings) for crash symbolication |
| `--profile <seed\|auto>` | diversifies opcodes, constant tags, builtin IDs, `word 0` bit-lanes, and chunk/bundle magic bytes deterministically from a 64-bit hex seed (or a fresh random seed with `auto`) |
| `--profile-out <header>` | writes the matching pure-C99 `TORK_PROFILE_HEADER` file for building the host's `libtork` (default `.build/<product>_profile.h`) |
| `--encrypt` | encrypts entire chunk bodies (strings, constant pools, prototypes, code words, call labels) and bundle container metadata at rest with ChaCha20 (requires `--profile`) |
| `--mangle[=safe\|strict]` | runs whole-program checker analysis (`tkt_check`) to mangle internal classes, properties, methods, enum cases, module exports, and argument labels across the bundle; `safe` (default) pins members reachable across `Any` boundaries, `strict` fails on unpinned dynamic boundaries |
| `--keep-symbols <file>` | allowlist of symbol or `Type.member` names (one per line, `#` comments) that `--mangle` preserves for engine/host interop or serialization |

A host built for a profile defines `-DTORK_PROFILE_HEADER="path/to/profile.h"`
when compiling `libtork` (including the bootstrap `embed` tool or
`amalgamate.py --profile`).

### Symbolicating stripped traces

`tork symbolicate <map> [trace-file]` reads crash text from `trace-file` (or
stdin) and replaces stripped `<chunk>#<bcid>+<pc>` frames and mangled names
using the off-device `.map` file.
