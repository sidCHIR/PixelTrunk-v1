# Indie Asset Organizer Native — Build & Packaging Instructions (`BUILD_INSTRUCTIONS.md`)

## 1. Pinned Reproducible Toolchain

Project Native builds 100% offline on 64-bit Windows 10/11 using the following pinned official components:

| Component | Pinned Version | Source | License |
|---|---|---|---|
| **MSVC C++20 Compiler & Linker** | `19.44.35230` (VS 2022 `14.44.35207`) | Official Microsoft Visual Studio Release Channel | Microsoft Visual Studio Build Tools License |
| **Windows 11 SDK** | `10.0.22621.0` | Official Microsoft Windows SDK | Microsoft Windows SDK License |
| **Qt 6 SDK (`msvc2022_64`)** | `6.8.3` (`qtbase`, `qtsvg`, `qtimageformats`, `qttools`) | Official Qt Archive (`download.qt.io`) | GNU LGPL v3.0 (dynamically linked `.dll`s) |
| **SQLite Amalgamation** | `3.54.1` (`third_party/sqlite3/`) | Official `sqlite.org` (`SHA3-256: 92281c86...`) | Public Domain |
| **CMake** | `4.5.1` (minimum `3.26` supported) | Official Kitware Release | BSD-3-Clause |
| **Ninja** | `1.13.2` | Official Ninja Release | Apache-2.0 |

---

## 2. Building from Source (Command Line)

From the repository root:

### Option A — Using the Bundled Hermetic Toolchain

```bat
call scripts\build_env.bat

cmake -S . -B build-release -G Ninja ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_TRY_COMPILE_CONFIGURATION=Release ^
  -DCMAKE_PREFIX_PATH="%CD%\toolchain\Qt\6.8.3\msvc2022_64"

cmake --build build-release --parallel
```

### Option B — Using a System Visual Studio 2022 x64 Command Prompt

Open **x64 Native Tools Command Prompt for VS 2022** and run:

```bat
cmake -S . -B build-release -G Ninja ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_PREFIX_PATH="C:\Qt\6.8.3\msvc2022_64"

cmake --build build-release --parallel
```

---

### Option C — MinGW-w64 (CI / cross-compiled test builds)

The code base also builds with MinGW-w64 (GCC 13, posix threads) against a MinGW build of Qt 6.8.3, which is how the
v1.1 changes were cross-compiled and tested. Release packages are still produced with MSVC (Options A/B).

```sh
cmake -S . -B build-mingw -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=<mingw-toolchain.cmake> -DCMAKE_PREFIX_PATH=<qt-6.8.3-mingw>
cmake --build build-mingw --parallel
```

---

## 3. Running Automated CTest Suites & Benchmarks

```bat
call scripts\build_env.bat

:: Run all 8 CTest suites (data, scanner, thumbnails, fs/undo/journal, security, UI, regressions, features)
ctest --test-dir build-release --output-on-failure --timeout 60

:: Run the native Release benchmark suite across 100, 1,000, and 10,000 assets
build-release\iao_bench.exe docs\audit\native_benchmarks.json
```

---

## 4. Packaging the Standalone Windows x64 Release (`Preview1`)

```bat
python scripts\package_release.py
```

`scripts\package_release.py` performs the complete reproducible release pipeline:
1. Stages `build-release\IndieAssetOrganizer.exe` into `dist\IndieAssetOrganizer_Native_Preview1_win64\IndieAssetOrganizer\`.
2. Runs `windeployqt.exe --release --no-translations --no-opengl-sw --no-system-d3d-compiler --no-compiler-runtime` and prunes unused network/TLS/extraneous plugins so only required LGPLv3 Qt 6.8.3 DLLs and raster/SVG plugins remain.
3. Copies Microsoft VC143 x64 Redistributable CRT DLLs (`vcruntime140*.dll`, `msvcp140*.dll`, `concrt140.dll`).
4. Bundles `licenses\THIRD_PARTY_NOTICES.txt`, `licenses\LGPL_3_0.txt`, `licenses\GPL_3_0.txt`, and `README.txt`.
5. Audits every staged file to guarantee zero Python DLLs, zero Debug DLLs, zero `.pdb`/`.lib`/`.obj` artifacts, and runs an isolated clean-`PATH` smoke test (`PATH=C:\Windows\System32;C:\Windows`).
6. Produces `dist\IndieAssetOrganizer_Native_Preview1_win64.zip` and `dist\IndieAssetOrganizer_Native_Preview1_win64.zip.sha256`.
