# C++ backend bootstrap

This directory contains the backend bootstrap, score validation, and an initial
SQLite-backed score editor, tempo map, archive segments and bounded snapshots.
API/MCP adapters, playback, and plugin host are not implemented yet; the
bootstrap executable does not expose score commands.

The default limits are 64 MiB of hot measure payloads, 1 GiB of archive files,
and 128 measures / 8 MiB per read-ahead snapshot. They are conservative starting
values, not production load-tested sizing. `StorageOptions` can override them;
`storageMetrics()` reports payload use and limits. Archive accounting includes
old and orphaned segment files, which are never silently deleted. Archived edits
write and flush a new segment before committing the SQLite manifest. The caller
is responsible for scheduling archival and replacing old snapshots off the
playback thread; no database or filesystem access is needed to read a snapshot.

The score validator accepts compact fraction strings and checks note starts against
the time signature exactly, without requiring the note end to fit inside the measure.
Supported notation is supplied explicitly via `NotationCapabilities`; no
Hummingbird chord or pitch mapping is assumed.
Single notes require an uppercase A–G, optional ASCII `#` or `b`, and an octave
in the Hummingbird convention (`E1` corresponds to MIDI 40), in addition to
being present in the supplied capabilities. The representable MIDI range is
0–127; the profile must further restrict this to its verified Normal Key range.
Fraction numerator and denominator components are limited to 128 decimal digits
each, including leading zeroes, to bound validation work. This is an explicit
implementation limit not specified in the initial plan; longer inputs are rejected.

## Locked dependencies

- C++20 and CMake 3.24 or newer.
- JUCE 8.0.10, fetched with CMake `FetchContent` at commit `3af3ce009f6a02f6fa651008fffb5b41743a9fab`.
- SQLite 3.46.1, fetched as the official `sqlite-amalgamation-3460100.zip` archive with a SHA-256 hash.
- IXWebSocket 11.4.5, fetched with CMake `FetchContent` at commit `c5a02f1066fb0fde48f80f51178429a27f689a39`.

IXWebSocket is configured with `USE_TLS=OFF`, `USE_OPEN_SSL=OFF`, `USE_MBED_TLS=OFF`, and `USE_ZLIB=OFF`. The future server is local-only and will bind to `ws://127.0.0.1:8765`. No system-wide installation is needed.

## Windows configure, build, and test

The verified machine has Visual Studio 2022 Community MSVC 14.42, Windows SDK 10.0.22621.0, and the bundled CMake 3.29. Visual Studio 2026 Build Tools are not installed, so the documented Visual Studio 2022 fallback is used.

From the repository root, invoke the bundled CMake and CTest directly. A short build/dependency root avoids Windows path-length failures:

```powershell
$cmake = 'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$ctest = 'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe'
& $cmake -S vst-host-server -B C:\Users\$env:USERNAME\hs14-build -G 'Visual Studio 17 2022' -A x64 -DCMAKE_CXX_STANDARD=20 -DFETCHCONTENT_BASE_DIR=C:\Users\$env:USERNAME\hs14-deps
& $cmake --build C:\Users\$env:USERNAME\hs14-build --config Debug --parallel 2
& $ctest --test-dir C:\Users\$env:USERNAME\hs14-build -C Debug --output-on-failure
& $cmake --build C:\Users\$env:USERNAME\hs14-build --config Release --parallel 2
& $ctest --test-dir C:\Users\$env:USERNAME\hs14-build -C Release --output-on-failure
```

The Windows backend GitHub Actions workflow also fetches dependencies and builds and tests both configurations on a fresh Windows 2022 runner.

The bootstrap executable can be run with:

```powershell
& C:\Users\$env:USERNAME\hs14-build\Debug\humming_stream_server.exe
```

Expected output: `humming_stream_server bootstrap ready`.
