# dai plain-project consumer check

A second consumer check next to `../consumer-check`. That one uses the package
through CMake's `find_package(dai)`. This one uses it the way a **plain Visual
Studio project** would, with no CMake:

- *Additional Include Directories:* `<package>\include`
- *Additional Dependencies:* `<package>\lib\daid.lib;winmm.lib` (Debug) or
  `<package>\lib\dai.lib;winmm.lib` (Release)
- v143, C++17, default `/MDd` / `/MD`, `/W4`, SDL checks, x64
- `<windows.h>` included first, without `NOMINMAX` / `WIN32_LEAN_AND_MEAN`

Unlike `consumer-check`, it runs against **TestTarget.exe** (Module K), so it
needs the repository build in `build\vs2022-x64` as well as the package. It
starts `TestTarget.exe --serve` itself with its own pipe handling. It does not
use the harness's `TargetSession`. `dai/testing/TestStructures.h` is included
only for the documented expected values.

## What it checks

| Check | Expected |
|---|---|
| Version | `dai::kVersionString == "1.0.0"` |
| A connect (Inspect) + metadata | x64, not WOW64, pid matches |
| B regions | `structs` Readable; `noaccess`, `guard` Inaccessible; `reserved` NotCommitted |
| C + D `PlayerRecord[8]` | 640 bytes read; every field equals `makePlayer(0..7)` |
| C + D telemetry | `live step 5` gives tick 5, sequence-lock consistent |
| Negative: NOACCESS read | `MemoryInaccessible` |
| Negative: attach System (pid 4) | `AccessDenied` (not elevated) |
| G `AcquisitionSession` | 5 ms point with sequence-lock validation, target updating every 2 ms: 50 consistent snapshots, tick never goes back |
| G target killed (`kill 3`) | Channel closed with `ProcessTerminated`; connection `Terminated`, exit code 3 |

Exit code 0 = PASS.

## Run

From a Developer PowerShell, at the repository root, after building the
repository (`build\vs2022-x64`):

```powershell
foreach ($c in 'Debug', 'Release') {
    msbuild packaging\plain-project-check\dai_plain_consumer.vcxproj /t:Rebuild /p:Configuration=$c /p:Platform=x64 /v:minimal
    & "build\plain-project-check\$c\dai_plain_consumer.exe"
}
```

Use `/p:DaiRoot=<extracted package>` to test a different package. Pass a
`TestTarget.exe` path as the first argument to use another target build.

### Negative link test (Debug/Release mismatch)

Both builds must fail with `LNK2038` (`_ITERATOR_DEBUG_LEVEL` and
`RuntimeLibrary`):

```powershell
# OutDir/IntDir keep the normal build intact; relative values would resolve
# against the project folder, so they are made absolute here.
$neg = "$PWD\build\plain-project-check\neg"
foreach ($case in @('Debug', 'dai.lib'), @('Release', 'daid.lib')) {
    $c, $lib = $case
    msbuild packaging\plain-project-check\dai_plain_consumer.vcxproj /t:Rebuild /p:Configuration=$c /p:Platform=x64 `
        /p:DaiLibName=$lib "/p:OutDir=$neg\$c\" "/p:IntDir=$neg\obj\$c\" /v:minimal
}
```
