# dai: DataAcquisitionInterface (release package)

A C++17 library for acquiring and inspecting data from authorized Windows x64
processes. It covers process attachment, region inspection, validated reads,
structured interpretation, scheduling, and immutable snapshot delivery to
consumers.

## Contents

| Path | What |
|---|---|
| `include/dai/` | 27 public headers. `dai/dai.h` includes them all; `dai/BuildConfig.h` records the build compiler |
| `lib/dai.lib` | Release build (`/MD`) |
| `lib/daid.lib` | Debug build (`/MDd`) |
| `lib/cmake/dai/` | CMake package: `find_package(dai)` |
| `BUILDINFO.txt` | Compiler/toolset used and compatibility notes |
| `README.md` | This file |

## Use it

### With CMake (recommended)
```cmake
find_package(dai 1.0 CONFIG REQUIRED)        # CMAKE_PREFIX_PATH = the extracted package folder
target_link_libraries(my_app PRIVATE dai::dai)
```
`dai::dai` brings the include path, C++17, `dai.lib` or `daid.lib`
(chosen per configuration) and `winmm.lib`.

### With a plain Visual Studio project
1. *C/C++ → Additional Include Directories:* `<package>\include`
2. *Linker → Additional Dependencies:* `<package>\lib\dai.lib;winmm.lib`
   for Release, or `<package>\lib\daid.lib;winmm.lib` for Debug.
3. *C/C++ → Language:* C++17 or newer. Keep the default runtime: `/MD`
   (Release) or `/MDd` (Debug). Platform: x64.

### Minimal program
```cpp
#include "dai/dai.h"
#include <cstdio>

// Every call returns dai::Result<T>: check it before using the value.
// value() on a failed result throws std::bad_variant_access.
auto session = dai::AcquisitionSession::attach(pid);
if (!session) {
    std::printf("attach failed: %s\n", session.error().describe().c_str());
    return 1;
}

dai::AcquisitionPoint point;              // name, address, layout, interval, ...
auto channel = session.value()->addPoint(point);
if (!channel) { /* channel.error().describe() */ return 1; }

if (auto started = session.value()->start(); !started) { /* started.error() */ return 1; }

auto snapshot = channel.value()->waitForNewer(0, std::chrono::seconds(1));
if (snapshot && snapshot.value().isValid()) {
    const dai::Sample& sample = *snapshot.value().value();
    // ...
}
```
`Result` is `[[nodiscard]]`, so ignoring one (for example the result of
`start()`) gives a compiler warning.

The full documentation is not part of this package. It is in the dai source
repository: `library/README.md` (the unified library and
`AcquisitionSession`) and `modules/<name>/README.md` for each module
(`process`, `memory`, `acquisition`, `interpretation`, `scheduling`,
`transport`).

## Requirements and compatibility

- **Platform and toolset.** Windows 10 1709+ x64. Build with MSVC from Visual
  Studio 2022, using **the toolset listed in `BUILDINFO.txt` or newer**. A
  static library cannot be linked by an older toolset; that fails with
  unresolved symbols such as `_Cnd_timedwait_for_unchecked`. dai stops it
  earlier with a clear message:
  - CMake: `find_package(dai)` reports the required toolset.
  - Plain projects: `dai/dai.h` gives a compile-time `#error`.

  If Visual Studio has the newer toolset installed but uses an older one by
  default (for example, an older side-by-side toolset component is
  installed), select the newer one:
  - Visual Studio: *Project Properties → General → MSVC Toolset Version*.
  - Command line: run `vcvarsall.bat x64 -vcvars_ver=14.44`, then
    `cmake -G Ninja` or `-G "NMake Makefiles"`.
  - Or remove the older side-by-side toolset component in the Visual Studio
    Installer.
- **No special settings.** The public headers need no `<windows.h>` and no
  preprocessor definitions. They work after `<windows.h>`, with or without
  `NOMINMAX`, `WIN32_LEAN_AND_MEAN` and `UNICODE`; every release build checks
  this.
- **Debug/Release matching.** Debug and Release builds of your program must
  use `daid.lib` and `dai.lib` respectively, because the CRT and
  iterator-debug settings differ. `find_package` handles this.

## API stability (1.x)

dai follows semantic versioning. Within 1.x:
- **Source compatibility.** Public headers stay source compatible; new
  functions, fields with defaults, and options may be added.
- **`dai::ErrorCode` is append-only.** Existing values never change or get
  removed.
- **Off-by-default features stay off.** These are the failure backoff,
  change-only publishing and `highResolutionTimer`.
- **Breaking changes bump the major version.** `find_package(dai 1.0)`
  accepts any 1.x (`SameMajorVersion`).
- **Not public API:** anything outside `include/dai/`.

## Verify the download

```powershell
(Get-FileHash -Algorithm SHA256 dai-1.0.0-windows-x64.zip).Hash.ToLower()
```
Compare the result with the `.sha256` file published next to the zip.
