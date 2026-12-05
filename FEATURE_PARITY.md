# Indie Asset Organizer — Feature Parity Matrix (`FEATURE_PARITY.md`)

Tracks every behavioral, visual, metadata, and safety capability of **Indie Asset Organizer v0.9 RC6.2** across the native C++20 migration.

Status Legend:
- `VERIFIED` — Implemented in C++20 and verified by automated native CTest suite + runtime verification.
- `INTENTIONALLY_UNSUPPORTED` — Deliberately excluded by specification (matching RC6.2 or master migration prompt).

---

## 1. Project & Source/Workspace Management

| Capability | RC6.2 Reference | Native Subsystem | Status | Notes |
|---|---|---|---|---|
| Create / Rename / Switch / Remove Project Reference | `core/project_registry.py`, `main_window.py` | `ProjectRegistry`, `MainWindow` | `VERIFIED` | Atomic `projects.json` v1 save; fixes RC6.2 Bugs `B1` & `B2` (`test_data_layer`) |
| Workspace & Source Overlap / Containment Guards | `core/project_registry.py`, `core/project_scope.py` | `ProjectRegistry`, `windows_platform` | `VERIFIED` | Blocks overlapping Workspaces and Workspace/Source containment (`test_data_layer`) |
| Multiple Registered Sources per Project | `core/project_registry.py` | `ProjectRegistry`, `ExplorerSidebar` | `VERIFIED` | Add Source, Remove Source Reference, Reconnect Source (`test_data_layer`, `MainWindow`) |
| Unavailable / Unmounted Source Graceful Display | `ui_v09/library_adapter.py`, `sidebar.py` | `DirectoryScanner`, `ExplorerSidebar` | `VERIFIED` | Shown as `(Unavailable)` with Reconnect/Remove actions (`test_scanner_index`) |
| Session Navigation Memory per `(project, mode)` | `ui_v09/library_adapter.py` | `ProjectRegistry`, `MainWindow` | `VERIFIED` | Persists & restores `last_mode` / `last_folder`; falls back to root if missing |
| Isolated Default Native Data Directory + RC6.2 Import | Milestone H requirement | `DataMigrator`, `MainWindow` | `VERIFIED` | Default `%USERPROFILE%\.indie_asset_organizer_native` + non-destructive read-only importer (`test_data_layer`) |

## 2. Asset Discovery, Indexing & Watching

| Capability | RC6.2 Reference | Native Subsystem | Status | Notes |
|---|---|---|---|---|
| Verified Image Extensions (`.png`, `.jpg`, `.jpeg`, `.webp`, `.bmp`, `.gif`) | `core/asset_scanner.py` | `DirectoryScanner` | `VERIFIED` | Exact 6-extension set preserved unchanged (`test_scanner_index`) |
| Symlink, Junction & Reparse Point Exclusion | `core/safe_paths.py`, `project_scope.py` | `DirectoryScanner`, `windows_platform` | `VERIFIED` | Kernel `FILE_ATTRIBUTE_REPARSE_POINT` check + ancestor walk (`test_scanner_index`, `test_fs_undo_journal`) |
| Dotfolder / `.git` / `.iao-recovery` Exclusion | `RC62_PERF_AND_BUGS.md` (`B11`) | `DirectoryScanner` | `VERIFIED` | Excludes `.git` and `.iao-recovery` trees (`test_scanner_index`) |
| Immediate Display Before Thumbnail Decode | Milestone C & D | `AssetIndex`, `AssetGridModel` | `VERIFIED` | Bulk Win32 `FileIdExtdDirectoryInfo` enumeration; zero thumbnail dependency (`test_ui_and_integration`) |
| Recursive vs Direct Current-Folder Browsing | `ui_v09/main_window.py` | `AssetIndex`, `AssetGridModel`, `ExplorerSidebar` | `VERIFIED` | $O(1)$ precomputed direct & recursive folder counts fixing Bug `B9` (`test_scanner_index`) |
| Project-Wide (`All Assets`) Virtual Browsing | `ui_v09/breadcrumbs.py`, `sidebar.py` | `AssetGridModel`, `BreadcrumbBar` | `VERIFIED` | Refuses ambiguous Paste/Drop without explicit folder target |
| Live Incremental Filesystem Watching | `core/folder_watcher.py` | `FilesystemWatcher` | `VERIFIED` | Single-thread Win32 `ReadDirectoryChangesW` subtree watch + self-mutation suppression (`test_scanner_index`) |
| Unicode & Extended-Length (`\\?\`) Path Support | Milestone C | `windows_platform`, `DirectoryScanner` | `VERIFIED` | Native UTF-16 `wchar_t` Win32 APIs + `\\?\` extended paths (`test_scanner_index`) |

## 3. Native Thumbnail & Preview Pipeline

| Capability | RC6.2 Reference | Native Subsystem | Status | Notes |
|---|---|---|---|---|
| Lazy Viewport-Prioritized Decoding + Nearby Prefetch | Milestone D | `ThumbnailPipeline`, `AssetGridPanel` | `VERIFIED` | Visible viewport rows decoded first; nearby rows prefetched (`test_thumbnails`) |
| Bounded Worker Pool + Mutation Contention Throttling | Milestone D | `ThumbnailPipeline` | `VERIFIED` | Auto-throttles background workers during heavy Coordinator I/O (`test_thumbnails`) |
| Identity-Keyed Byte-Bounded LRU Cache | Milestone D | `ThumbnailPipeline` | `VERIFIED` | 96 MB hard byte cap; survives pure Rename & same-volume Move (`test_thumbnails`) |
| Safe Malformed / Zero-Byte / Bomb Image Handling | `thumbnail_loader.py`, `asset_grid.py` | `ThumbnailPipeline` | `VERIFIED` | 128 MB decode allocation cap + 16384px guard; renders `"Unsupported"` card (`test_thumbnails`) |
| Inspector High-Resolution Preview + Alpha Checkerboard | `ui_v09/widgets/inspector.py` | `InspectorPanel`, `PreviewCanvas` | `VERIFIED` | Async 512px decode (zero `paintEvent` disk I/O) + RGBA/RGB pill (`test_ui_and_integration`) |

## 4. Filesystem Operations, Safety & Clipboard

| Capability | RC6.2 Reference | Native Subsystem | Status | Notes |
|---|---|---|---|---|
| Copy & Paste (`Ctrl+C` / `Ctrl+V`) with Collision Dialog | `session_controller.py`, `asset_importer.py` | `FilesystemEngine`, `OperationCoordinator` | `VERIFIED` | `Keep Both (Rename Copy)`, `Skip Existing`, `Cancel` default (`test_fs_undo_journal`) |
| Lightweight Pending Cut (`Ctrl+X` / `Esc`) | `cut_manager.py`, `clipboard_manager.py` | `PendingCutManager`, `AssetCardDelegate` | `VERIFIED` | Zero file-byte reads (`<15ms` for 1,000 items); private MIME token; 45% opacity + `CUT` badge (`test_ui_and_integration`) |
| Same-Volume & Cross-Volume Verified File Move | `move_operations.py`, `session_controller.py` | `FilesystemEngine` | `VERIFIED` | `FileRenameInfoEx` same-volume; `CopyFile2` + SHA-256 + ADS guard cross-volume (`test_fs_undo_journal`) |
| Single Rename (`F2`) & Batch Rename (`prefix_001.ext`) | `file_operations.py`, `source_rename.py`, `confirm_dialog.py` | `FilesystemEngine`, `BatchRenameDialog` | `VERIFIED` | Two-phase cycle/case-only support; `<10ms` virtualized preview (`test_fs_undo_journal`, `test_ui_and_integration`) |
| Protected Workspace & Source Root Enforcement | `safe_paths.py`, `source_rename.py`, `sidebar.py` | `FilesystemEngine`, `ExplorerSidebar` | `VERIFIED` | Root rename/cut/delete/hide blocked in both UI menus and engine (`test_fs_undo_journal`) |
| Explicit Confirmation on Destructive Ops & Cross-Project Copy | `session_controller.py`, `confirm_dialog.py` | `ConfirmationDialog`, `MainWindow` | `VERIFIED` | Single theme-aware silent dialog defaulting to `Cancel` (fixes Bug `B6`) |
| New Folder Creation & Immediate Selection | `folder_operations.py` | `FilesystemEngine`, `MainWindow` | `VERIFIED` | Full Windows reserved/superscript/255-UTF16 validation (`test_fs_undo_journal`) |
| Folder Rename, Same-Volume Folder Cut/Paste Move | `managed_operations.py`, `session_controller.py` | `FilesystemEngine` | `VERIFIED` | Tree identity capture & descendant metadata path cascade (`test_fs_undo_journal`) |
| Two-Mode Workspace Deletion (Managed Undoable vs Recycle Bin) | `managed_operations.py`, `recycle_operations.py` | `FilesystemEngine` | `VERIFIED` | COM `IFileOperation` Recycle Bin with zero permanent-delete fallback (`test_fs_undo_journal`) |
| Workspace Duplicate Scanner & Safe Group Recycling | `duplicate_manager.py` | `FilesystemEngine`, `DuplicateReviewDialog` | `VERIFIED` | Keeps >=1 copy per SHA-256 group; revalidates keeper & target identities (`test_fs_undo_journal`) |
| CSV Asset List Export (UTF-8 BOM) | `asset_scanner.py` | `FilesystemEngine` | `VERIFIED` | Exports `Filename,Path,Width,Height,Bytes` with UTF-8 BOM (`test_fs_undo_journal`) |

## 5. Chronological Undo & Crash Recovery

| Capability | RC6.2 Reference | Native Subsystem | Status | Notes |
|---|---|---|---|---|
| Chronological Session Undo Stack + Visible Counter (`Undo (N)`) | `project_undo.py`, `main_window.py` | `UndoManager`, `MainWindow` | `VERIFIED` | Single entry per folder rename fixing Bug `B3` (`test_fs_undo_journal`) |
| Undo Copy, Rename, Batch Rename, Move, New Folder, Folder Ops, Managed Delete, Hide | `project_undo.py` | `UndoManager` | `VERIFIED` | `matchesRelocated` + prior-entry identity refresh fixing Bug `B4` (`test_fs_undo_journal`) |
| Durable Crash Recovery Journal (`journal_v2.db` + Legacy JSON) | `operation_journal.py` | `DurableRecoveryJournal` | `VERIFIED` | Eliminates $O(N^2)$ JSON rewrites; detects legacy RC6.2 `.json` manifests (`test_fs_undo_journal`) |
| Startup Recovery Gate, Evidence Reconciliation & Batch Summary | `move_operations.py`, `main_window.py` | `DurableRecoveryJournal`, `RecoveryReviewDialog` | `VERIFIED` | Unambiguous `FileIdentity` auto-reconciliation + copy-only missing-original restore (`test_fs_undo_journal`) |

## 6. SQLite Metadata & Organizational Features

| Capability | RC6.2 Reference | Native Subsystem | Status | Notes |
|---|---|---|---|---|
| Per-Project SQLite v2 Schema (`<project_id>.db`) | `core/metadata_store.py` | `MetadataRepository` | `VERIFIED` | Exact table/column/index compatibility (`user_version = 2`, WAL mode) (`test_data_layer`) |
| Favorites Star Toggle (Card Overlay, Inspector, Filter) | `metadata_store.py`, `asset_grid.py` | `MetadataRepository`, `AssetCardDelegate` | `VERIFIED` | Single-click star hit-test on card + multi-select Inspector (`test_ui_and_integration`) |
| Tags (`#tag` normalization, Bulk Add, Remove, Auto-Prune, Chips) | `metadata_store.py`, `inspector.py` | `MetadataRepository`, `InspectorPanel` | `VERIFIED` | Multi-select Inspector applies across all selected assets fixing Bug `B7` (`test_ui_and_integration`) |
| Collections (Create, Assign, Bulk Add, Remove, Filter) | `metadata_store.py`, `sidebar.py` | `MetadataRepository`, `ExplorerSidebar` | `VERIFIED` | Multi-select Inspector + context menu bulk assignment (`test_ui_and_integration`) |
| Saved Searches (Query, Format, Dim, Alpha, Fav, Tag, Aspect) | `metadata_store.py`, `filter_bar.py` | `MetadataRepository`, `FilterBar` | `VERIFIED` | Save, apply, and context-menu delete (`test_data_layer`) |
| Remove from Library (Hide Source Items) & Hidden Items Manager | `metadata_store.py`, `confirm_dialog.py` | `MetadataRepository`, `HiddenItemsDialog` | `VERIFIED` | Restore Selected / Restore All + `Ctrl+Z` undo + `"eye_off"` icon fixing Bug `B8` (`test_ui_and_integration`) |
| Transactional Path Rekeying on Rename / Move / Reconnect / Undo | `metadata_store.py` | `MetadataRepository` | `VERIFIED` | Case-only-safe temp-key rekeying in one WAL transaction (`test_data_layer`) |
| Online SQLite Backup & Integrity-Checked Schema v1/v2 Restore | `metadata_store.py` | `MetadataRepository` | `VERIFIED` | `sqlite3_backup` + `PRAGMA integrity_check` + v1->v2 migration fixing Bug `B5` (`test_data_layer`) |

## 7. UI, Themes & Windows Desktop Integration

| Capability | RC6.2 Reference | Native Subsystem | Status | Notes |
|---|---|---|---|---|
| Approved Three-Panel Layout, Top Bar, Breadcrumbs, Filter Drawer, Status Footer | `ui_v09/**` | `src/ui/**` | `VERIFIED` | Exact geometry, QSS, and accurate native About copy fixing Bug `B10` (`test_ui_and_integration`) |
| Dark, Black (OLED), Light, and System Themes + 6 Accents | `ui_v09/theme.py`, `settings_dialog.py` | `theme.cpp`, `AppearanceDialog` | `VERIFIED` | Exact hex tokens & QSS (`Cobalt`, `Teal`, `Violet`, `Emerald`, `Amber`, `Rose`) (`test_ui_and_integration`) |
| Approved Orange Pixel-Character Folder Icon (EXE + Window) | `ui_v09/assets/app_icon.ico` | `resources/app.rc`, `resources/resources.qrc` | `VERIFIED` | Embedded unchanged in PE `.rc` and Qt `.qrc` (`test_ui_and_integration`) |
| Explorer Copy/Paste, Inbound Drop, Outbound Copy-Only Translucent Drag | `asset_grid.py`, `clipboard_manager.py` | `AssetGridPanel`, `AssetGridModel` | `VERIFIED` | 22% opacity 76px rounded drag pixmap + count badge; copy-only `text/uri-list` (`test_ui_and_integration`) |
| Open / Reveal in Explorer & Copy Path | `main_window.py`, `sidebar.py` | `windows_platform` | `VERIFIED` | `SHOpenFolderAndSelectItems` native shell reveal |
| Single-Instance Activation & Minimized Window Restore | `single_instance.py`, `main_v09.py` | `SingleInstanceGuard` | `VERIFIED` | Kernel mutex + `QLocalServer` + cross-edition `WorkspaceMutationLock` (`test_ui_and_integration`) |
| Animated Pixel-Art Courier | Master Prompt §10 | — | `INTENTIONALLY_UNSUPPORTED` | Explicitly excluded by specification (`OperationProgress` contract exposed for future use) |
| Cross-Volume Folder Move Fallback | `session_controller.py` | `FilesystemEngine` | `INTENTIONALLY_UNSUPPORTED` | Preserves RC6.2 safety contract: folder moves require same volume |
| Network / Cloud / Telemetry / Embedded Browser | Master Prompt §3 | — | `INTENTIONALLY_UNSUPPORTED` | 100% offline native desktop binary |
