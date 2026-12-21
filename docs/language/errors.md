# Errors

```swift
func parse(_ s: String) throws -> Double {
    guard let n = Double(s) else { throw ParseError(text: s) }
    return n
}

do {
    let n = try parse(input)
    use(n)
} catch let e as ParseError {
    report(e.text)
} catch {
    print(error)
}

let maybe = try? parse(input)      // nil on error
```

- `throw value` raises `value` unchanged, like `error(value, 0)`.
  `error(msg, level)` adds position information at the given level.
- `throws` and `try` are erased: they compile to nothing. Callable type
  annotations may also say `throws`, for example `(String) throws -> Double`
  or `() async throws -> String`. `tork check` uses them for known callables:
  a `throws` call needs `try`, and a `func` that is not `throws` must catch
  every error its `throw` and `try` calls raise
  ([Effects](../toolchain/check.md#effects)).
- `catch let e as T` tests `e is T`. A bare `catch` binds `error`. Unmatched
  errors are re-raised.
- `pcall` and `xpcall` remain available unchanged.

| Construct | Compiles to | Cost |
|---|---|---|
| `do { } catch { }` | an in-frame protected region: one instruction installs the handler and one removes it, with no closure | faster than `pcall` with a closure, which allocates the closure |
| `try? f(x)` | an in-frame protected region around the operand; all its results on success, one `nil` on failure | parity with `pcall(f, x)` |
| `throw v` | raise | parity with `error(v, 0)` |
