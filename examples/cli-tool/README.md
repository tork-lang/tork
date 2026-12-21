# cli-tool

`wordcount.tork` is a command-line program for `tork run`. It reads files,
or standard input when given none, and prints the most frequent words. It
uses the System battery for its arguments, files and exit status
([docs/batteries/system.md](../../docs/batteries/system.md)).
It selects `CommandLine` from `System` and `FileHandle` / `FileManager` from `IO` by name, and also
imports `System` for `System.exit`; these imports share the module load
([selective imports](../../docs/language/modules.md#selective-imports)).

Quick start:

```
./run.sh
```

Or manually from the repository root, after `make`:

```
cd examples/cli-tool && ../../build/make/toolchain/tork run wordcount.tork --top 3 sample.txt
```

It prints:

```
22 words, 13 distinct
  1  the      5
  2  dog      3
  3  fox      3
```

A file it cannot read prints `wordcount: cannot read <path>` and exits
with status 1.
