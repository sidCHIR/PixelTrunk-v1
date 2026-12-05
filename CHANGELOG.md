# Changelog

## 1.1.0 — 2026-12-05

### Fixed — missing folders

- **OneDrive / cloud folders vanished.** Every reparse point was treated as a link and skipped. Files On-Demand
  placeholders, redirected *Documents* and *Desktop* folders, Data Deduplication and WOF-compressed files all carry the
  reparse attribute without being links. Sources or a Workspace under OneDrive showed up as *Unavailable*, and
  subfolders were dropped silently. Only name-surrogate reparse points (symlinks, junctions, mount points) and
  AppExecLinks count as links now (`platform::isLinkReparseTag`).
- **Whole subtrees came back empty on some drives.** Directory listing used `FileIdExtd/FileIdBothDirectoryInfo` with no
  fallback. Filesystems and redirectors without those info classes (some FAT/exFAT drivers, network and virtual drives)
  returned nothing, and a listing that failed part-way was reported as complete. It now falls back to
  `FindFirstFileExW` and never reports a partial listing.
- **Changes during file operations were lost.** Watcher events that arrived while a copy, move or delete was running
  were discarded when the watcher resumed. A folder extracted from a zip during an import never appeared.
- **Endless rescans.** Each watcher event cancelled the scan already running, so a steady stream of external changes
  (Explorer copying a large pack) restarted the scanner indefinitely and the view never updated. Watcher scans now
  coalesce.
- **Watches died for good.** A deleted root, an unplugged drive or a `WAIT_FAILED` dropped its watch for the rest of
  the session. A Source that was missing at startup was never watched at all. Roots are now health-checked and re-armed
  with backoff, and reconnecting a drive is picked up automatically.
- **The view jumped to a different folder after a rescan.** FolderIds are positional, so adding a sibling folder
  renumbered them. Navigation now follows the folder by path, falling back to the nearest surviving ancestor.
- **Indexing gaps were invisible.** Unreadable folders, skipped links and depth-limited folders are now recorded
  (`ScanDiagnostics`), summarised in the status bar and listed in *Actions → Library Health*.

### Fixed — slow loading

- **Each thumbnail batch deep-copied the entire index on the GUI thread.** Decoded metadata is now refined in place
  through relaxed atomics: about 7.6 ms → under 0.01 ms per batch on a 20,000-asset library.
- **The folder tree was rebuilt from scratch on every click.** It now updates counts, icons and selection in place, and
  only rebuilds when the folder structure changes. Expansion and scroll position are preserved, and the other sidebar
  sections are rebuilt only when their content changes. Folder-click logic: about 9.9 ms → 5.3 ms.
- **`projects.json` was rewritten (with `FlushFileBuffers`) on every folder click.** Navigation state is now saved after
  1.5 s of inactivity and on exit.
- **Header probing blocked the GUI thread.** Only the first 256 files were probed during a scan. Any
  dimension/alpha/orientation filter then probed every remaining file synchronously on the GUI thread on every refresh,
  and files whose probe failed were re-probed forever. Probing now runs on the background `HeaderProbeService`.
- **Scrolling slowed down at the bottom of large folders.** The thumbnail request pass walked every row from the top on
  each scroll tick; it now binary-searches the first visible row.
- **JPEG dimensions were missing for most camera/editor exports.** The frame header was only searched for in the first
  4 KB, which misses files with large EXIF/XMP/ICC blocks. Segments are now followed with seeks.
- **Large atlases showed as *Unsupported*.** A fixed 128 MB per-image allocation limit rejected anything over about
  5800×5800. Decoding now runs under a shared 768 MB memory budget instead.
- **Thumbnails were blurry on HiDPI displays.** The decode size now accounts for the device pixel ratio.
- **Inspector previews waited behind every visible grid cell.** They now have the highest priority.

### Fixed — other

- Name sorting is natural (`frame_2` before `frame_10`).
- CSV export neutralises formula-injection cells (`=`, `+`, `-`, `@`).
- Unknown formats no longer display as "PNG".
- The inspector no longer shows "Probing…" forever for files without readable dimensions.
- `CopyFile2` is resolved at run time, with a `CopyFileExW` fallback.

### Architecture

- **Persistent library cache** (`cache/library_cache.db`): thumbnails, dimensions, alpha, perceptual hash and dominant
  colour, keyed so they invalidate themselves when a file changes. The cache has an LRU size cap (512 MB), writes in
  batches from a background thread, and rebuilds itself if corrupted. On a second launch, thumbnails come from the cache
  and nothing is decoded again.
- **Incremental reconciliation** (`IncrementalScanner`): watcher events re-list only the affected folders and walk only
  new subtrees. A one-file change touches 1 folder instead of all of them. Overflow, root changes and unlisted folders
  fall back to a full scan.
- **Parallel directory scanner** with deterministic output: about 35% faster on 2 cores (20,000 files).
- **Background header probing** (`HeaderProbeService`): cache first, then file. Cloud placeholders are never read.
- **Cloud awareness:** online-only OneDrive files are indexed, shown with a cloud placeholder, and never downloaded by
  scrolling. They are fetched only when opened in Quick Look or the inspector.
- **Diagnostics:** a rotating log (`logs/pixeltrunk.log`, 2 MB × 3) and crash minidumps (`logs/crash-*.dmp`).
- **Single version source:** `project(VERSION)` generates `pixeltrunk_version.h`, which the window title, About dialog,
  VERSIONINFO and packaging all read.
- **CI:** GitHub Actions builds with MSVC 2022 and Qt 6.8.3 and runs every CTest suite.
- **MinGW-w64** is supported for test and cross builds. Release builds still use MSVC.

### Added

- **Quick Look** (Space or double-click): pixel-perfect 1×/2×/4×/8× nearest-neighbour zoom and fit; checker, dark,
  light or custom backgrounds; pan and wheel zoom; Left/Right to step through the grid; animated GIF playback; and a
  sprite-sheet animator with frame-size guessing, FPS control and trailing-blank-frame trimming.
- **Find visually similar:** a 64-bit perceptual hash (dHash) per image, ranked by distance. Fingerprints are computed in
  the background and cached.
- **Search query language** in the existing search box: `w>64`, `h<=32`, `dim:32x32`, `size>100kb`, `ext:png,webp`,
  `#tag`, `tag:ui`, `in:characters`, `is:fav`, `is:alpha`, `is:opaque`, `is:square`, `is:landscape`, `is:portrait`,
  `is:cloud`, `is:broken`, `color:red`, `color:#3a7bd5`, `-exclude`, and `"quoted phrases"`. Plain text works exactly as
  before.
- **Pack info & licence** per Source pack (creator, version, URL, licence, exact credit line, notes).
- **Provenance:** files copied into the Workspace remember their Source file. Provenance survives renames, moves and
  Source reconnects. *Show Original in Source* jumps to the original.
- **Credits export** (Markdown, plain text or CSV) for the selection or the whole Workspace. Assets are grouped by pack,
  each with its licence and credit line, and anything that can't be attributed is listed under *Needs review*.
- **Copy Reference:** full path, project-relative path, Godot `res://` path (relative to `project.godot`), or credit
  line. `Ctrl+Shift+C` copies the relative path.
- **Open in Default App** (`Ctrl+Enter`) and **Show in Explorer** in the context menu.
- **Library Health** dialog: unreadable folders, skipped links, unavailable roots, broken images, cloud files and cache
  statistics, with Rescan, Clear Cache and Open Log Folder actions.
- **TGA support** through a built-in, bounds-checked decoder covering image types 1/2/3/9/10/11 (RLE and colour-mapped),
  fuzz-tested. Qt's TGA plugin is not used because it rejects most real game textures.

### Data compatibility

- The metadata schema moves to **v3**, adding the `source_packs` and `asset_origins` tables. The change is purely
  additive: v1.0 builds open v3 databases unchanged, and v3 backups restore in v1.0 (the new tables are ignored).
  v1 and v2 backups restore into v1.1 and are migrated forward.

### Tests

- Two new suites: `test_regressions` (one test per fixed defect) and `test_features`. Eight CTest suites in total.
