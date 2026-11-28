# Module C: Memory Acquisition (`dai_acquisition`)

Reads bytes and typed values from another process through a borrowed handle.
Every read is validated: arguments are checked before any system call, partial
reads are found to page precision, and failures map to explicit error codes.
Statistics are kept for every call.

## Dependencies

| Dependency | Kind | Notes |
|---|---|---|
| `dai_common` | header-only | `Result<T>`, `Error`; adds `MemoryInaccessible`, `PartialRead`, `ValidationFailed` |
| `dai_common_win32` | header-only, private | Win32 error-message helpers shared with Modules A and B |
| `kernel32.lib` | Windows SDK | `ReadProcessMemory`, `GetExitCodeProcess`, `GetSystemInfo`; linked by default |
| `dai_test_support` | tests only | `TestTargetLayout.h` (expected values), `TestHarness.h` |

**No dependency on Modules A or B.** `MemoryReader` takes a `NativeHandle`
(`void*`), for example `ProcessConnection::nativeHandle()` from a connection
opened with `ProcessAccess::Inspect`.

## Public headers (`include/dai/acquisition/`)

| Header | Contents |
|---|---|
| `AcquisitionTypes.h` | `Address`, `ReaderConfig`, `ByteRange`, `PartialReadResult`, `AcquisitionStatistics` |
| `MemoryReader.h` | `MemoryReader` |

## API summary

```cpp
MemoryReader reader{processHandle};                    // borrowed; must outlive the reader
reader.configure({/*maxReadSize*/ 1 << 20, /*chunkSize*/ 4096});

Result<void>                      readInto(Address, void* destination, size_t);  // strict
Result<std::vector<uint8_t>>      readBytes(Address, size_t);                    // strict
Result<PartialReadResult>         readBytesAllowPartial(Address, size_t);        // lenient
Result<T>                         read<T>(Address);              // integer, float, enum (not bool)
Result<std::vector<T>>            readArray<T>(Address, size_t count);
Result<T>                         readValidated<T>(Address, predicate, "description");
Result<T>                         readFinite<T>(Address);        // rejects NaN / infinity

const AcquisitionStatistics&      statistics();   void resetStatistics();
const std::optional<Error>&       lastError();
```

**Strict reads** succeed only when every byte was read. **Lenient** reads
return any partly readable range together with its unreadable byte ranges;
unreadable bytes are zero-filled.

| Error code | When |
|---|---|
| `InvalidArgument` | Null or pseudo handle; size 0; null destination; array count 0; config value 0 |
| `LimitExceeded` | Size above `maxReadSize`. Rejected before any allocation or system call |
| `InvalidAddress` | Range starts or ends outside the user-mode address space |
| `AccessDenied` | Handle lacks `PROCESS_VM_READ` |
| `ProcessTerminated` | Target has exited |
| `MemoryInaccessible` | No byte readable (free, reserved, no-access or guard pages) |
| `PartialRead` | Strict read, only some bytes readable. The message gives the byte count and the first unreadable address |
| `ValidationFailed` | Value read completely but rejected by `readValidated` / `readFinite` |

**Statistics.** Every call counts once in `readsAttempted` and in exactly one
of these:
- `readsComplete`
- `readsPartial`
- `readsFailed`

`validationFailures` counts complete reads that a check then rejected. The
statistics also track `bytesRequested`, `bytesRead`, `systemCalls` (including
page-by-page retries) and `totalReadTime`.

| Shared-interface role | Module C |
|---|---|
| Initialization | `MemoryReader{handle}` |
| Configuration | `configure(ReaderConfig)` |
| Execution | the `read*` functions |
| Status | `statistics()` |
| Error reporting | `Result<T>` + `lastError()` (most recent failure; only `resetStatistics()` clears it) |
| Cleanup | none needed (owns no resources); `resetStatistics()` |

**Acquisition intervals** are not part of this module. Periodic reads, worker
threads and timestamps belong to Module E (Acquisition Scheduling), which will
call `MemoryReader`.

## Windows-specific behavior (verified by the tests)

- **`ReadProcessMemory` is all-or-nothing per call.** It fails with error 299
  (`ERROR_PARTIAL_COPY`) even when part of the range is readable. When a chunk
  fails, the reader retries it one page at a time to find exactly which bytes
  are readable.
- **Guard pages are not disturbed.** Reading a `PAGE_GUARD` page fails with
  error 299 and leaves the guard flag set; the target's own `VirtualQuery`
  confirms this. Reads never change target memory or protections.
- **After the target exits**, reads fail. The reader checks
  `GetExitCodeProcess` and reports `ProcessTerminated`, not
  `MemoryInaccessible`. This needs `PROCESS_QUERY_LIMITED_INFORMATION`. With a
  handle that has only `PROCESS_VM_READ`, an exited target looks like
  inaccessible memory.
- **Handles without `PROCESS_VM_READ`** fail with `ERROR_ACCESS_DENIED`. That is
  reported as `AccessDenied` at once, with no page-by-page retry.
- **No atomicity.** A read spanning several chunks can see the target mid-update.
- **Values are little-endian** and may be unaligned. `read<T>` copies bytes
  with `memcpy`; it never dereferences a misaligned pointer.

## Integration instructions

1. CMake: `add_subdirectory(modules/acquisition)` and
   `target_link_libraries(<target> PRIVATE dai::acquisition)`.
2. Without CMake: add `src/MemoryReader.cpp` to a static library project. Add
   `modules/acquisition/include`, `modules/acquisition/src` (private) and
   `common/include` to the include directories. Copy the definitions from
   `common/CMakeLists.txt`.
3. Optional pairing with Module B: use
   `dai::memory::enumerateRegions(...)` and `MemoryRegion::isReadable()` to
   choose what to read. Pass `region.baseAddress` and `region.size` to
   `readBytes` (sizes up to `maxReadSize`).
4. The generic Win32 error helpers come from `dai_common_win32`
   (`common/win32/include/dai/common/win32/SystemError.h`), shared with the
   other Windows-facing modules since Module G; `src/Win32Support.h` imports them.
