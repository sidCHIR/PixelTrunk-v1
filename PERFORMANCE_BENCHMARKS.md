# Indie Asset Organizer — Performance Benchmarks (`PERFORMANCE_BENCHMARKS.md`)

## 1. Benchmark Methodology & Environment

- **Operating System**: Windows 11 64-bit (NTFS local SSD volume)
- **Datasets**: Deterministically synthesized valid RGBA/RGB PNG assets (`80%` across 4 Workspace subfolders, `20%` in registered Source folder) inside isolated disposable temporary directories (`100`, `1,000`, and `10,000` assets). Live user data was never touched.
- **RC6.2 Baseline Runtime**: Python `3.13.5` + PySide6 `6.12.0` (`working_project\IndieAssetOrganizer_v08c\main_v09.py`; raw measurements in `docs/audit/rc62_baseline_benchmarks.json`).
- **Native Release Build**: `MSVC 19.44.35230 x64` (`/O2 /Oi /Ot /GL /LTCG /Gw /guard:cf`), Qt `6.8.3` (`msvc2022_64`), SQLite `3.54.1` amalgamation (`WAL`), Win32 `FileIdExtdDirectoryInfo` bulk enumeration (`docs/audit/native_benchmarks.json`).

---

## 2. Head-to-Head Comparison at 10,000 Assets (`N_op = 1,000` Files)

| Metric | Python RC6.2 | Native C++20 | Speedup / Improvement | Engineering Target |
|---|---:|---:|---:|---|
| **Cold Startup + Initial Scan** | `7,135.37 ms` | **`95.79 ms`** | **`74.5×` faster** | `< 2,000 ms` |
| **Warm Full Library Rescan** | `6,027.80 ms` | **`101.17 ms`** | **`59.6×` faster** | `< 250 ms` |
| **Show All Assets View** | `713.24 ms` | **`10.38 ms`** | **`68.7×` faster** | `< 50 ms` |
| **Select 1,000 Assets** | `22.61 ms` | **`24.49 ms`** | Meets `< 100 ms` | `< 100 ms` |
| **Search Filter (10,000 Assets)** | `26.20 ms` | **`33.62 ms`** | Meets `< 50 ms` | `< 50 ms` |
| **`Ctrl+X` Pending Cut (1,000 Assets)** | `3,198.53 ms` *(GUI freeze)* | **`16.89 ms`** | **`189.4×` faster** | `< 100 ms` |
| **Batch Rename Preview (1,000 Assets)** | `22.45 ms` | **`6.35 ms`** | **`3.5×` faster** | `< 100 ms` |
| **Batch Rename Execute (1,000 Assets)** | `21,129.06 ms` | **`4,286.53 ms`** | **`4.9×` faster** | `1,000–5,000 ms` |
| **Post-Operation Refresh** | `4,015.25 ms` | **`133.30 ms`** | **`30.1×` faster** | Non-blocking |
| **Undo Batch Rename (1,000 Assets)** | `23,700.71 ms` | **`4,186.00 ms`** | **`5.7×` faster** | Comparable to Rename |
| **Same-Volume Move (1,000 Assets)** | `21,783.66 ms` | **`4,826.06 ms`** | **`4.5×` faster** | Native FS throughput |
| **Undo Move (1,000 Assets)** | `65,959.13 ms` | **`4,158.92 ms`** | **`15.9×` faster** | Comparable to Move |
| **Max GUI Event-Loop Stall** | `3,198.53 ms` | **`18.04 ms`** | **`177.3×` lower** | `< 50 ms` |
| **Thumbnail Decode Throughput (400)** | `1,789.5 /s` | **`7,871.2 /s`** | **`4.4×` faster** | Bounded multi-worker |
| **Process Working Set (RAM)** | `2,694.36 MB` | **`83.39 MB`** | **`32.3×` less RAM** | Bounded (`< 250 MB`) |
| **Peak Working Set (RAM)** | `2,698.23 MB` | **`106.95 MB`** | **`25.2×` less RAM** | Bounded (`< 300 MB`) |
| **Clean Shutdown Time** | `256.36 ms` | **`12.69 ms`** | **`20.2×` faster** | `< 100 ms` |
| **Unpacked Distribution Size** | `110.07 MB` | **`30.64 MB`** | **`3.6×` smaller** | Compact native |
| **Release ZIP Size** | `45.59 MB` | **`14.01 MB`** | **`3.3×` smaller** | Compact native |

---

## 3. Complete Scale Matrix (`100` / `1,000` / `10,000` Assets)

| Metric | 100 Assets (`N_op=80`) RC6.2 → Native | 1,000 Assets (`N_op=800`) RC6.2 → Native | 10,000 Assets (`N_op=1,000`) RC6.2 → Native |
|---|---|---|---|
| **Cold Startup** | `238.94 ms` → **`57.02 ms`** | `734.78 ms` → **`50.77 ms`** | `7,135.37 ms` → **`95.79 ms`** |
| **Warm Full Rescan** | `77.03 ms` → **`12.58 ms`** | `554.56 ms` → **`25.78 ms`** | `6,027.80 ms` → **`101.17 ms`** |
| **Show All Assets** | `22.43 ms` → **`4.68 ms`** | `47.65 ms` → **`5.36 ms`** | `713.24 ms` → **`10.38 ms`** |
| **Select `N_op` Assets** | `8.60 ms` → **`6.81 ms`** | `14.16 ms` → **`9.24 ms`** | `22.61 ms` → **`24.49 ms`** |
| **Search Filter** | `14.20 ms` → **`8.16 ms`** | `17.78 ms` → **`18.89 ms`** | `26.20 ms` → **`33.62 ms`** |
| **`Ctrl+X` Cut (`N_op`)** | `266.09 ms` → **`4.45 ms`** | `2,794.35 ms` → **`17.30 ms`** | `3,198.53 ms` → **`16.89 ms`** |
| **Batch Rename Preview** | `3.62 ms` → **`0.26 ms`** | `18.66 ms` → **`2.37 ms`** | `22.45 ms` → **`6.35 ms`** |
| **Batch Rename Execute** | `1,740.56 ms` → **`380.62 ms`** | `17,803.85 ms` → **`4,313.42 ms`** | `21,129.06 ms` → **`4,286.53 ms`** |
| **Post-Op Refresh** | `61.02 ms` → **`23.69 ms`** | `385.84 ms` → **`57.84 ms`** | `4,015.25 ms` → **`133.30 ms`** |
| **Undo Batch Rename** | `1,611.61 ms` → **`306.03 ms`** | `16,187.25 ms` → **`3,517.65 ms`** | `23,700.71 ms` → **`4,186.00 ms`** |
| **Same-Volume Move** | `1,557.78 ms` → **`273.98 ms`** | `15,983.64 ms` → **`2,844.32 ms`** | `21,783.66 ms` → **`4,826.06 ms`** |
| **Undo Move** | `3,583.60 ms` → **`241.52 ms`** | `46,142.41 ms` → **`3,007.35 ms`** | `65,959.13 ms` → **`4,158.92 ms`** |
| **Thumbnail Decode (`400`)** | `2,107 /s` → **`8,833 /s`** | `2,290 /s` → **`11,921 /s`** | `1,790 /s` → **`7,871 /s`** |
| **Working Set RAM** | `103.63 MB` → **`40.07 MB`** | `364.39 MB` → **`53.29 MB`** | `2,694.36 MB` → **`83.39 MB`** |
| **Peak Working Set RAM** | `104.59 MB` → **`40.10 MB`** | `367.48 MB` → **`54.58 MB`** | `2,698.23 MB` → **`106.95 MB`** |
| **Shutdown Time** | `14.16 ms` → **`9.73 ms`** | `42.54 ms` → **`18.77 ms`** | `256.36 ms` → **`12.69 ms`** |

---

## 4. Empirical Thumbnail Worker-Pool Sizing Sweep (`400` PNG Assets)

| Worker Threads | Total Decode Time (`400` items) | Throughput (`items / sec`) | Notes |
|---:|---:|---:|---|
| `1` | `80.55 ms` | `4,966.2 /s` | Single-threaded baseline |
| `2` | `41.83 ms` | `9,562.3 /s` | `1.93×` scaling |
| **`4`** | **`23.23 ms`** | **`17,221.7 /s`** | Peak efficiency on local NVMe/SSD |
| **`6` *(Auto-Selected)*** | **`24.99 ms`** | **`16,003.5 /s`** | Bounded `clamp(hw/2, 2, 6)`; throttles to `1` during Coordinator I/O |
| `8` | `28.89 ms` | `13,846.9 /s` | Diminishing returns from lock/allocator contention |

---

## 5. Key Architectural Drivers Behind the Speedups

1. **Win32 `FileIdExtdDirectoryInfo` Bulk Kernel Enumeration**: Captures filename, attributes (`FILE_ATTRIBUTE_REPARSE_POINT`), byte size, `mtime`, `ctime`, and 128-bit NTFS/ReFS `FILE_ID_128` for hundreds of entries per single kernel buffer call without opening individual file handles—eliminating tens of thousands of `CreateFileW`/`stat()` calls on startup, `Ctrl+X`, and batch pre-validation.
2. **WAL SQLite Recovery Journal (`journal_v2.db`)**: Replaces RC6.2's $O(N^2)$ full-JSON manifest rewrite (`1,002` full-file serializations + `os.fsync`s during Undo Move) with 2–3 transactional WAL commits while preserving full crash-evidence integrity.
3. **Zero-SHA-256 Same-Volume MFT Moves & Renames**: Same-volume operations validate 128-bit `FileIdentity` + timestamps and execute kernel no-overwrite `MoveFileExW(..., 0)` without reading file bytes 5–6 times, reserving full CNG `BCrypt` SHA-256 + ADS verification for cross-volume moves, Copy undo, and duplicate detection.
4. **96 MB Byte-Bounded `FileIdentity` Thumbnail LRU Cache**: Eliminates RC6.2's `2.69 GB` unbounded `AssetItem` `QImage` retention at 10,000 assets while preserving decoded thumbnails across pure renames and same-volume moves.

---

## v1.1 vs v1.0 (head-to-head)

Same machine, same 20,000-asset library (421 folders), median of 3 runs. Both builds were compiled from source with the
same toolchain (MinGW-w64 13, Qt 6.8.3) and run under Wine 9 on a 2-vCPU Linux VM, so absolute numbers are not
representative of native Windows. The relative differences are what matter.

| Measure | v1.0.0 | v1.1.0 | Notes |
|---|---:|---:|---|
| Apply one thumbnail batch (6 results) on the GUI thread | 7.6 ms | < 0.01 ms | v1.0 deep-copied the whole index per batch |
| Folder click (logic only, excluding paint) | 9.9 ms | 5.3 ms | in-place tree update, deferred `projects.json` write |
| Directory scan only (20,000 files) | ~260 ms | ~170 ms | parallel walk (2 cores) |
| Full synchronous rescan incl. header probing | 367 ms | 286 ms | |
| Folders re-listed for a one-file change | 421 (full rescan) | 1 | incremental reconciliation |
| Thumbnails decoded again on second launch | all visible | 0 | persistent library cache |
| Cold open to fully indexed | ~690 ms | ~720 ms | equal within run-to-run noise; window construction dominates |

The comparison harness lives outside the product tree; the in-repo `iao_bench` remains the canonical benchmark.
