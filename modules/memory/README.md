# Module B: Memory Region Inspection (`dai_memory`)

Enumerates the virtual-memory regions of another process and reports, for each
region:
- its state (free, reserved or committed),
- its type (private, mapped or image),
- its current and original protection,
- whether its bytes are readable.

Module B only describes memory; it never reads or writes memory contents.

## Dependencies

| Dependency | Kind | Notes |
|---|---|---|
| `dai_common` | header-only | `Result<T>`, `Error`, `ErrorCode` (adds `InvalidAddress`, `LimitExceeded`) |
| `dai_common_win32` | header-only, private | Win32 error-message helpers shared with Modules A and C |
| `kernel32.lib` | Windows SDK | `VirtualQueryEx`, `GetSystemInfo`, `GetExitCodeProcess`; linked by default |
| `dai_test_target_layout` | tests only | Expected layout shared with `TestTarget.exe` |

**No dependency on Module A.** Every function takes a borrowed `NativeHandle`
(`void*`, the same type as `dai::process::NativeHandle`). The module holds no
state and owns no handles, so it needs no initialization or cleanup.

## Public headers (`include/dai/memory/`)

| Header | Contents |
|---|---|
| `Protection.h` | `protection::` constants (equal to `PAGE_*`), `isReadable`, `isWritable`, `isExecutable`, `isCopyOnWrite`, `isGuard`, `describe` |
| `MemoryTypes.h` | `Address`, `MemoryRegion`, `RegionState`, `RegionType`, `RegionAccessibility`, `SystemMemoryInfo`, `RegionSummary` |
| `RegionInspector.h` | `systemMemoryInfo`, `queryRegion`, `enumerateRegions`, `enumerateAllocation`, `summarizeRegions`, `RegionEnumerationOptions` |

## API summary

```cpp
SystemMemoryInfo                  systemMemoryInfo();                       // page size, user address range
Result<MemoryRegion>              queryRegion(NativeHandle, Address);       // region containing an address
Result<std::vector<MemoryRegion>> enumerateRegions(NativeHandle, const RegionEnumerationOptions& = {});
Result<std::vector<MemoryRegion>> enumerateAllocation(NativeHandle, Address); // all regions of one allocation
RegionSummary                     summarizeRegions(const std::vector<MemoryRegion>&) noexcept;
```

Region accessibility (`MemoryRegion::accessibility()`):

| Value | Meaning |
|---|---|
| `Readable` | Committed, and the protection allows reading |
| `Inaccessible` | Committed, but `PAGE_NOACCESS`, execute-only (`PAGE_EXECUTE`), or `PAGE_GUARD` |
| `NotCommitted` | Free or reserved |

| Shared-interface role | Module B |
|---|---|
| Initialization / Cleanup | none needed (stateless, owns nothing) |
| Configuration | `RegionEnumerationOptions` (range, `includeFree`, `maxRegions`) |
| Execution | `queryRegion`, `enumerateRegions`, `enumerateAllocation` |
| Status | `RegionSummary` via `summarizeRegions` |
| Error reporting | `Result<T>`. Any failed query fails the whole call; no partial lists are returned |

Error codes:

| Code | When |
|---|---|
| `InvalidArgument` | Null or pseudo handle; empty range; `maxRegions` of 0 |
| `InvalidAddress` | Address above the user address space, or (`enumerateAllocation`) in a free region |
| `AccessDenied` | Handle has no query rights |
| `ProcessTerminated` | The target has exited |
| `LimitExceeded` | More regions than `maxRegions` |
| `SystemError` | Any other OS failure |

### Example (with Module A)

```cpp
dai::process::ProcessConnection connection{{dai::process::ProcessAccess::Inspect, true}};
if (auto ok = connection.connect(pid); !ok) { /* report */ }

auto regions = dai::memory::enumerateRegions(connection.nativeHandle());
if (!regions) { std::printf("%s\n", regions.error().describe().c_str()); return; }
for (const auto& region : *regions) {
    if (region.isReadable()) { /* candidate for Module C */ }
}
```

## Windows-specific behavior (verified by the tests)

- **Access rights.** Microsoft documents `PROCESS_QUERY_INFORMATION` as
  required. Windows 11 build 26300 also accepts
  `PROCESS_QUERY_LIMITED_INFORMATION`, but don't rely on that; use
  `ProcessAccess::Inspect`. A handle with no query right (e.g. only
  `SYNCHRONIZE`) gets `AccessDenied`.
- **After the target exits**, `VirtualQueryEx` fails with
  `ERROR_ACCESS_DENIED`, even though the handle is still valid. The module
  checks `GetExitCodeProcess` and reports `ProcessTerminated` instead.
- **Interior addresses.** A query at an address inside a run of pages returns a
  region that starts at that address's page, not at the start of the run.
  `allocationBase` still names the allocation.
- **Protection changes split and merge regions.** Changing one page in the
  middle of a 4-page run gives three regions; changing it back gives one again.
- **Reserved pages** report protection 0. Free regions report 0 for every
  attribute, because Windows leaves those fields undefined.
- **Allocation protection** is fixed when memory is reserved; later
  `VirtualProtect` calls don't change it.
- **Not atomic.** The target keeps running during an enumeration, so each region
  is accurate only at the moment it was queried.
- **Pseudo-handles** (`GetCurrentProcess()`) are rejected; open a real handle.

## Integration instructions

1. CMake: `add_subdirectory(modules/memory)` and
   `target_link_libraries(<target> PRIVATE dai::memory)`.
2. Without CMake: add `src/Protection.cpp` and `src/RegionInspector.cpp` to a
   static library project. Add `modules/memory/include`, `modules/memory/src`
   (private) and `common/include` to the include directories. Copy the
   preprocessor definitions from `common/CMakeLists.txt`.
3. Pass `ProcessConnection::nativeHandle()` from a connection opened with
   `ProcessAccess::Inspect`.
4. The generic Win32 error helpers come from `dai_common_win32`
   (`common/win32/include/dai/common/win32/SystemError.h`), shared with the
   other Windows-facing modules since Module G; `src/Win32Support.h` imports them.
