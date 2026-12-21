# IO

The I/O battery: async-first and synchronous file operations, directory management, standard streams, buffered and in-memory streams, binary cursors, and stream combinators. It is a system-authority battery: a host grants filesystem access by calling `tork_open_io`, independently of `System`'s process and environment capabilities.

## Effects and errors

`IO` declares two capability effects in its definition file (`batteries/io/types.tork`) so `tork check` can enforce read-only or pure boundaries:

| Effect | Operations |
|---|---|
| `IORead` | Reading files, listing directories, querying attributes, reading handles / `standardInput` |
| `IOWrite` | Writing, creating, removing, moving or copying files and directories, writing/flushing handles, changing working directory |

Every throwing `IO` function raises an `IOError` on failure:

| Field | Meaning |
|---|---|
| `code` | the C `errno` value (a number) |
| `message` | the system's description, followed by `: path` when there is one |
| `path` | the path involved, or nil |

`String(e)` gives `message`, and `catch let e as IO.IOError` matches it.

Paths are strings or caller-supplied `Foundation.Path` values (via `.string`). Paths containing embedded NUL bytes are rejected. `IO` has no `Foundation` dependency.

## Async-first top-level helpers

These functions run cooperatively inside a `Task` (`async`/`await`), suspending only the calling task while I/O completes on the host's async driver (POSIX worker pool on native platforms, or a custom JS/Promise or deferred MEMFS driver on WebAssembly):

| Function | Result |
|---|---|
| `IO.readText(path) async throws` | reads the entire file as a string (`@effect(IORead)`) |
| `IO.writeText(path, text) async throws` | writes `text`, creating or replacing the file (`@effect(IOWrite)`) |
| `IO.appendText(path, text) async throws` | appends `text` to the file, creating it if needed (`@effect(IOWrite)`) |
| `IO.readBytes(path) async throws` | reads the entire file into a `Buffer` (`@effect(IORead)`) |
| `IO.writeBytes(path, data) async throws` | writes a `Buffer` or `String` to the file (`@effect(IOWrite)`) |
| `IO.readLines(path) async throws` | reads all lines of a file as `[String]` without trailing `\n` (`@effect(IORead)`) |
| `IO.copy(from, to:, chunkSize:) async throws` | streams bytes from any async/sync reader to any async/sync writer, returning total bytes copied (`@effect(IORead, IOWrite)`) |
| `IO.readAll(reader, chunkSize:) async throws` | drains any async/sync reader into a single string (`@effect(IORead)`) |
| `IO.withFile(path, mode:, body) async throws` | opens a `FileHandle` (default `mode: "r"`), passes it to `body`, and closes it on return or error |
| `IO.withFileForReading(path, body) async throws` | read-only scoped async file helper (`@effect(IORead)`) |
| `IO.withFileForWriting(path, body) async throws` | write-only scoped async file helper (`@effect(IOWrite)`) |
| `IO.withFileSync(path, mode:, body) throws` | synchronous scoped file helper that always closes the handle (default `mode: "r"`) |

## `FileManager`

`IO.FileManager.default` is the shared instance. Async methods suspend cooperatively inside a `Task`; sync methods run immediately.

| Method | Result |
|---|---|
| `fileExists(atPath)` | true if anything exists at the path (symbolic links followed) |
| `isDirectory(atPath)` | true if the path is a directory |
| `contents(atPath)` / `contentsAsync(atPath) async throws` | reads the file's bytes as a string (sync returns nil on failure; async throws `IOError`) |
| `createFile(atPath, contents)` / `createFileAsync(atPath, contents) async throws` | writes `contents` (default empty), replacing the file |
| `contentsOfDirectory(atPath) throws` / `contentsOfDirectoryAsync(atPath) async throws` | entry names without `.` and `..`, sorted |
| `createDirectory(atPath, withIntermediateDirectories) throws` / `createDirectoryAsync(...) async throws` | creates directory (and missing parents when the flag is true) |
| `removeItem(atPath) throws` / `removeItemAsync(atPath) async throws` | removes a file, symbolic link, or directory recursively (TOCTOU-safe, symlinks unlinked) |
| `moveItem(atPath, toPath) throws` / `moveItemAsync(atPath, toPath) async throws` | renames a file or directory |
| `copyItem(atPath, toPath) throws` / `copyItemAsync(atPath, toPath) async throws` | copies a file, symbolic link, or directory recursively; fails if target exists |
| `attributesOfItem(atPath) throws` / `attributesOfItemAsync(atPath) async throws` | table `{size, modificationDate, type}` (`"file"`, `"directory"`, `"symbolicLink"`, `"other"`) |
| `currentDirectoryPath()` | current working directory |
| `changeCurrentDirectoryPath(path)` | changes working directory; true on success |
| `temporaryDirectory()` | `$TMPDIR`, or `/tmp`, without a trailing `/` |

## `FileHandle`

A handle to an open file or stream. Offsets are 0-based. A handle is closed by `close()` / `closeAsync()` or when collected.

| Member | Result |
|---|---|
| `FileHandle.forReading(path)` / `openForReading(path) async throws` | opens for reading (`@effect(IORead)`) |
| `FileHandle.forWriting(path)` / `openForWriting(path) async throws` | creates or truncates for writing (`@effect(IOWrite)`) |
| `FileHandle.forUpdating(path)` / `openForUpdating(path) async throws` | opens existing file for reading and writing (`@effect(IORead, IOWrite)`) |
| `FileHandle.forAppending(path)` / `openForAppending(path) async throws` | creates if needed, opens for appending (`@effect(IOWrite)`) |
| `FileHandle.standardInput`, `.standardOutput`, `.standardError` | the process's standard streams |
| `h.read(upToCount)` / `h.readAsync(upToCount) async throws` | reads up to `n` bytes; nil at EOF (`@requires(n >= 0)`) |
| `h.readToEnd()` / `h.readToEndAsync() async throws` | reads remaining bytes (empty string at EOF) |
| `h.readLine()` / `h.readLineAsync() async throws` | reads next line without `\n`, or nil at EOF |
| `h.write(string) throws` / `h.writeAsync(string) async throws` | writes all bytes |
| `h.offset() throws` | current 0-based position (`@ensures(result >= 0)`) |
| `h.seek(toOffset) throws` | moves to 0-based offset (`@requires(offset >= 0)`) |
| `h.seekToEnd() throws` | seeks to end and returns file size (`@ensures(result >= 0)`) |
| `h.synchronize() throws` / `h.synchronizeAsync() async throws` | flushes buffered data |
| `h.close()` / `h.closeAsync() async throws` | closes handle; later calls throw `IOError` (`EBADF`) |

## Pure streams, buffers and binary cursors

These types are written in Tork over stdlib `Buffer` and work identically on native hosts and WebAssembly without making OS calls:

- **`IO.MemoryStream`** — readable, writable, seekable in-memory byte stream (`read`, `readAsync`, `readToEnd`, `readToEndAsync`, `readLine`, `readLineAsync`, `write`, `writeAsync`, `offset`, `seek`, `seekToEnd`, `toBuffer`, `toString`, `count`, `reset`, `close`).
- **`IO.BufferedReader`** — buffered reader wrapping any sync or async reader (`read`, `readAsync`, `readLine`, `readLineAsync`, `readUntil`, `readUntilAsync`, `readToEnd`, `readToEndAsync`, `peek`, `peekAsync`, `lines`).
- **`IO.BufferedWriter`** — buffered writer with automatic flush at capacity (`write`, `writeAsync`, `writeLine`, `writeLineAsync`, `flush`, `flushAsync`, `bufferedCount`, `close`, `closeAsync`).
- **`IO.BinaryReader`** / **`IO.BinaryWriter`** — endian-aware binary cursors over `Buffer` (`bigEndian: false` by default): `UInt8`, `Int8`, `UInt16`, `Int16`, `UInt32`, `Int32`, `Int64`, `Float32`, `Float64`, `Bytes`, `String`, `CString`, `seek`, `skip`, `position`, `remaining`, `toBuffer`, `toString`.
- **`IO.LimitReader`**, **`IO.TeeReader`**, **`IO.MultiWriter`** — composable sync and async stream combinators.

## Embedding and WebAssembly driver (`tork_io.h`)

A host opens `IO` with `tork_open_io(L)` and drives async completions alongside `tk_taskstep`:

```c
tork_io_poll(L, timeout_ms);   /* drains completed requests into tk_taskresume / tk_taskfail */
tork_io_pending(L);            /* number of in-flight async I/O operations */
```

On WebAssembly (or custom native engines with their own VFS/OPFS/Fetch/job system), install a `tork_IODriver` with `tork_io_setdriver(L, &driver)`. When a Tork task awaits an `IO` call, `driver.submit` receives a `tork_IORequest` with a unique `id`. When the host's Promise or job finishes, it calls one of `tork_io_complete_ok`, `tork_io_complete_bytes`, `tork_io_complete_handle`, `tork_io_complete_strings`, `tork_io_complete_stat`, or `tork_io_complete_error`, resuming the suspended task without blocking the event loop.

## Reference

Generated by `tork doc --module IO` from the documentation comments of `batteries/io/src/*.tork` and `batteries/io/io.tork`, then by `tork doc --definitions` from those of `batteries/io/types.tork`, its native parts ([tork doc](../toolchain/doc.md)); edit the comments there, not this section. `make test` compares it.

<!-- tork doc begin -->

### IO.BinaryReader

```swift
class BinaryReader
```

An endian-aware binary cursor for reading typed values from a `Buffer` or `String`.

Offsets are 0-based. Defaults to little-endian; pass `bigEndian: true` for big-endian.

```swift
import IO
let w = IO.BinaryWriter()
w.writeUInt16(0x1234)
let r = IO.BinaryReader(w.toBuffer())
print(r.readUInt16())   // 4660
```

### IO.BinaryReader.bigEndian

```swift
let bigEndian: Bool
```

Whether multi-byte reads decode as big-endian.

### IO.BinaryReader.init

```swift
init(_ buffer: Any, bigEndian: Bool = false)
```

Creates a reader over `buffer` (a `Buffer` or `String`).

**Parameters**

- `buffer`: The bytes to read.
- `bigEndian`: Read multi-byte values in big-endian order; false when omitted.

### IO.BinaryReader.count

```swift
@pure @bounded
```

Returns the total byte length of the underlying buffer.

**Returns:** The size in bytes.

### IO.BinaryReader.position

```swift
@pure @bounded
```

Returns the current 0-based read offset.

**Returns:** The byte offset.

### IO.BinaryReader.remaining

```swift
@pure @bounded
```

Returns the number of unread bytes remaining.

**Returns:** The remaining byte count.

### IO.BinaryReader.isAtEnd

```swift
@pure @bounded
```

Returns whether the cursor has reached the end of the buffer.

**Returns:** Whether no unread bytes remain.

### IO.BinaryReader.seek

```swift
@requires(offset >= 0)
```

Moves the cursor to a 0-based byte offset.

**Parameters**

- `offset`: The new offset, from 0 through `count()`.

**Throws:** An `IOError` when `offset` is out of range.

### IO.BinaryReader.skip

```swift
func skip(_ count: Double) throws
```

Advances the cursor by `count` bytes.

**Parameters**

- `count`: Bytes to skip (may be negative to rewind).

**Throws:** An `IOError` when the target offset is out of range.

### IO.BinaryReader.readUInt8

```swift
func readUInt8() throws -> Double
```

Reads an unsigned 8-bit integer and advances by 1 byte.

**Returns:** The byte value (0...255).
**Throws:** An `IOError` at end of stream.

### IO.BinaryReader.readInt8

```swift
func readInt8() throws -> Double
```

Reads a signed 8-bit integer and advances by 1 byte.

**Returns:** The signed value (-128...127).
**Throws:** An `IOError` at end of stream.

### IO.BinaryReader.readUInt16

```swift
func readUInt16() throws -> Double
```

Reads an unsigned 16-bit integer and advances by 2 bytes.

**Returns:** The value (0...65535).
**Throws:** An `IOError` when fewer than 2 bytes remain.

### IO.BinaryReader.readInt16

```swift
func readInt16() throws -> Double
```

Reads a signed 16-bit integer and advances by 2 bytes.

**Returns:** The signed value.
**Throws:** An `IOError` when fewer than 2 bytes remain.

### IO.BinaryReader.readUInt32

```swift
func readUInt32() throws -> Double
```

Reads an unsigned 32-bit integer and advances by 4 bytes.

**Returns:** The value.
**Throws:** An `IOError` when fewer than 4 bytes remain.

### IO.BinaryReader.readInt32

```swift
func readInt32() throws -> Double
```

Reads a signed 32-bit integer and advances by 4 bytes.

**Returns:** The signed value.
**Throws:** An `IOError` when fewer than 4 bytes remain.

### IO.BinaryReader.readInt64

```swift
func readInt64() throws -> Int
```

Reads a signed 64-bit integer as `Int` and advances by 8 bytes.

**Returns:** The 64-bit `Int` value.
**Throws:** An `IOError` when fewer than 8 bytes remain.

### IO.BinaryReader.readFloat32

```swift
func readFloat32() throws -> Double
```

Reads a 32-bit IEEE 754 float and advances by 4 bytes.

**Returns:** The floating-point value.
**Throws:** An `IOError` when fewer than 4 bytes remain.

### IO.BinaryReader.readFloat64

```swift
func readFloat64() throws -> Double
```

Reads a 64-bit IEEE 754 double and advances by 8 bytes.

**Returns:** The floating-point value.
**Throws:** An `IOError` when fewer than 8 bytes remain.

### IO.BinaryReader.readBytes

```swift
@requires(n >= 0)
```

Reads `n` bytes into a new `Buffer` and advances by `n`.

**Parameters**

- `n`: Number of bytes to read.

**Returns:** A `Buffer` holding the bytes.
**Throws:** An `IOError` when fewer than `n` bytes remain.

### IO.BinaryReader.readString

```swift
@requires(n >= 0)
```

Reads `n` bytes as a `String` and advances by `n`.

**Parameters**

- `n`: Number of bytes to read.

**Returns:** The string.
**Throws:** An `IOError` when fewer than `n` bytes remain.

### IO.BinaryReader.readCString

```swift
func readCString() throws -> String
```

Reads a NUL-terminated string and advances past the terminating zero byte.

**Returns:** The string without its trailing NUL byte.
**Throws:** An `IOError` when no NUL terminator exists before the end.

### IO.BinaryWriter

```swift
class BinaryWriter
```

An endian-aware growable binary writer backed by stdlib `Buffer`.

```swift
import IO
let w = IO.BinaryWriter(bigEndian: true)
w.writeUInt16(0x0102)
print(w.count())   // 2
```

### IO.BinaryWriter.bigEndian

```swift
let bigEndian: Bool
```

Whether multi-byte writes encode as big-endian.

### IO.BinaryWriter.init

```swift
init(initialCapacity: Double = 64, bigEndian: Bool = false)
```

Creates a writer with an initial byte capacity.

**Parameters**

- `initialCapacity`: Initial allocation in bytes; 64 when omitted.
- `bigEndian`: Write multi-byte values in big-endian order; false when omitted.

### IO.BinaryWriter.count

```swift
@pure @bounded
```

Returns the number of bytes written so far.

**Returns:** The byte count.

### IO.BinaryWriter.position

```swift
@pure @bounded
```

Returns the current 0-based write offset (equal to `count()`).

**Returns:** The byte offset.

### IO.BinaryWriter.reserve

```swift
@requires(more >= 0)
```

Ensures room for at least `more` additional bytes without reallocation.

**Parameters**

- `more`: Additional bytes to reserve.

### IO.BinaryWriter.reset

```swift
@nothrow @bounded
```

Resets the write position to 0, keeping the allocated buffer.

### IO.BinaryWriter.writeUInt8

```swift
func writeUInt8(_ v: Double)
```

Writes an unsigned 8-bit integer.

**Parameters**

- `v`: The byte value.

### IO.BinaryWriter.writeInt8

```swift
func writeInt8(_ v: Double)
```

Writes a signed 8-bit integer.

**Parameters**

- `v`: The signed value.

### IO.BinaryWriter.writeUInt16

```swift
func writeUInt16(_ v: Double)
```

Writes an unsigned 16-bit integer.

**Parameters**

- `v`: The value.

### IO.BinaryWriter.writeInt16

```swift
func writeInt16(_ v: Double)
```

Writes a signed 16-bit integer.

**Parameters**

- `v`: The value.

### IO.BinaryWriter.writeUInt32

```swift
func writeUInt32(_ v: Double)
```

Writes an unsigned 32-bit integer.

**Parameters**

- `v`: The value.

### IO.BinaryWriter.writeInt32

```swift
func writeInt32(_ v: Double)
```

Writes a signed 32-bit integer.

**Parameters**

- `v`: The value.

### IO.BinaryWriter.writeInt64

```swift
func writeInt64(_ v: Int)
```

Writes a signed 64-bit `Int`.

**Parameters**

- `v`: The 64-bit integer.

### IO.BinaryWriter.writeFloat32

```swift
func writeFloat32(_ v: Double)
```

Writes a 32-bit IEEE 754 float.

**Parameters**

- `v`: The value.

### IO.BinaryWriter.writeFloat64

```swift
func writeFloat64(_ v: Double)
```

Writes a 64-bit IEEE 754 double.

**Parameters**

- `v`: The value.

### IO.BinaryWriter.writeBytes

```swift
func writeBytes(_ data: Any)
```

Appends raw bytes from a `Buffer` or `String`.

**Parameters**

- `data`: A `Buffer` or `String`.

### IO.BinaryWriter.writeString

```swift
func writeString(_ s: String)
```

Appends every byte of `s` without a terminator.

**Parameters**

- `s`: The string bytes.

### IO.BinaryWriter.writeCString

```swift
func writeCString(_ s: String)
```

Appends `s` followed by a NUL (`0`) byte.

**Parameters**

- `s`: The string bytes.

### IO.BinaryWriter.toBuffer

```swift
@bounded
```

Returns a freshly sized `Buffer` containing the written bytes.

**Returns:** The `Buffer`.

### IO.BinaryWriter.toString

```swift
@pure @bounded
```

Returns the written bytes as a `String`.

**Returns:** The string.

### IO.MemoryStream

```swift
class MemoryStream
```

A readable, writable, seekable in-memory byte stream backed by stdlib `Buffer`.

Supports both synchronous and `async` reader/writer methods, making it ideal
for testing, WebAssembly, and in-memory pipelines.

```swift
import IO
let ms = IO.MemoryStream("hello\nworld")
print(try ms.readLine(), try ms.readToEnd())   // hello world
```

### IO.MemoryStream.init

```swift
init(_ initial: Any? = nil)
```

Creates a memory stream, optionally pre-populated with a `String` or `Buffer`.

**Parameters**

- `initial`: Initial bytes (`String`, `Buffer`, or nil).

### IO.MemoryStream.count

```swift
@pure @bounded
```

Returns the total number of bytes stored in the stream.

**Returns:** The byte count.

### IO.MemoryStream.offset

```swift
func offset() throws -> Double
```

Returns the current 0-based read/write position.

**Returns:** The byte offset.
**Throws:** An `IOError` (`EBADF`) if closed.

### IO.MemoryStream.seek

```swift
@requires(offset >= 0)
```

Moves the cursor to a 0-based offset.

**Parameters**

- `offset`: The new offset (>= 0).

**Throws:** An `IOError` if closed or negative.

### IO.MemoryStream.seekToEnd

```swift
@discardableResult
```

Moves the cursor to the end of the stream and returns its size.

**Returns:** The stream size in bytes.
**Throws:** An `IOError` if closed.

### IO.MemoryStream.read

```swift
@requires(n >= 0)
```

Reads at most `upToCount` bytes, or returns nil at end of stream.

**Parameters**

- `n`: Maximum bytes to read.

**Returns:** The bytes, or nil at EOF.
**Throws:** An `IOError` if closed or `n < 0`.

### IO.MemoryStream.readAsync

```swift
@requires(n >= 0)
```

Asynchronously reads at most `upToCount` bytes, or returns nil at end of stream.

**Parameters**

- `n`: Maximum bytes to read.

**Returns:** The bytes, or nil at EOF.
**Throws:** An `IOError` if closed or `n < 0`.

### IO.MemoryStream.readToEnd

```swift
func readToEnd() throws -> String
```

Reads all remaining bytes from the current position to the end.

**Returns:** The remaining bytes (empty string at EOF).
**Throws:** An `IOError` if closed.

### IO.MemoryStream.readToEndAsync

```swift
async func readToEndAsync() throws -> String
```

Asynchronously reads all remaining bytes to the end.

**Returns:** The remaining bytes.
**Throws:** An `IOError` if closed.

### IO.MemoryStream.readLine

```swift
func readLine() throws -> String?
```

Reads the next line without its trailing `\n`, or returns nil at EOF.

**Returns:** The line, or nil at EOF.
**Throws:** An `IOError` if closed.

### IO.MemoryStream.readLineAsync

```swift
async func readLineAsync() throws -> String?
```

Asynchronously reads the next line without its trailing `\n`, or returns nil at EOF.

**Returns:** The line, or nil at EOF.
**Throws:** An `IOError` if closed.

### IO.MemoryStream.write

```swift
func write(_ data: Any) throws
```

Writes a `String` or `Buffer` at the current cursor position.

**Parameters**

- `data`: The bytes to write.

**Throws:** An `IOError` if closed.

### IO.MemoryStream.writeAsync

```swift
async func writeAsync(_ data: Any) throws
```

Asynchronously writes a `String` or `Buffer` at the current cursor position.

**Parameters**

- `data`: The bytes to write.

**Throws:** An `IOError` if closed.

### IO.MemoryStream.synchronize

```swift
func synchronize() throws
```

Flushes the stream (no-op for in-memory streams).

**Throws:** An `IOError` if closed.

### IO.MemoryStream.synchronizeAsync

```swift
async func synchronizeAsync() throws
```

Asynchronously flushes the stream (no-op for in-memory streams).

**Throws:** An `IOError` if closed.

### IO.MemoryStream.toBuffer

```swift
@bounded
```

Returns a copy of the entire stream contents as a `Buffer`.

**Returns:** The `Buffer`.

### IO.MemoryStream.toString

```swift
@pure @bounded
```

Returns the entire stream contents as a `String`.

**Returns:** The string.

### IO.MemoryStream.reset

```swift
@nothrow @bounded
```

Clears all stored bytes and resets the cursor to 0.

### IO.MemoryStream.close

```swift
@nothrow @bounded
```

Closes the stream; subsequent I/O operations throw `IOError` (`EBADF`).

### IO.MemoryStream.closeAsync

```swift
@nothrow @bounded
```

Asynchronously closes the stream.

### IO.BufferedReader

```swift
class BufferedReader
```

A buffered reader wrapping any sync or async reader with configurable chunk size.

```swift
import IO
let br = IO.BufferedReader(IO.MemoryStream("a\nb\nc"), bufferSize: 4)
print(try br.readLine(), try br.readLine())   // a b
```

### IO.BufferedReader.init

```swift
init(_ source: Any, bufferSize: Double = 8192)
```

Wraps `source` (any `FileHandle`, `MemoryStream`, or custom reader).

**Parameters**

- `source`: The underlying reader.
- `bufferSize`: Chunk size in bytes for refill reads; 8192 when omitted.

### IO.BufferedReader.read

```swift
@requires(n >= 0)
```

Reads up to `upToCount` bytes from the buffer, refilling when empty.

**Parameters**

- `n`: Maximum bytes to return.

**Returns:** The bytes, or nil at EOF.
**Throws:** An error from the underlying reader.

### IO.BufferedReader.readAsync

```swift
@requires(n >= 0)
```

Asynchronously reads up to `upToCount` bytes, refilling cooperatively.

**Parameters**

- `n`: Maximum bytes to return.

**Returns:** The bytes, or nil at EOF.
**Throws:** An error from the underlying reader.

### IO.BufferedReader.peek

```swift
@requires(n >= 0)
```

Peeks up to `count` buffered bytes without consuming them.

**Parameters**

- `n`: Maximum bytes to inspect.

**Returns:** The bytes, or nil at EOF.
**Throws:** An error from the underlying reader.

### IO.BufferedReader.peekAsync

```swift
@requires(n >= 0)
```

Asynchronously peeks up to `count` buffered bytes without consuming them.

**Parameters**

- `n`: Maximum bytes to inspect.

**Returns:** The bytes, or nil at EOF.
**Throws:** An error from the underlying reader.

### IO.BufferedReader.readUntil

```swift
func readUntil(_ delimiter: String) throws -> String?
```

Reads up to (and excluding) the first occurrence of `delimiter`, consuming the delimiter.

**Parameters**

- `delimiter`: Non-empty delimiter string.

**Returns:** The text before `delimiter`, remaining text at EOF, or nil when already at EOF.
**Throws:** An error from the underlying reader.

### IO.BufferedReader.readUntilAsync

```swift
async func readUntilAsync(_ delimiter: String) throws -> String?
```

Asynchronously reads up to (and excluding) `delimiter`, consuming the delimiter.

**Parameters**

- `delimiter`: Non-empty delimiter string.

**Returns:** The text before `delimiter`, remaining text at EOF, or nil at EOF.
**Throws:** An error from the underlying reader.

### IO.BufferedReader.readLine

```swift
func readLine() throws -> String?
```

Reads the next line without its trailing `\n`, or returns nil at EOF.

**Returns:** The line, or nil at EOF.
**Throws:** An error from the underlying reader.

### IO.BufferedReader.readLineAsync

```swift
async func readLineAsync() throws -> String?
```

Asynchronously reads the next line without its trailing `\n`, or returns nil at EOF.

**Returns:** The line, or nil at EOF.
**Throws:** An error from the underlying reader.

### IO.BufferedReader.readToEnd

```swift
func readToEnd() throws -> String
```

Reads all remaining bytes to EOF.

**Returns:** The remaining bytes.
**Throws:** An error from the underlying reader.

### IO.BufferedReader.readToEndAsync

```swift
async func readToEndAsync() throws -> String
```

Asynchronously reads all remaining bytes to EOF.

**Returns:** The remaining bytes.
**Throws:** An error from the underlying reader.

### IO.BufferedReader.lines

```swift
func lines() -> () -> String?
```

Returns a line iterator usable with `for line in reader.lines()`.

**Returns:** An iterator function yielding each line until EOF.

### IO.BufferedWriter

```swift
class BufferedWriter
```

A buffered writer that batches writes and flushes automatically at capacity.

```swift
import IO
let ms = IO.MemoryStream()
let bw = IO.BufferedWriter(ms, capacity: 16)
try bw.writeLine("hi")
try bw.flush()
print(ms.toString() == "hi\n")   // true
```

### IO.BufferedWriter.init

```swift
init(_ sink: Any, capacity: Double = 8192)
```

Wraps `sink` (any `FileHandle`, `MemoryStream`, or custom writer).

**Parameters**

- `sink`: The underlying writer.
- `capacity`: Auto-flush threshold in bytes; 8192 when omitted.

### IO.BufferedWriter.bufferedCount

```swift
@pure @bounded
```

Returns the number of bytes currently buffered and not yet flushed.

**Returns:** Buffered byte count.

### IO.BufferedWriter.write

```swift
func write(_ s: String) throws
```

Buffers `s`, flushing synchronously when the buffer reaches capacity.

**Parameters**

- `s`: The bytes to write.

**Throws:** An error from the underlying writer on flush.

### IO.BufferedWriter.writeAsync

```swift
async func writeAsync(_ s: String) throws
```

Buffers `s`, flushing asynchronously when the buffer reaches capacity.

**Parameters**

- `s`: The bytes to write.

**Throws:** An error from the underlying writer on flush.

### IO.BufferedWriter.writeLine

```swift
func writeLine(_ s: String) throws
```

Buffers `s` followed by `\n`.

**Parameters**

- `s`: The line text.

**Throws:** An error from the underlying writer on flush.

### IO.BufferedWriter.writeLineAsync

```swift
async func writeLineAsync(_ s: String) throws
```

Asynchronously buffers `s` followed by `\n`.

**Parameters**

- `s`: The line text.

**Throws:** An error from the underlying writer on flush.

### IO.BufferedWriter.flush

```swift
func flush() throws
```

Flushes all buffered bytes synchronously to the underlying writer.

**Throws:** An error from the underlying writer.

### IO.BufferedWriter.flushAsync

```swift
async func flushAsync() throws
```

Flushes all buffered bytes asynchronously to the underlying writer.

**Throws:** An error from the underlying writer.

### IO.BufferedWriter.close

```swift
func close() throws
```

Flushes remaining buffered bytes and closes the underlying writer if it has `close()`.

**Throws:** An error from flushing or closing.

### IO.BufferedWriter.closeAsync

```swift
async func closeAsync() throws
```

Flushes remaining buffered bytes asynchronously and closes the underlying writer.

**Throws:** An error from flushing or closing.

### IO.LimitReader

```swift
class LimitReader
```

A reader wrapper that stops at EOF after reading at most `limit` bytes.

```swift
import IO
let lr = IO.LimitReader(IO.MemoryStream("abcdef"), limit: 3)
print(try lr.read(upToCount: 10), lr.remaining())   // abc 0
```

### IO.LimitReader.init

```swift
@requires(limit >= 0)
```

Creates a limited reader over `source`.

**Parameters**

- `source`: The underlying reader.
- `limit`: Maximum total bytes allowed to be read.

### IO.LimitReader.remaining

```swift
@pure @bounded
```

Returns the number of bytes still allowed before EOF.

**Returns:** Remaining byte budget.

### IO.LimitReader.read

```swift
@requires(n >= 0)
```

Reads up to `min(upToCount, remaining())` bytes, or nil once the limit is reached.

**Parameters**

- `n`: Maximum bytes requested.

**Returns:** The bytes, or nil at limit/EOF.
**Throws:** An error from the underlying reader.

### IO.LimitReader.readAsync

```swift
@requires(n >= 0)
```

Asynchronously reads up to `min(upToCount, remaining())` bytes, or nil once the limit is reached.

**Parameters**

- `n`: Maximum bytes requested.

**Returns:** The bytes, or nil at limit/EOF.
**Throws:** An error from the underlying reader.

### IO.TeeReader

```swift
class TeeReader
```

A reader wrapper that mirrors every chunk read from `source` into a `writer`.

```swift
import IO
let log = IO.MemoryStream()
let tee = IO.TeeReader(IO.MemoryStream("data"), to: log)
print(try tee.read(upToCount: 4), log.toString())   // data data
```

### IO.TeeReader.init

```swift
init(_ source: Any, to: Any)
```

Creates a tee reader mirroring reads from `source` to `to`.

**Parameters**

- `source`: The underlying reader.
- `to`: The writer receiving every read chunk.

### IO.TeeReader.read

```swift
@requires(n >= 0)
```

Reads from `source` and writes the chunk to the mirror writer.

**Parameters**

- `n`: Maximum bytes to read.

**Returns:** The bytes, or nil at EOF.
**Throws:** An error from reading or writing.

### IO.TeeReader.readAsync

```swift
@requires(n >= 0)
```

Asynchronously reads from `source` and mirrors the chunk to the writer.

**Parameters**

- `n`: Maximum bytes to read.

**Returns:** The bytes, or nil at EOF.
**Throws:** An error from reading or writing.

### IO.MultiWriter

```swift
class MultiWriter
```

A writer that duplicates every write to all configured target writers.

```swift
import IO
let a = IO.MemoryStream(), b = IO.MemoryStream()
let mw = IO.MultiWriter([a, b])
try mw.write("ok")
print(a.toString(), b.toString())   // ok ok
```

### IO.MultiWriter.init

```swift
init(_ writers: [Any])
```

Creates a fan-out writer targeting every writer in `writers`.

**Parameters**

- `writers`: Array of target writers.

### IO.MultiWriter.write

```swift
func write(_ s: String) throws
```

Writes `s` synchronously to each target writer in order.

**Parameters**

- `s`: The bytes to write.

**Throws:** The first error raised by a target writer.

### IO.MultiWriter.writeAsync

```swift
async func writeAsync(_ s: String) throws
```

Writes `s` asynchronously to each target writer in order.

**Parameters**

- `s`: The bytes to write.

**Throws:** The first error raised by a target writer.

### IO.MultiWriter.flush

```swift
func flush() throws
```

Flushes every target writer that exposes `flush()` or `synchronize()`.

**Throws:** The first error raised while flushing.

### IO.MultiWriter.flushAsync

```swift
async func flushAsync() throws
```

Asynchronously flushes every target writer.

**Throws:** The first error raised while flushing.

### Reader.read

```swift
@effect(IORead)
```

Reads at most `n` bytes, or returns nil at EOF.

**Parameters**

- `n`: Maximum bytes to read.

**Returns:** The bytes, or nil at EOF.
**Throws:** An `IOError` on failure.

### AsyncReader.readAsync

```swift
@effect(IORead)
```

Asynchronously reads at most `n` bytes, or returns nil at EOF.

**Parameters**

- `n`: Maximum bytes to read.

**Returns:** The bytes, or nil at EOF.
**Throws:** An `IOError` on failure.

### Writer.write

```swift
@effect(IOWrite)
```

Writes every byte of `s`.

**Parameters**

- `s`: The bytes to write.

**Throws:** An `IOError` on failure.

### AsyncWriter.writeAsync

```swift
@effect(IOWrite)
```

Asynchronously writes every byte of `s`.

**Parameters**

- `s`: The bytes to write.

**Throws:** An `IOError` on failure.

### FileManager.fileExists

```swift
@effect(IORead)
```

Returns whether anything exists at a path, following symbolic links.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.

**Returns:** Whether it exists.

```swift
import IO
print(IO.FileManager.default.fileExists(atPath: "/"))   // true
```

### FileManager.isDirectory

```swift
@effect(IORead)
```

Returns whether a path is a directory.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.

**Returns:** Whether it is a directory.

```swift
import IO
print(IO.FileManager.default.isDirectory(atPath: "/"))   // true
```

### FileManager.contents

```swift
@effect(IORead)
```

Returns a file's bytes as a string.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.

**Returns:** The contents, or nil when the file cannot be read.

```swift
import IO
print(IO.FileManager.default.contents(atPath: "/no/such/file"))   // nil
```

### FileManager.contentsAsync

```swift
@effect(IORead)
```

Asynchronously reads a file's bytes as a string.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.

**Returns:** The file's bytes.
**Throws:** An `IOError` when the file cannot be read.

### FileManager.createFile

```swift
@discardableResult
```

Writes a file synchronously, replacing it.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.
- `contents`: The bytes; empty when omitted.

**Returns:** Whether it succeeded.

```swift
import IO
let dir = IO.FileManager.default.temporaryDirectory()
let p = dir .. "/tork-io-doc-example.txt"
let fm = IO.FileManager.default
print(fm.createFile(atPath: p, contents: "hi"), fm.contents(atPath: p))   // true hi
try fm.removeItem(atPath: p)
```

### FileManager.createFileAsync

```swift
@effect(IOWrite)
```

Asynchronously writes a file, replacing it (or appending when `append` is true).

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.
- `contents`: The bytes; empty when omitted.
- `append`: Append instead of truncating when true; false when omitted.

**Throws:** An `IOError` on failure.

### FileManager.contentsOfDirectory

```swift
@effect(IORead)
```

Returns the names of a directory's entries, without `.` and `..`, sorted.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.

**Returns:** The names.
**Throws:** An `IOError` when the directory cannot be read.

```swift
import IO
print(type(of: try IO.FileManager.default.contentsOfDirectory(atPath: "/")))   // table
```

### FileManager.contentsOfDirectoryAsync

```swift
@effect(IORead)
```

Asynchronously returns the sorted names of a directory's entries, without `.` and `..`.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.

**Returns:** The names.
**Throws:** An `IOError` when the directory cannot be read.

### FileManager.createDirectory

```swift
@effect(IOWrite)
```

Creates a directory synchronously.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.
- `withIntermediateDirectories`: Also create missing parents, and do not fail when it exists; false when omitted.

**Throws:** An `IOError` on failure.

```swift
import IO
let dir = IO.FileManager.default.temporaryDirectory()
let p = dir .. "/tork-io-doc-dir/a/b"
let fm = IO.FileManager.default
try fm.createDirectory(atPath: p, withIntermediateDirectories: true)
print(fm.isDirectory(atPath: p))   // true
try fm.removeItem(atPath: dir .. "/tork-io-doc-dir")
```

### FileManager.createDirectoryAsync

```swift
@effect(IOWrite)
```

Asynchronously creates a directory.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.
- `withIntermediateDirectories`: Also create missing parents; false when omitted.

**Throws:** An `IOError` on failure.

### FileManager.removeItem

```swift
@effect(IOWrite)
```

Removes a file, symbolic link, or directory and everything in it.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.

**Throws:** An `IOError` on failure.

```swift
import IO
let dir = IO.FileManager.default.temporaryDirectory()
let p = dir .. "/tork-io-doc-remove.txt"
let fm = IO.FileManager.default
let _ = fm.createFile(atPath: p)
try fm.removeItem(atPath: p)
print(fm.fileExists(atPath: p))   // false
```

### FileManager.removeItemAsync

```swift
@effect(IOWrite)
```

Asynchronously removes a file, symbolic link, or directory tree.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.

**Throws:** An `IOError` on failure.

### FileManager.moveItem

```swift
@effect(IOWrite)
```

Renames a file or directory synchronously.

**Parameters**

- `path`: The current path.
- `toPath`: The new path.

**Throws:** An `IOError` on failure.

```swift
import IO
let dir = IO.FileManager.default.temporaryDirectory()
let fm = IO.FileManager.default
let _ = fm.createFile(atPath: dir .. "/tork-io-doc-a.txt")
try fm.moveItem(atPath: dir .. "/tork-io-doc-a.txt", toPath: dir .. "/tork-io-doc-b.txt")
print(fm.fileExists(atPath: dir .. "/tork-io-doc-b.txt"))   // true
try fm.removeItem(atPath: dir .. "/tork-io-doc-b.txt")
```

### FileManager.moveItemAsync

```swift
@effect(IOWrite)
```

Asynchronously renames a file or directory.

**Parameters**

- `path`: The current path.
- `toPath`: The new path.

**Throws:** An `IOError` on failure.

### FileManager.copyItem

```swift
@effect(IORead, IOWrite)
```

Copies a file, symbolic link, or directory recursively.

**Parameters**

- `path`: The source.
- `toPath`: The target, which must not exist.

**Throws:** An `IOError` on failure, or when the target exists.

```swift
import IO
let dir = IO.FileManager.default.temporaryDirectory()
let fm = IO.FileManager.default
let _ = fm.createFile(atPath: dir .. "/tork-io-doc-c.txt", contents: "x")
try fm.copyItem(atPath: dir .. "/tork-io-doc-c.txt", toPath: dir .. "/tork-io-doc-d.txt")
print(fm.contents(atPath: dir .. "/tork-io-doc-d.txt"))   // x
try fm.removeItem(atPath: dir .. "/tork-io-doc-c.txt")
try fm.removeItem(atPath: dir .. "/tork-io-doc-d.txt")
```

### FileManager.copyItemAsync

```swift
@effect(IORead, IOWrite)
```

Asynchronously copies a file, symbolic link, or directory recursively.

**Parameters**

- `path`: The source.
- `toPath`: The target, which must not exist.

**Throws:** An `IOError` on failure, or when the target exists.

### FileManager.attributesOfItem

```swift
@effect(IORead)
```

Returns a path's size, modification date and type.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.

**Returns:** A table `[size, modificationDate, type]`: bytes, seconds since 1970, and `"file"`, `"directory"`, `"symbolicLink"` or `"other"`.
**Throws:** An `IOError` when the path cannot be read.

```swift
import IO
print((try IO.FileManager.default.attributesOfItem(atPath: "/")).type)   // directory
```

### FileManager.attributesOfItemAsync

```swift
@effect(IORead)
```

Asynchronously returns a path's size, modification date and type.

**Parameters**

- `path`: A string or a caller-supplied `Foundation.Path`.

**Returns:** A table `[size, modificationDate, type]`.
**Throws:** An `IOError` when the path cannot be read.

### FileManager.currentDirectoryPath

```swift
@effect(IORead)
```

Returns the working directory.

**Returns:** The path.

```swift
import IO
print(type(of: IO.FileManager.default.currentDirectoryPath()))   // string
```

### FileManager.changeCurrentDirectoryPath

```swift
@discardableResult
```

Changes the working directory.

**Parameters**

- `path`: The new working directory.

**Returns:** Whether it succeeded.

```swift
import IO
let fm = IO.FileManager.default
let here = fm.currentDirectoryPath()
print(fm.changeCurrentDirectoryPath("/"), fm.currentDirectoryPath())   // true /
let _ = fm.changeCurrentDirectoryPath(here)
```

### FileManager.temporaryDirectory

```swift
@effect(IORead)
```

Returns the directory for temporary files: `$TMPDIR`, or `/tmp`, without a trailing `/`.

**Returns:** The path.

```swift
import IO
print(IO.FileManager.default.temporaryDirectory().substring(from: -1) == "/")   // false
```

### FileHandle.read

```swift
@effect(IORead)
```

Reads at most a number of bytes synchronously, written `h.read(upToCount: n)`.

**Parameters**

- `n`: The most bytes to read.

**Returns:** The bytes, or nil at the end of the file.
**Throws:** An `IOError` on failure.

```swift
import IO
let h = try IO.FileHandle.forReading("/etc/hosts")
print(#(try h.read(upToCount: 1)))   // 1
h.close()
```

### FileHandle.readAsync

```swift
@effect(IORead)
```

Asynchronously reads at most `n` bytes, written `await h.readAsync(upToCount: n)`.

**Parameters**

- `n`: The most bytes to read.

**Returns:** The bytes, or nil at end of file.
**Throws:** An `IOError` on failure.

### FileHandle.readToEnd

```swift
@effect(IORead)
```

Reads the rest of the file synchronously.

**Returns:** The bytes; empty at the end of the file.
**Throws:** An `IOError` on failure.

```swift
import IO
let h = try IO.FileHandle.forReading("/etc/hosts")
let _ = try h.readToEnd()
print(try h.readToEnd())   //
h.close()
```

### FileHandle.readToEndAsync

```swift
@effect(IORead)
```

Asynchronously reads the rest of the file.

**Returns:** The bytes; empty at the end of the file.
**Throws:** An `IOError` on failure.

### FileHandle.readLine

```swift
@effect(IORead)
```

Reads the next line synchronously.

**Returns:** The line without its `\n`, or nil at the end of the file.
**Throws:** An `IOError` on failure.

```swift
import IO
let h = try IO.FileHandle.forReading("/etc/hosts")
print(type(of: try h.readLine()))   // string
h.close()
```

### FileHandle.readLineAsync

```swift
@effect(IORead)
```

Asynchronously reads the next line without its trailing `\n`, or returns nil at EOF.

**Returns:** The line, or nil at EOF.
**Throws:** An `IOError` on failure.

### FileHandle.write

```swift
@effect(IOWrite)
```

Writes every byte of a string synchronously.

**Parameters**

- `s`: The bytes.

**Throws:** An `IOError` on failure.

```swift
import IO
let p = IO.FileManager.default.temporaryDirectory() .. "/tork-io-doc-write.txt"
let h = try IO.FileHandle.forWriting(p)
try h.write("hi")
h.close()
print(IO.FileManager.default.contents(atPath: p))   // hi
try IO.FileManager.default.removeItem(atPath: p)
```

### FileHandle.writeAsync

```swift
@effect(IOWrite)
```

Asynchronously writes every byte of a string.

**Parameters**

- `s`: The bytes.

**Throws:** An `IOError` on failure.

### FileHandle.offset

```swift
@effect(IORead)
```

Returns the current 0-based position.

**Returns:** The position.
**Throws:** An `IOError` on failure.

```swift
import IO
let h = try IO.FileHandle.forReading("/etc/hosts")
print(try h.offset())   // 0
h.close()
```

### FileHandle.seek

```swift
@effect(IORead)
```

Moves to a 0-based position, written `h.seek(toOffset: n)`.

**Parameters**

- `offset`: The position, from 0.

**Throws:** An `IOError` on failure.

```swift
import IO
let h = try IO.FileHandle.forReading("/etc/hosts")
try h.seek(toOffset: 2)
print(try h.offset())   // 2
h.close()
```

### FileHandle.seekToEnd

```swift
@discardableResult
```

Moves to the end of the file.

**Returns:** The position, the file's size.
**Throws:** An `IOError` on failure.

```swift
import IO
let h = try IO.FileHandle.forReading("/etc/hosts")
print((try h.seekToEnd()) > 0)   // true
h.close()
```

### FileHandle.synchronize

```swift
@effect(IOWrite)
```

Flushes buffered data synchronously to the file.

**Throws:** An `IOError` on failure.

```swift
import IO
try IO.FileHandle.standardOutput.synchronize()
print("flushed")   // flushed
```

### FileHandle.synchronizeAsync

```swift
@effect(IOWrite)
```

Asynchronously flushes buffered data to the file.

**Throws:** An `IOError` on failure.

### FileHandle.close

```swift
func close()
```

Closes the handle synchronously; later calls on it throw an `IOError` (`EBADF`).

```swift
import IO
let h = try IO.FileHandle.forReading("/etc/hosts")
h.close()
print(pcall({ h.readLine() }))   // false Bad file descriptor
```

### FileHandle.closeAsync

```swift
@effect(IORead)
```

Asynchronously closes the handle.

**Throws:** An `IOError` on failure.

### FileHandle.standardInput

```swift
standardInput: FileHandle
```

Standard input handle.

### FileHandle.standardOutput

```swift
standardOutput: FileHandle
```

Standard output handle.

### FileHandle.standardError

```swift
standardError: FileHandle
```

Standard error handle.

### FileHandle.forReading

```swift
@effect(IORead) forReading: (Any, Any) throws -> FileHandle
```

Opens a file synchronously for reading.

**Parameters**

- `path`: A string or a `Path`.

**Returns:** The open handle.
**Throws:** An `IOError` on failure.

```swift
import IO
let h = try IO.FileHandle.forReading("/etc/hosts")
print(typeName(of: h))   // FileHandle
h.close()
```

### FileHandle.forWriting

```swift
@effect(IOWrite) forWriting: (Any, Any) throws -> FileHandle
```

Creates or truncates a file synchronously, and opens it for writing.

**Parameters**

- `path`: A string or a `Path`.

**Returns:** The open handle.
**Throws:** An `IOError` on failure.

### FileHandle.forUpdating

```swift
@effect(IORead, IOWrite) forUpdating: (Any, Any) throws -> FileHandle
```

Opens an existing file synchronously for reading and writing.

**Parameters**

- `path`: A string or a `Path`.

**Returns:** The open handle.
**Throws:** An `IOError` on failure.

### FileHandle.forAppending

```swift
@effect(IOWrite) forAppending: (Any, Any) throws -> FileHandle
```

Creates a file if needed, and opens it synchronously for writing at the end.

**Parameters**

- `path`: A string or a `Path`.

**Returns:** The open handle.
**Throws:** An `IOError` on failure.

### FileHandle.openForReading

```swift
@effect(IORead) openForReading: (Any, Any) async throws -> FileHandle
```

Opens a file asynchronously for reading.

**Parameters**

- `path`: A string or a `Path`.

**Returns:** The open handle.
**Throws:** An `IOError` on failure.

### FileHandle.openForWriting

```swift
@effect(IOWrite) openForWriting: (Any, Any) async throws -> FileHandle
```

Creates or truncates a file asynchronously, and opens it for writing.

**Parameters**

- `path`: A string or a `Path`.

**Returns:** The open handle.
**Throws:** An `IOError` on failure.

### FileHandle.openForUpdating

```swift
@effect(IORead, IOWrite) openForUpdating: (Any, Any) async throws -> FileHandle
```

Opens an existing file asynchronously for reading and writing.

**Parameters**

- `path`: A string or a `Path`.

**Returns:** The open handle.
**Throws:** An `IOError` on failure.

### FileHandle.openForAppending

```swift
@effect(IOWrite) openForAppending: (Any, Any) async throws -> FileHandle
```

Creates a file if needed, and opens it asynchronously for appending.

**Parameters**

- `path`: A string or a `Path`.

**Returns:** The open handle.
**Throws:** An `IOError` on failure.

<!-- tork doc end -->
