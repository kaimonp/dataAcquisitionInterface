# Changelog

All notable changes to dai. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions follow
[Semantic Versioning](https://semver.org/).

## [1.0.0]

First release: a C++17 library for acquiring and inspecting data from
authorized Windows x64 processes, packaged as `dai.lib` (Release) and
`daid.lib` (Debug) with public headers and a CMake package.

### Library
- **Process management (A):** discovery, metadata, query/read-only access,
  and termination tracking.
- **Memory region inspection (B):** region queries and enumeration,
  protection and accessibility classification.
- **Memory acquisition (C):**
  - strict and lenient byte reads;
  - typed, array and validated reads;
  - partial-read detection to the page;
  - acquisition statistics.
- **Data interpretation (D):**
  - validated fixed-layout structures with nested and array fields;
  - byte order, alignment and padding rules;
  - malformed-data rejection;
  - deep value equality.
- **Acquisition scheduling (E):**
  - FixedRate/FixedDelay worker threads;
  - no-overlap guarantees and exclusion groups;
  - cooperative cancellation;
  - timestamps;
  - optional failure backoff.
- **Data transport (F):**
  - immutable, sequenced, timestamped snapshots for any number of consumers;
  - freshness tracking;
  - coalescing of repeated failures;
  - optional change-only publishing.
- **`AcquisitionSession` (G):** attach → validated acquisition points →
  scheduled read, interpret and publish. A failing point stops after a set
  number of consecutive failures.

### Package
- `find_package(dai 1.0 CONFIG REQUIRED)` and `dai::dai`; the right library
  is selected per configuration.
- Public headers need no `<windows.h>` or preprocessor definitions. They
  compile after `<windows.h>` with or without `NOMINMAX` and `UNICODE`,
  which the build enforces.
- Debug information is embedded in `daid.lib`, so consumers get symbols with
  no separate `.pdb`.
- `BUILDINFO.txt` records the compiler and toolset. Link with that toolset
  or newer.
- An older, link-incompatible MSVC toolset is stopped with a clear message
  instead of unresolved-symbol link errors: `find_package(dai)` checks at
  configure time, and the generated `dai/BuildConfig.h` (included by
  `dai/dai.h`) raises a compile-time `#error`.
- Verified by an independent application that uses only the package
  (`packaging/consumer-check`) in Debug and Release.

### Compatibility (1.x)
- Source compatible within 1.x. `ErrorCode` values are append-only.
- Optional features remain off by default.
