# dai: DataAcquisitionInterface (release package)

A C++17 library for acquiring and inspecting data from authorized Windows x64
processes. It covers process attachment, region inspection, validated reads,
structured interpretation, scheduling, and immutable snapshot delivery to
consumers.

## Contents

| Path | What |
|---|---|
| `include/dai/` | 26 public headers. `dai/dai.h` includes them all |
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

auto session = dai::AcquisitionSession::attach(pid).value();
dai::AcquisitionPoint point;              // name, address, layout, interval, ...
auto channel = session->addPoint(point).value();
session->start();
auto snapshot = channel->waitForNewer(0, std::chrono::seconds(1));
```
The full documentation is in the repository's `library/README.md` and the
module READMEs.

## Requirements and compatibility

- **Platform and toolset.** Windows 10 1709+ x64. Build with MSVC from Visual
  Studio 2022, using the toolset listed in `BUILDINFO.txt` or newer.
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
