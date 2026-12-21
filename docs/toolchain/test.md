# tork test and tork bench

## `tork test`

`tork test [paths...] [--filter text] [--json [--list]]`

- With no paths, in a package, it runs every file of every test target. Paths
  name test files or folders of them.
- Each file runs in a new state with every battery opened. The names of
  `Testing.environment()` (`test`, `expect`, ...) are set as globals of that
  state, the file runs, and then `Testing.run(filter)` prints its tests and
  benchmarks. `run` is called in a task, and the command drives the
  scheduler until it ends, so test bodies may suspend ([Expectations](../batteries/testing.md#expectations)). A file under the package's `Tests/` or `Benchmarks/` is loaded
  from the package's bundle, so it can import the library targets; any other
  file uses the `require` that reads files.
- A final line totals the tests of all files. The command exits 1 when a test
  fails or a file does not load.
- `--json` prints JSON lines for editors instead: one object per line, each
  with an `event`. A `test` event has the test's `file`, the `line` of its
  `test(...)` call, its full `name`, its `status` (`passed`, `failed` or
  `skipped`), `seconds`, and for a failed or skipped test a `message` (the
  failures, one per line, or the reason). A `benchmark` event has `file`,
  `name`, `iterations`, `seconds` and `bytes` (per iteration; null when not
  counted). An `error` event has the `file` and the `message` of a file that
  does not load or run. A final `summary` event has `files`, `tests`,
  `passed`, `failed` and `skipped` (only `files` with `--list`). The
  program's own output goes to standard error.
- `--list` (with `--json`) runs each file's declarations only and prints a
  `test` event, with no `status` or `seconds`, for each test that `--filter`
  selects; the tests do not run.

```
{"event":"test","file":"Tests/strings.tork","line":12,"name":"strings / components","status":"failed","seconds":0.0001,"message":"expected [\"a\", \"b\"], got [\"a\"] (strings.tork:14)"}
{"event":"summary","files":1,"tests":1,"passed":0,"failed":1,"skipped":0}
```

## `tork bench`

- With no paths, in a package, it runs every `.tork` file of `Benchmarks/`;
  paths name benchmark files or folders. Each file runs as `tork test` runs a
  test file, quietly, and its benchmarks are measured by Testing (median of 5
  samples, [Declaring tests](../batteries/testing.md#declaring-tests)).
- The report has one row per benchmark: the file, the benchmark's name, the
  iterations per sample, the time per iteration and the bytes allocated per
  iteration, which Testing counts in one extra untimed batch through
  the command's `onallocate` counter.
