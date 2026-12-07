# PixelTrunk

A fast, native C++20 / Qt 6 desktop asset organizer for indie game developers.

**Official Release & Downloads:** [https://chirsid.itch.io/pixeltrunk](https://chirsid.itch.io/pixeltrunk)

## Overview

PixelTrunk is a native desktop application for **Windows and Linux** (including the Steam Deck), built with C++20, Qt 6
Widgets, and SQLite 3 for browsing, organizing, tagging, and managing game development assets.

## Editions

- **PixelTrunk Free:** asset organization, the Workbench UI, 3D model and audio previews, extra game formats (PSD,
  Aseprite, DDS, QOI, SVG, TIFF, ICO), importing, and exporting to a folder or ZIP.
- **PixelTrunk Pro** (the advanced workflow tool): everything in Free, plus Godot, Unity and Unreal integration, direct
  importing into engine projects, Blender (.blend) to Unreal conversion, Unity AnimationClips and Unreal Paper2D sheets, the floating mini browser,
  drag-and-drop onto engines and collections, engine sync, and online drives (backup, browse, download, restore).

Build either with `-DPIXELTRUNK_EDITION=FREE` or `-DPIXELTRUNK_EDITION=PRO`. Release builds ship PixelTrunk's Google Drive and Dropbox app registrations; to build your own, see [docs/ONLINE_BACKUP_SETUP.md](docs/ONLINE_BACKUP_SETUP.md).

## New in v2.6: Blender files in Unreal (Pro)

- Right-click `.blend` files → **Convert for Unreal Engine…**, or just send them to a linked Unreal project: PixelTrunk
  runs your own Blender in the background and writes FBX that Unreal imports right the first time: centimetre scale
  at scale 1, smoothing groups, applied modifiers, Blender's triangulation, one mesh per object with its own pivot,
  `UCX_` collision, rigs without leaf bones or an extra root bone, every action as an animation, embedded textures and
  `SM_`/`SK_` names. A report lists every mesh and anything to fix (no UVs, mirrored objects, missing textures …).
- Blender runs with factory settings and auto-run scripts disabled. See [docs/BLENDER_TO_UNREAL.md](docs/BLENDER_TO_UNREAL.md).

## New in v2.5: Linux and handhelds

- Native Linux builds of Free and Pro (x86_64, X11 and Wayland): unpack the `.tar.gz` and run `./PixelTrunk`;
  `./install.sh` adds it to the application menu and the Steam Deck desktop. Data lives in `~/.local/share/PixelTrunk`.
- On 1280 × 800 handhelds and small laptops PixelTrunk opens maximised with a compact layout.
- Build on Linux: `cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DPIXELTRUNK_EDITION=PRO|FREE <src> && ninja`
  (Qt 6.4+ dev packages); package with `scripts/package_linux.sh`.

## New in v2.3

- **Smart search (Pro):** describe an asset in words or show a picture; runs offline on your PC with an optional
  one-time model download. See [docs/SMART_SEARCH.md](docs/SMART_SEARCH.md).

## New in v2.2.1

- **Blender (.blend) files** show up as 3D models with rendered thumbnails and a Quick Look turntable, read directly
  from the file (Blender 2.63 to 5.x, compressed or not). No Blender install needed.

## New in v2.2

- **Credits:** licence file per pack, and per-asset credit exceptions.
- **Quick Look:** scrub slider, gap/margin and play-once for sprite sheets.
- **Search:** `colors<=16` finds small-palette art.
- **Export:** profiles that route assets to several folders in one go, and a preview of every export.
- **Indexing:** pause, stop and resume; offline folders are flagged and re-indexed when they return.
- **Pro:** browse Google Drive, Dropbox and OneDrive, download into the Workspace, restore backups from the cloud;
  Unity AnimationClips and Unreal Paper2D sprite sheets from a sprite sheet.

## New in v2.1

- **Editions:** Free and Pro, from one code base.
- **Formats:** PSD, Aseprite (animated), DDS, QOI, SVG, TIFF and ICO.
- **Export** to a folder or ZIP, with PNG conversion, dependencies and `CREDITS.md`.
- **Pro:** floating mini browser, drag-and-drop onto engines and collections, engine sync, online backup with browser sign-in.

## New in v2.0

- **Godot, Unity and Unreal integration:** link an engine project and send assets to it with `Ctrl+E`; engine paths (`res://`, `Assets/`, `/Game/`) land on the clipboard.
- **3D models:** GLB, glTF, FBX and OBJ with rendered thumbnails, a Quick Look turntable and triangle/material/rig/animation facts.
- **Dropbox, Google Drive and OneDrive:** add their synced folders as Sources and back projects up into them.
- **Workbench interface:** Geist fonts, System/Dark/OLED/Light themes with new accents, a project switcher, a multi-select action bar and a full-width grid.
- **Pattern batch rename** (`{name}_{n:03}`, `{w}x{h}`, find & replace, case) and full + relative paths with copy buttons in the Inspector.

## Command line (for build scripts)

```
pixeltrunk-cli validate Assets --rules rules.json --json      # exit 1 if any asset breaks a rule
pixeltrunk-cli atlas Assets/ui --out build/ui_atlas.png --padding 2 --trim
pixeltrunk-cli credits --project "Slime Quest" --out CREDITS.md
pixeltrunk-cli release record Workspace --name v0.3 --out v0.3.json
pixeltrunk-cli release verify v0.3.json Workspace             # exit 1 unless the files match exactly
pixeltrunk-cli godot-usage path/to/godot/project --json
```

## Highlights (v1.1)

- Fast, incremental indexing of large libraries (parallel scan, background header probing, persistent thumbnail cache, incremental change reconciliation), including OneDrive and other cloud-synced folders.
- **Quick Look** (Space): pixel-perfect zoom, background switching, sprite-sheet animation and GIF playback.
- **Find visually similar** images, colour search and a search **query language**: `w>64 h<=32 ext:png is:alpha color:red #ui -shadow`.
- **Pack licensing, provenance and credits export**: record a pack's licence once, keep track of where every Workspace file came from, and export `CREDITS.md`.
- Copy references as project-relative or Godot `res://` paths; open in the default app; Library Health report.
- PNG, JPG, WebP, BMP, GIF and TGA (including RLE and colour-mapped TGA).

See [CHANGELOG.md](CHANGELOG.md) for details.

## Repository Structure

- `src/` — Core engine (`core/`), Windows platform integration (`platform/`), and Qt 6 UI (`ui/`).
- `tests/` — Unit and integration test suites.
- `bench/` — Performance benchmark harness.
- `resources/` — Application manifest, Windows resource file, Qt resource definitions, and UI icons.
- `scripts/` — Build environment setup and release packaging scripts.
- `third_party/` — Bundled SQLite 3 amalgamation.
- `licenses/` — Third-party notices and LGPL/GPL compliance materials.
- `docs/` — Data migration, rollback, and security/licensing documentation.

## Building

See [BUILD_INSTRUCTIONS.md](BUILD_INSTRUCTIONS.md) for prerequisites, toolchain setup, and CMake build commands.

## Architecture & Documentation

- [ARCHITECTURE.md](ARCHITECTURE.md)
- [SAFETY_CONTRACTS.md](SAFETY_CONTRACTS.md)
- [PERFORMANCE_BENCHMARKS.md](PERFORMANCE_BENCHMARKS.md)
- [FEATURE_PARITY.md](FEATURE_PARITY.md)

## License

PixelTrunk is licensed under the GNU General Public License v3.0 (GPLv3).

You are free to use, study, modify and redistribute PixelTrunk under the terms of this license.

Third-party components remain subject to their respective licenses. See the `licenses/` directory for details.
