# Indie Asset Organizer — Native C++20 Architecture (`ARCHITECTURE.md`)

## 1. Architectural Vision

**Indie Asset Organizer — Project Native** replaces the Python/PySide6 v0.9 RC6.2 runtime with a purpose-built **C++20 / Qt 6 Widgets / Win32 / SQLite 3** architecture engineered for sub-millisecond model queries, non-blocking background indexing and mutations, $O(1)$ identity-keyed caching, and zero-compromise filesystem safety.

Instead of translating Python's monolithic `SessionController` + `LibraryAdapter` + full-library rescan loops line-by-line, Project Native decomposes the application into **twelve independent, explicitly owned subsystems** with immutable job inputs, lock-free or reader-writer-locked snapshots, and strict thread boundaries.

---

## 2. Twelve Independent Subsystems

```mermaid
flowchart TD
    subgraph UI["Presentation Layer (GUI Thread Only)"]
        MW["MainWindow & Theme Engine"]
        PM["11. PresentationModels\n(AssetGridModel, FolderTreeSync, SelectionSummary)"]
        DEL["AssetCardDelegate & PreviewCanvas\n(Zero stat / zero disk I/O in paint/flags)"]
    end

    subgraph COORD["Orchestration & Lifecycle"]
        OC["6. OperationCoordinator\n(Single Mutation Queue + Throttled Real Progress)"]
        UM["7. UndoManager\n(Chronological Session Undo Stack + Identity Refresh)"]
    end

    subgraph DATA["Index, Storage & Discovery"]
        PR["1. ProjectRegistry\n(Atomic JSON + Overlap Guards)"]
        AI["2. AssetIndex\n(Compact SoA/Snapshot + O(1) Path/ID/Count Lookup)"]
        DS["3. DirectoryScanner\n(Win32 FindFirstFileExW + LARGE_FETCH)"]
        FW["10. FilesystemWatcher\n(Win32 ReadDirectoryChangesW Subtree)"]
        MR["9. MetadataRepository\n(Native SQLite3 WAL + Batched Prepared Statements)"]
    end

    subgraph MEDIA["Media & OS Platform"]
        TP["4. ThumbnailPipeline\n(Priority Bounded Pool + FileId128 Byte-Bounded LRU)"]
        FE["5. FilesystemEngine\n(Pre-flight Hash Collision + RenameInfoEx / CopyFile2 / IFileOperation)"]
        RJ["8. DurableRecoveryJournal\n(Transactional WAL SQLite + Legacy JSON Reader)"]
        WP["12. WindowsPlatform\n(AppUserModelID, DLL Hardening, Mutex/IPC, Explorer Shell)"]
    end

    MW --> PM
    PM --> AI
    PM --> TP
    MW --> OC
    OC --> FE
    FE --> RJ
    OC --> UM
    OC --> MR
    OC --> AI
    DS --> AI
    FW --> DS
    MW --> PR
    MW --> WP
```

### Subsystem Ownership & Responsibilities

| # | Subsystem | Location | Primary Responsibilities & Performance Guarantees |
|---|---|---|---|
| 1 | **Project Registry** | `src/core/project_registry.*` | Compatible `projects.json` v1 persistence via temp-write + `FlushFileBuffers` + `MoveFileExW`; canonical Workspace/Source overlap & containment enforcement; isolated native data directory by default with non-destructive RC6.2 import. |
| 2 | **Asset Index** | `src/core/asset_index.*` | Thread-safe in-memory catalog assigning stable `AssetId` (`uint64_t`) and `FolderId` (`uint32_t`). Maintains $O(1)$ case-folded path lookup, 128-bit `FileIdentity` lookup, pre-folded search keys, and $O(F)$ bottom-up folder counts. Publishes immutable `IndexSnapshot` views to the GUI thread. |
| 3 | **Directory Scanner** | `src/core/directory_scanner.*` | Win32 `FindFirstFileExW(..., FindExInfoBasic, ..., FIND_FIRST_EX_LARGE_FETCH)` scanner with `\\?\` long-path support. Rejects `FILE_ATTRIBUTE_REPARSE_POINT` directly from `WIN32_FIND_DATAW` (zero per-file `lstat` syscalls). Streams discovered folders and assets immediately before thumbnails decode. |
| 4 | **Thumbnail Pipeline** | `src/core/thumbnail_pipeline.*` | Priority bounded worker pool (`clamp(cores/2, 2, 6)` threads, auto-throttled during heavy mutations). Viewport-first scheduling + nearby prefetch + job deduplication. `QImageReader` scaled decode with 128 MB allocation guard. Byte-bounded (96 MB default) LRU cache keyed by `(volume_serial, file_id_128, size, mtime_100ns, bucket_px)` so pure renames and same-volume moves never regenerate thumbnails. |
| 5 | **Filesystem Operation Engine** | `src/core/filesystem_engine.*` | Separates read-only pre-flight planning ($O(1)$ hash-set collision detection per directory, Windows reserved/superscript/UTF-16 filename validation, reparse-free path checks) from execution. Lightweight `Ctrl+X` (`FileIdInfo` capture without reading file bytes). Kernel no-overwrite `SetFileInformationByHandle(FileRenameInfoEx)` for same-volume renames/moves; `CopyFile2` + CNG `BCrypt` SHA-256 verification for cross-volume transfers; COM `IFileOperation` for Recycle Bin deletion. |
| 6 | **Operation Coordinator** | `src/core/operation_coordinator.*` | Single-owner background mutation queue with zero nested GUI `QEventLoop`s. Exposes UI-independent `OperationProgress` (`operation_id`, `operation_type`, `project_id`, `total_files`, `completed_files`, `failed_files`, `skipped_files`, `bytes_transferred`, `current_phase`, `current_status`) throttled to ~80 ms intervals. |
| 7 | **Undo Manager** | `src/core/undo_manager.*` | Session-scoped chronological per-project undo stack (`Copy`, `Rename`, `BatchRename`, `Move`, `NewFolder`, `FolderRename`, `FolderMove`, `ManagedDelete`, `HideLibraryItems`). Fixes RC6.2's double-push folder-rename bug, verifies `FileIdentity` before reversal, refreshes prior stack entries on unwind, and syncs SQLite metadata in one transaction. |
| 8 | **Durable Recovery Journal** | `src/core/recovery_journal.*` | Replaces RC6.2's $O(N^2)$ full-JSON-rewrite-per-file bottleneck with a WAL-mode transactional SQLite journal (`journal_v2.db` inside `.<WorkspaceName>.iao-recovery`) while retaining full read/reconcile support for legacy RC6.2 `*.json` manifests. Reconciles unambiguous crash states with verified `FileIdentity` evidence and summarizes large recovery batches cleanly. |
| 9 | **Metadata Repository** | `src/core/metadata_repository.*` | Direct C API wrapper over pinned SQLite 3.54.1 amalgamation (`SQLITE_THREADSAFE=2`, `SQLITE_OMIT_LOAD_EXTENSION=1`). 100% schema-compatible (`user_version = 2`) per-project `<project_id>.db` for Favorites, Tags, Collections, Saved Searches, and Hidden Items. Single-transaction bulk path rekeying and verified online backup/restore. |
| 10 | **Filesystem Watcher** | `src/core/filesystem_watcher.*` | Native Win32 `ReadDirectoryChangesW` (`bWatchSubtree = TRUE`, `OVERLAPPED` + `HANDLE` wakeup) using one kernel handle per root instead of hundreds of `QFileSystemWatcher` handles. Coalesces bursts and triggers targeted incremental directory reconciliation. |
| 11 | **Presentation Models** | `src/ui/presentation_models.*` | `QAbstractListModel` + virtualized `QListView` (`UniformItemSizes`) consuming immutable `AssetIndex` snapshots. Zero filesystem syscalls in `paint()`, `flags()`, `data()`, `mimeData()`, or selection handlers. Single-pass $O(K)$ multi-selection summary for Inspector. |
| 12 | **Windows Platform Integration** | `src/platform/windows_platform.*` | `SetDefaultDllDirectories` DLL-hijack mitigation, `SetCurrentProcessExplicitAppUserModelID`, kernel mutex + `QLocalServer` single-instance guard (with cross-edition data-directory lock), `SHOpenFolderAndSelectItems` Explorer reveal, copy-only outbound drag preview, `CF_HDROP` + private cut token clipboard, HiDPI, and `WM_QUERYENDSESSION` clean shutdown. |

---

## 3. Eliminating RC6.2 Bottlenecks by Construction

1. **Zero per-file `lstat`/`GetFinalPathNameByHandleW` during scan**: Root ancestry is verified once; `WIN32_FIND_DATAW::dwFileAttributes` provides `FILE_ATTRIBUTE_REPARSE_POINT`, size, and timestamps inline during `FindNextFileW` (`FIND_FIRST_EX_LARGE_FETCH`).
2. **Zero $O(F \times N)$ folder count recomputation**: `AssetIndex` computes all direct and recursive folder counts in one $O(F)$ post-order pass.
3. **Zero $O(N^2)$ collision checks**: Each destination directory is enumerated once into a case-folded `std::unordered_set<std::wstring>`.
4. **Zero $O(N^2)$ journal rewrites**: `DurableRecoveryJournal` commits batch entries in a single WAL transaction and appends lightweight state deltas instead of re-serializing multi-megabyte JSON files 5 times per asset.
5. **Zero content hashing on `Ctrl+X` or same-volume rename/move**: `Ctrl+X` records 128-bit NTFS `FILE_ID_128` + volume serial + timestamps + byte size in milliseconds; same-volume `FileRenameInfoEx` preserves the exact MFT entry, streams, and bytes without copying payload data.
6. **Zero thumbnail regeneration on Rename or Same-Volume Move**: Thumbnail cache keys use `FileIdentity` rather than file path strings.
7. **Zero full-library rescans after own mutations**: Completed operations apply exact delta updates to `AssetIndex` and `MetadataRepository`, keeping 10,000+ asset views instantaneous.

---

## 4. v1.1 Additions

| # | Subsystem | Location | Responsibility |
|---|---|---|---|
| 13 | **Header Probe Service** | `src/core/header_probe_service.*` | Background (cache-first) reading of dimensions/alpha/format for every indexed asset. Refines the live snapshot in place; never reads cloud placeholders. Replaces the GUI-thread probing of v1.0. |
| 14 | **Library Cache** | `src/core/library_cache.*` | Persistent, self-invalidating SQLite store (`cache/library_cache.db`) for thumbnails (LRU, 512 MB cap) and image metadata incl. perceptual hash and dominant colour. Batched background writer; corrupt files are discarded and rebuilt. |
| 15 | **Incremental Scanner** | `src/core/incremental_scan.*` | Turns watcher change sets into a new raw scan by re-listing only affected folders (and walking new subtrees). Falls back to a full scan on overflow, root changes, unavailable roots or unlistable folders. |
| 16 | **Search Query** | `src/core/search_query.*` | Parser/matcher for the search-box query language (`w>64 ext:png is:alpha color:red #ui -shadow …`). Plain text keeps v1.0 semantics. |
| 17 | **Credits / Provenance** | `src/core/credits.*`, schema v3 in `metadata_repository.*` | Source pack licensing records, Workspace provenance (rekeyed with every rename/move/reconnect), credits generation. |
| 18 | **TGA Decoder** | `src/core/tga_decoder.*` | Bounds-checked decoder for all standard TGA variants (fuzz-tested); used instead of Qt's restrictive TGA plugin. |
| 19 | **Quick Look** | `src/ui/quick_look.*` | Pixel-perfect viewer, sprite-sheet animator and GIF player with a single joined background loader. |
| 20 | **Diagnostics** | `src/platform/diagnostics_log.*` | Rotating log file and crash minidumps under `<data dir>\logs`. |

### Corrections to section 3 (as of v1.1)

* **Reparse handling:** only *link* reparse points (name surrogates: symlinks, junctions, mount points; plus AppExecLinks) are rejected. Cloud Files/OneDrive placeholders, deduplicated and WOF-compressed files are ordinary entries (v1.0 rejected every reparse point and silently lost OneDrive trees).
* **Change handling:** v1.0 performed a full rescan for every watcher event despite the description in subsystem 10. v1.1 reconciles incrementally (subsystem 15) and coalesces watcher-triggered scans instead of cancelling the running one.
* **Decoded metadata:** `AssetEntry` decoded fields (`width`, `height`, `has_alpha`, `fmt`, `header_probed`, `decode_failed`, `dhash`, `dominant_rgb`) are `Relaxed<T>` atomics refined in place on the published snapshot; identity changes still publish a new generation. Sorting snapshots these values first so comparators stay consistent.
* **Directory enumeration:** `enumerateDirectoryEntries` falls back from `FileIdExtdDirectoryInfo` → `FileIdBothDirectoryInfo` → `FindFirstFileExW` and never reports a partially listed directory as complete; the scanner walks trees with a small worker pool and sorts output deterministically.
