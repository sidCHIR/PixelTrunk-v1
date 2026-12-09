# Changelog

## 2.6.2 — 2026-12-09

A stability release from a full end-to-end QA pass: every file parser was fuzzed with damaged files under
AddressSanitizer, the app was driven through a complete project journey, and failure cases (full disk, read-only
folder, unplugged drive, switching projects mid-scan) were tested on purpose.

### Fixed

- **Damaged files could crash the app.** Fuzzing found crashes or memory errors in the glTF/GLB, FBX, OGG, FLAC and
  .blend readers (out-of-bounds reads, multi-gigabyte allocations from corrupt headers, integer overflows,
  misaligned data). Each one now fails cleanly with a "file is damaged" message. Representative crashing inputs are kept as a
  regression test (`fuzz_regressions`).
- **No single bad file can take the app down any more.** Thumbnails, previews, Quick Look, model and audio facts now
  turn out-of-memory and other unexpected errors into an ordinary "can't preview" instead of closing PixelTrunk.
- **Backups are now verifiable.** Each backup records a SHA-256 checksum for every file and whether it completed.
  Restore checks every file against it, reports damaged or missing files by name, and never says "restored" when
  something failed. Restore runs in the background with progress instead of freezing the window.
- **Copy/move failures now say why.** "Copied 0 file(s)" became e.g. "Nothing was copied to 'Sprites': the
  destination is read-only". A paste that can't fit is refused before it starts, with the space needed and free.
- **Small windows.** Below ~1100 px the type chips fold into one "All types ▾" menu, Starred/Filters show icons, and
  the stat cards step aside so the folder name is never clipped.
- **Linux packages run on far more systems.** 2.6.1 and the first 2.6.2 Linux build only started on Ubuntu 24.04 and
  newer ("libldap.so.2: cannot open shared object file" on 22.04). Linux packages are now built on Ubuntu 20.04 with
  Qt 6.8 by CI and checked to start on Ubuntu 20.04/22.04/24.04, Debian 12, Fedora 41 and Arch.
- Folder scans and the recovery journal no longer stop on a folder that disappears mid-scan, or on file names
  outside the system code page (Windows).

### Measured (Release build, 46,700-file library)

Window ready ~0.1 s · index 0.48 s (reopen 0.37 s) · first screen of thumbnails ready with the grid · search
~10 ms after typing stops · idle CPU ~1 % · memory ~165–200 MB.

## 2.6.1 — 2026-12-08

### Fixed

- **Mini browser showed blank tiles (Pro).** Its thumbnails were never loaded: every tile starts with a placeholder
  icon, which the loader mistook for a finished thumbnail, and the first batch was requested before the window was
  laid out. Thumbnails now load as soon as the mini browser opens, when it is resized and while scrolling; files that
  can't be previewed show a neutral icon. Covered by a new test.

## 2.6.0 — 2026-12-07

### New: Blender files in Unreal Engine (Pro)

- **Convert for Unreal Engine…** on `.blend` files (right-click, the command bar, or simply Send to Engine with an
  Unreal project linked: `.blend` files are converted on the way in, everything else is copied as before).
- Uses the Blender installed on your computer (2.80 or newer), found automatically in Program Files, Steam, the PATH,
  Snap, Flatpak, `/opt` or your home folder, or located once by hand.
- Output follows Unreal's requirements: metres to centimetres at scale 1, per-face smoothing groups, modifiers
  applied, Blender's own triangulation with tangents, one mesh per object with its pivot at the object's origin
  (or the whole file as one), `UCX_`/`UBX_`/`USP_`/`UCP_` collision kept with its mesh, rigs without leaf bones or an
  extra root bone and with every action as its own animation, embedded textures, and `SM_`/`SK_` names.
- Destinations: straight into the linked Unreal project (your rename rule and folder structure apply), the
  Workspace's "Unreal exports" folder, or any folder.
- A report lists every mesh (static or skeletal, triangles, animations, collision) and what to fix before importing:
  missing UVs, mirrored objects, non-Principled materials, missing textures, very dense meshes (Nanite hint).
- Safe by default: Blender runs hidden, with factory settings and auto-run scripts disabled, so scripts inside
  downloaded `.blend` files never run. Your `.blend` files are never modified.
- Guide: `docs/BLENDER_TO_UNREAL.md`.

## 2.5.1 — 2026-12-07

### Polished

- **Progress windows** (online backup, drive downloads, Smart Search model download) now match the rest of the app:
  a clear headline, the current file on one line (long names are shortened in the middle, so the window never
  stretches), a slim bar with "x of y" and the percentage beside it, and a Cancel that says "Cancelling…" while the
  job stops safely. The cut-off window title and the "%" squeezed into the bar are gone.
- **Browse Online Drive:** the folder path is now a row of clickable steps under the drive picker. Deep paths no
  longer widen the window: middle folders fold into a "…" menu and long names are shortened. Loading, empty folders
  and errors show a centred message (with "Try again") instead of a blank list; the footer counts folders and files.
- **Collections in the Inspector:** the empty drop-down and grey "Assign" button are replaced by a "+ Add to
  collection" chip with a menu of your collections (ticked = already in, click to take it out) and
  "New collection…", which creates one and adds the selection in one step.
- **Name prompts** (new folder, collection, saved search, tag, release, renames, export profile, animation clip) use
  PixelTrunk's own prompt: a headline, one sentence on what happens, a roomy field with an example, and a button that
  names the action and stays disabled until you type something. The remaining system message boxes are now themed
  notices.
- Adding a tag from the grid accepts several at once, separated by commas.

## 2.5.0 — 2026-12-07

### New: Linux and handheld edition

- **Native Linux builds** of Free and Pro for 64-bit desktops (Ubuntu 22.04+, Fedora, Arch, SteamOS 3 and similar),
  shipped as a portable folder with its own Qt: unpack, run `./PixelTrunk`, or `./install.sh` for a menu entry.
  Everything works as on Windows, including 3D previews, the command bar, online drives and (Pro) Smart Search.
- Data folder follows Linux convention: `~/.local/share/PixelTrunk`.
- **Handheld and small-screen layout:** on screens under 1440 × 900 (Steam Deck 1280 × 800, small laptops)
  PixelTrunk opens maximised with a narrower sidebar and inspector; elsewhere it opens centred.

### Fixed

- The mini browser's hotkey couldn't close it on Wayland, where apps can't take focus by themselves.
- On Linux, linked (symlinked) folders weren't listed among the folders the scanner skips.
- Monospace labels fell back to a generic font with Qt versions before 6.5.
- Tests run on both systems; two stress tests no longer rely on thread-safety that older Qt lacks.

## 2.4.1 — 2026-12-07

- **Google Drive and Dropbox sign-in work out of the box:** releases ship PixelTrunk's own app registrations, so users
  click *Sign in*, log in on Google's or Dropbox's page and press Allow. Dropbox uses an app folder
  (`Dropbox/Apps/PixelTrunk`), so PixelTrunk can't see the rest of the user's Dropbox.
- Fixed: Dropbox sign-in sent its return address with a trailing slash, which Dropbox rejects as a mismatch.
- OneDrive is paused: its card is hidden until PixelTrunk has a Microsoft app registration.

## 2.4.0 — 2026-12-06

### New look (the design we settled on)

- Flat graphite / OLED / paper themes with the lime accent, Geist type and the pixel **PIXELTRUNK** wordmark.
- Header trimmed to what you use constantly: undo, mini browser, project switcher (with a coloured initials badge),
  more actions and appearance.
- Library header: a small path (`Workspace / Characters`), a large title with the item count, and a strip with
  2D sprites, 3D models and total size. Type chips (All, Sprites, 3D models, Audio, Fonts) replace the type drop-down;
  exact formats moved into *Filters*.
- Tiles are just the rounded preview with its name; selection is an accent ring. The inspector's **Send to engine**
  button is the big accent button from the design.

### Command bar (Ctrl+K)

- A floating bar at the bottom of the library: type to search, or type **/** (or press **Commands**, or Ctrl+/) to
  find and run any action. Each command has a one-line plain explanation. **Import** copies files into the open folder.
- The Actions menu (now the ⋯ button) is short: *All commands* plus seven groups (Files, Find, Organise, Export &
  credits, Release & review, Backup & online drives, PixelTrunk), each item with a tooltip saying what it does.
- Smart search moved to Ctrl+Shift+K; F1 opens Help.

### Online drives: sign-in is one click for users

- PixelTrunk reads drive app IDs from a `cloud_apps.json` shipped next to the program, so a release that includes it
  needs nothing from users except **Sign in with Google Drive / Dropbox / OneDrive** in the browser.
- Google sign-in asks only for `drive.file` (non-sensitive): no restricted-scope security assessment is needed to
  publish. PixelTrunk sees the backups it uploaded, on any PC.
- The app-key setup moved to a small *Developer: app keys…* link; users no longer see client IDs.

### Fixed

- The empty-folder message was cut off mid-sentence and its icon was a stray line.
- "Pack Info & License" showed as "Pack Info _License" in menus.

## 2.3.1 — 2026-12-06

### Fixed

- **Mini browser:** the close button was invisible (the font had no ✕ glyph) and thumbnails showed as thin strips
  (list cells were sized before thumbnails arrived). Now a drawn close icon and correctly sized cells; the window is a
  rounded card with a soft shadow and can be dragged by its title row.
- **"Back up here" looked clickable when it wasn't:** disabled primary buttons now look disabled.
- **Signing in:** a provider that wasn't set up only said "Not set up in this build". Now **Connect…** opens an in-app
  setup: the exact steps for that provider, a button to its developer console, the redirect addresses to copy, and
  fields for the IDs. Saving writes `cloud_apps.json` and starts the browser sign-in right away — no rebuild needed.
- Button labels with "&" ("Save & Close") showed an underscore.

### New — a finished look for every dialog

- All dialogs now share one design: a rounded card with a soft shadow, PixelTrunk's own title row with the logo, the
  title and a clear close button (red on hover), drag-to-move, a resize grip on resizable dialogs, and comfortable
  padding. Message boxes get PixelTrunk's warning / info badges instead of the system icon.
- **Online Drives** is redesigned: one card per provider with its badge, a status pill (*Needs setup*, *Not signed in*,
  *Connected*), the signed-in account, and only the actions that make sense in that state.
- **Browse Online Drive** shows a proper empty state with a *Connect a Drive…* button until a drive is connected,
  folder icons in the file list and an icon-only *Up* button.
- New styles for radio buttons, lists, tables, headers, spin boxes, cards and status pills, in all three themes.

### Distribution

- `docs/DISTRIBUTION.md` explains the "Windows protected your PC" warning and the ways to remove it. Every zip now has
  a `store` folder (MSIX manifest, logos, `build_msix.ps1`) for the free Microsoft Store route, where the Store signs the
  app, and `scripts/sign_windows.sh` signs zip releases once you have a certificate.

## 2.3.0 — 2026-12-06

### New — Smart search, offline visual and text search (H11, Pro)

- *Actions → Smart Search* (`Ctrl+K`): describe an asset in words ("blue potion bottle with a cork") or drop / pick a
  reference picture, and the library is ranked by how well each asset matches. *Right-click → Find Similar (Smart
  Search)* finds assets that look like the selected one. Results show thumbnails, open in the library on double-click
  and drag straight into an engine or a folder.
- Runs entirely on this PC: OpenAI's CLIP ViT-B/32 (int8 ONNX) through ONNX Runtime. The model is an optional
  one-time download (about 150 MB) from inside the app, or installed from files for offline PCs (*Use Model Files…*).
- Background indexing of images and 3D models (audio and fonts are skipped), only new or edited files, pause /
  resume, saved per project (about 0.5 KB per asset).
- Tuned for pixel art: whole-pixel enlargement of small sprites, padding instead of cropping, transparent
  backgrounds on light grey, and each text query averaged over three game-art phrasings.
- **Check Relevance…** measures precision@10 on your own library, using your tags as ground truth, next to the
  random baseline.
- ONNX Runtime is loaded at run time: PixelTrunk starts and works normally without it. Pro ships `onnxruntime.dll`
  and the Visual C++ runtime it needs. See `docs/SMART_SEARCH.md`.
- Tests: `test_smart` (8 tests): the tokenizer against OpenAI's reference ids, pixel-art preparation, ONNX Runtime
  sessions, the vector store, indexing (pause, restart, edits), search, the relevance check and the dialog. The models
  used in tests are tiny stand-ins with CLIP's inputs and outputs, so they test the pipeline, not CLIP's accuracy.

## 2.2.1 — 2026-12-06

### Fixed — Blender files were invisible

`.blend` files weren't indexed at all, so a Blender scene in a project folder didn't show up in PixelTrunk.

- **Blender scenes are now 3D models:** indexed, searchable (`ext:blend`, `is:3d`, *Blender (.blend)* in the type
  filter), with a rendered thumbnail, the Quick Look turntable, wireframe view and Inspector facts (Blender version,
  triangles, vertices, meshes, materials, actions). No Blender installation is needed.
- Read directly from the file: Blender 2.63 to 5.x mesh layouts (MVert/MPoly, named attribute layers, Blender 5's
  AttributeStorage), object location/rotation/scale and parents, material viewport colours per face. Plain, gzip and
  zstd-compressed files, including Blender 5's new file header.
- Not evaluated: modifiers (subdivision, mirror, booleans…), curves, text, metaballs and geometry nodes. A file with
  no readable mesh shows the preview Blender saved inside it instead of an error.
- Sending a `.blend` to Godot or Unity works as before (both import .blend through Blender); Unreal can't import
  .blend, so it is reported and left out.
- Damaged files are refused cleanly (bounds-checked reader, fuzzed in the tests). New third-party code: the zstd
  decoder (BSD).
- Tests: `test_blend` (9 tests) with fixtures saved by Blender 4.2 and 5.3.

## 2.2.0 — 2026-12-06

Finishes the partly built items from the 45-feature plan and the engine and cloud gaps.

### Credits and licences (B1)

- **Licence file per pack:** *Pack Info & License* has a *Licence file* row (Browse / Open). PixelTrunk suggests one
  it finds in the pack (`LICENSE`, `License.txt`, `COPYING`, `*license*`). It is listed in exported credits.
- **Per-asset exceptions:** *right-click → Credits for This Asset…* sets a creator, licence or credit line for one
  file; empty fields keep the pack's values (shown as hints). Exceptions follow renames and moves, appear in credits
  exports, *Copy Credit Line*, *Missing credits* and the release audit, and *Use Pack Credits* removes them.
- Metadata schema v5 (additive; older databases upgrade automatically).

### Sprite-sheet player (N1)

- Quick Look's sheet bar gains **Gap** and **Margin**, a **scrub slider** (drag through the frames, `,` / `.` step one
  frame) and a **Loop** switch (`L`); with Loop off a clip plays once and stops on its last frame. Saved clips remember
  gap and margin.

### Palette search (N7)

- Every image now records how many distinct opaque colours it has. Search `colors<=16`, `colors:4`, `palette>32`
  (255 means "255 or more"). The thumbnail cache is rebuilt once after updating so every image gets measured.

### Export profiles (N9)

- *Actions → Export Profiles…* (`Ctrl+Alt+X`): named profiles of rules such as "`in:ui` → `Game/assets/ui`, rename
  `ico_{name}`, replace" and "`ext:png` → `Game/assets/art`, keep folders, skip existing". Each asset goes to the first
  rule that matches it. **Preview** shows exactly what would be written; **Run** reports every file written, skipped
  or failed. Profiles are saved per project.

### Export preview (H4)

- The Export dialog has **Preview…**: the destination as a folder tree with every file, which ones are dependencies of a
  model or scene, which are converted to PNG, which get " (2)" because the name is taken, and every referenced file
  that is missing. Nothing is written until you press Export.

### Background indexing you control (N14)

- While file details are read in the background the status bar shows *Indexing · N left* with **Pause / Resume** and
  **Stop**. Stop keeps what is already indexed, and Resume picks up exactly the files that are left (or restarts a
  stopped folder scan).
- **Offline folders:** a Source or Workspace that can't be reached (unplugged drive, network share, cloud app offline)
  shows *⚠ N folder(s) offline* in the status bar with the paths. Tags, notes and credits are kept, and PixelTrunk
  re-indexes automatically as soon as the folder is back.

### Online drives: browse, download, restore (Pro)

- *Actions → Browse Online Drive…*: open folders in Google Drive, Dropbox or OneDrive, select files or whole folders and
  **Download into Workspace** (into the open folder, keeping sub-folders, never overwriting). Large downloads stream to
  disk with progress and cancel.
- **Restore from the cloud:** a folder holding a PixelTrunk backup shows **Restore This Backup**; it is downloaded and
  the normal restore runs.
- Cloud names are sanitised (no `..`, separators or reserved names), and OneDrive's pre-signed download links never
  receive your sign-in token.
- New permissions: Dropbox `files.content.read` and `files.metadata.read`, Google `drive.readonly`. Sign out and in
  once. See `docs/ONLINE_BACKUP_SETUP.md` (Google's `drive.readonly` needs verification for public releases).

### Unity and Unreal animations (Pro)

- *Tools → Sheet to Animation (Godot, Unity, Unreal)…* (was *Godot SpriteFrames*):
  - **Unity:** slices the sheet into sprites in its `.meta` (Sprite Mode Multiple, point filter, no compression; an
    existing GUID is kept so references survive) and writes one **AnimationClip** (`.anim`) per clip, with its FPS and
    loop setting. Drag a clip onto a GameObject with a SpriteRenderer.
  - **Unreal:** writes a **Paper2D sprite sheet** (`.paper2dsprites`) next to the sheet; importing it creates one
    Sprite per frame named `<clip>_00…`, ready for *Create Flipbook*.
  - The sheet is copied into the chosen Unity/Unreal folder if it isn't there yet; the default is the linked project's
    import folder.

### Tests

- New `test_v4` (16 tests): schema v5 and overrides through renames and folder moves, credits with overrides,
  licence-file detection, palette measurement and search, scrubbing and play-once, export plans, export profiles
  (routing, renaming, keep-both / replace / skip, persistence), pausing and resuming indexing, offline roots, Unity
  meta and clips, Paper2D JSON, and browsing / downloading / redirects / cancel for all three online drives against a
  local mock server.

## 2.1.0 — 2026-12-06

### Editions: Free and Pro

PixelTrunk now builds as two editions from one code base (`-DPIXELTRUNK_EDITION=FREE` or `PRO`, default `PRO`).

| | Free | Pro |
|---|---|---|
| Asset organization (projects, Sources, Workspace, tags, collections, search, batch rename, undo) | ✓ | ✓ |
| Workbench UI, themes, fonts | ✓ | ✓ |
| 3D model previews (GLB, glTF, FBX, OBJ) | ✓ | ✓ |
| Audio previews (WAV, OGG, MP3, FLAC) | ✓ | ✓ |
| Extra game formats (PSD, Aseprite, DDS, QOI, SVG, TIFF, ICO) | ✓ | ✓ |
| Importing, and exporting to a folder or ZIP | ✓ | ✓ |
| Godot, Unity and Unreal integration; sending assets into engine projects | | ✓ |
| Floating mini browser (`Ctrl+Alt+Space` from any app) | | ✓ |
| Drag-and-drop onto engines, collections and the tray | | ✓ |
| Engine sync (manual and automatic) | | ✓ |
| Online backup to Google Drive, Dropbox or OneDrive (sign in through the browser) | | ✓ |

In Free, Pro features stay visible but explain themselves ("Available in PixelTrunk Pro") instead of disappearing
without a word. The window title shows the edition.

### New — more game-development formats

- **Photoshop (`.psd`)**: the flattened composite, 8- and 16-bit, RGB or grayscale, raw or RLE.
- **Aseprite (`.ase`, `.aseprite`)**: every frame is composited from its visible layers (RGBA, grayscale, indexed,
  linked and compressed cels); Quick Look plays the animation at the file's own frame timings.
- **DirectDraw Surface (`.dds`)**: BC1/DXT1, BC2/DXT3, BC3/DXT5 (classic and DX10 headers) and uncompressed 24/32-bit.
- **QOI**, **SVG**, **TIFF** and **ICO**. TIFF and DDS are also accepted by the engine senders where the engine imports them.
- All decoders are bounds-checked, refuse images over 16384 px and never crash on damaged files (fuzzed in the tests).

### New — standard importing and exporting

- **Export** (`Ctrl+Shift+X`, *Actions* or *Tools → Export (Folder or ZIP)…*): copy the selection to a folder or a
  `.zip`, keeping or flattening folders, optionally converting PSD/DDS/Aseprite/TGA/QOI to PNG, bringing glTF buffers
  and OBJ materials and textures along, and writing `CREDITS.md`. A folder export never overwrites existing files.

### New — Pro workflow

- **Floating mini browser**: a small always-on-top window (header button, `Ctrl+Shift+Space`, or `Ctrl+Alt+Space`
  even while the engine has focus) with search, type filter and thumbnails. Drag files straight into Godot, Unity,
  Unreal or Explorer, or press *Send* to copy them into the default engine project.
- **Drag-and-drop workflows**: drop files from Explorer or the grid onto an engine in the sidebar to send them, onto a
  collection to add them, or onto the tray button to collect them.
- **Engine sync**: every send is remembered. *Sync now* (engine menu) pushes edited assets into the engine; *Auto-sync*
  does it a moment after you save. Files edited inside the engine are never overwritten: *Sync status* lists them so
  you can pull the engine's version back or keep yours. Copies go through a temp-file swap so the editor never imports
  a half-written file.
- **Online backup** (*Actions → Online Backup…*): sign in to Google Drive, Dropbox or OneDrive in your browser
  (OAuth 2.0 with PKCE and a one-time loopback redirect: PixelTrunk never sees the password). Tokens are encrypted with
  Windows DPAPI for your Windows user. Backups go to `PixelTrunk Backups/<project>/` using resumable, chunked uploads
  (8 MB chunks), with progress and cancel. Each provider needs an app registration first: see
  `docs/ONLINE_BACKUP_SETUP.md`.

### Packaging

- The package now carries the Qt Schannel TLS backend (`plugins/tls/qschannelbackend.dll`), needed for HTTPS, and the
  SVG and TIFF image plugins.

### Tests

- New `test_v3` (25 tests): every new decoder plus damaged-file fuzzing, the Schannel TLS backend, export to folder and ZIP, engine sync through
  all states, edition gating, the floating browser, the RFC 7636 PKCE test vector, auth URLs, token parsing, DPAPI
  round trips and Dropbox / OneDrive / Google Drive uploads (small and chunked), token refresh, errors and cancel
  against a local mock HTTP server.

## 2.0.0 — 2026-12-05

### New — game engines (Godot, Unity, Unreal)

- **Link engine projects.** *Library → Engines → +* (or the hint button) links a folder holding `project.godot`, a
  `.uproject`, or Unity's `Assets` + `ProjectSettings`. PixelTrunk reads the game name and engine version
  (e.g. *Slime Quest · Godot 4.3*, *Neon Drift · Unity 6000.0.23f1*, *Tiny · Unreal 5.4*).
- **Send to engine** (`Ctrl+E`, the Inspector's primary button, the selection bar, or *right-click → Send to Engine*).
  Copies the selection into the engine's import folder (`assets/`, `Assets/PixelTrunk/`, `Content/PixelTrunk/` by
  default), keeping or flattening folders. Existing files are replaced in place by default, so Godot UIDs and Unity
  `.meta` GUIDs stay valid; *Keep both* and *Skip* are available. Files arrive through a temp-file swap, so an editor
  never imports a half-written file. File types an engine can't import are left out and reported.
- **Engine paths on the clipboard.** After a send, `res://…`, `Assets/…` or `/Game/…` paths for the copied files are
  on the clipboard.
- Per-engine settings (import folder, layout, collisions, default engine) are stored in `engine_links.json`.

### New — 3D models

- **GLB, glTF, FBX and OBJ** are indexed, searched, renamed, imported and sent to engines like images.
- **Rendered thumbnails** from a built-in software rasteriser (no GPU or drivers needed), with per-material colours.
- **Quick Look turntable:** Space plays a 24-frame 360° spin, with format, triangles, materials, rig and animations.
- **Inspector facts:** triangles, vertices, size in metres, meshes, materials (PBR), textures, bones and animation names.
- **Filters:** *All types / Images (2D) / 3D models* plus per-format entries; search with `is:3d` or `is:2d`.
- Loaders: cgltf (MIT) for glTF/GLB, ufbx (MIT / public domain) for FBX/OBJ. Corrupt files are reported, never crash.

### New — cloud folders and backup (Dropbox, Google Drive, OneDrive)

- **Add a cloud folder as a Source** (*Sources → + → Add cloud folder*). PixelTrunk finds the folders that the
  Dropbox, Google Drive and OneDrive desktop apps keep in sync. There's no sign-in or API key in PixelTrunk: the
  providers' own apps do the syncing, so it stays offline-first.
- **Back up a project** (*Actions → Back up Project to Cloud or Folder…*) to a cloud folder or any folder:
  `PixelTrunk Backups/<project>/<timestamp>/` with `metadata.db`, an optional copy of the Workspace and a
  `manifest.json` listing the linked Source packs to reconnect on restore. Runs in the background and can be cancelled.

### New — Workbench interface

- **Geist and Geist Mono** fonts are bundled (SIL OFL), with sentence-case section titles and mono for paths and numbers.
- **Workbench theme:** graphite Dark, pure-black OLED, Light and System modes; four new accents (Workbench Lime, the new
  default, Signal Orange, Arcade Sky, Bubblegum). Text on accent buttons switches between dark and white automatically
  to stay readable.
- **Project switcher** in the header shows the current project and its folder; `Ctrl+1…9` jump between projects.
- **Selection bar:** selecting two or more assets shows Batch rename · Move · Tag · Send to engine · Clear.
- **+ buttons** next to *Project folders* (new folder, import files, import a folder) and *Source packs* (add folder,
  add cloud folder).
- **Workspace / Sources switch** now lists Workspace first.
- **Grid uses the full width:** cards are spread evenly instead of leaving an empty strip on the right.
- **"This folder / All assets"** labels no longer clip.

### New — batch rename patterns

- Patterns with clickable tokens: `{name}` `{n}` `{n:03}` `{w}x{h}` `{folder}` `{date}`, plus find & replace, letter
  case (lower, UPPER, snake_case, kebab-case), a start number and saved patterns. A plain prefix still works exactly as
  in v1 (`Dungeon_Enemy` → `Dungeon_Enemy_001.png`). Clashes are flagged before anything changes; Ctrl+Z undoes.

### New — file info in the Inspector

- **Full path and relative path** rows, each with its own copy button. *Appearance → File info → Show path as:
  Full / Relative / Both* (v1's relative-path switch migrates automatically).
- Optional **modified date** and **SHA-256 hash** (computed in the background and cached), and a file-size switch.

### New — wave 1 of the 45-feature plan

- **B4 Compare side by side** (*right-click → Tools*): 2–4 assets at one shared zoom (1–16×, nearest-neighbour) on the
  same background (dark/light checker, magenta, grass).
- **B6 Copy Reference → Original Source Path** for Workspace copies.
- **B7 Recently used:** *Library → Recently used* lists recently viewed (Quick Look / opened), imported and
  exported (sent to an engine, contact sheets) assets, newest first.
- **B8 Selection tray:** `Ctrl+T` collects the selection while you move between folders and searches; the *Tray (n)*
  button in the status bar shows the tray, saves it as a collection or clears it.
- **B9 Asset notes:** a *Notes* box in the Inspector; notes are saved automatically, follow renames and moves, and plain
  search finds them.
- **B11 Contact sheets:** a labelled PNG overview of the selection (or the whole view) at one scale, integer-scaled for
  pixel art; 3D models are rendered in.
- **B13 Tag cleanup** (*Actions → Clean Up Tags*): rename or merge tags with counts shown first; saved searches that use
  the old tag are updated.
- **N10 Credits** already exports Markdown, plain text and CSV.
- **N15 Validation rules** (*Actions → Validate Assets*): reusable rules for format, exact or maximum size, transparency,
  power of two, file size and a file-name pattern; every failing file is listed with the rule it breaks. Two starter
  rules are included.
- **H2 Godot SpriteFrames** (*Tools → Godot SpriteFrames from Sheet*): frame size, spacing, margin and named clips with
  FPS and looping are written as a `.tres` you can drop onto an AnimatedSprite2D.
- **H5 Atlas builder** (*Tools → Build Atlas*): padding, edge extrusion, power-of-two, trimming and a size limit, with a
  live preview. Output (PNG + TexturePacker-style JSON) is deterministic, so unchanged inputs rebuild byte for byte.
- **H14 Nine-slice tester** (*Tools → Nine-slice Tester*): set the margins, resize live (stretch or tile the centre) and
  copy Godot NinePatchRect settings or JSON.
- **Missing credits** smart list: Workspace assets whose creator or licence is unknown.
- Metadata schema v4 (notes, recently used); older databases upgrade automatically.

### New — wave 2

- **N3 Audio:** WAV, OGG, MP3 and FLAC are indexed with waveform thumbnails. Space opens a listening window: it plays
  straight away, Space stops/starts, L loops, ←/→ step through the sounds in the view, clicking the waveform plays from
  that point. Inspector shows length, sample rate and channels. Filter *Audio* or search `is:audio`.
- **N4 Fonts:** TTF and OTF are indexed with "Aa" specimens. Space opens a font preview: type game text (e.g.
  `HP 100/100 • ₹50`) and see it at 8–72 px; characters the font lacks are shown as □ and listed. Search `is:font`.
- **N5 ZIP packs** (*Actions → Browse a ZIP Pack*): see the archive tree, preview images, tick only what you need and
  import it with or without its folders. Unsafe paths ("zip slip") are refused and nothing is ever overwritten.
- **N1 Named clips** in Quick Look's sprite-sheet mode: *Save clip…* (`walk 0-5`) and pick a clip to play just those
  frames at its own FPS; clips are remembered per sheet.
- **N2 Tileset test canvas** (*Tools → Tileset Test Canvas*): paint a small map with the tiles, fill it with one tile to
  spot seams, toggle the grid, zoom, save the map as PNG.
- **N8 Rules** (*Actions → Organise with Rules*): "if the folder contains *Footsteps*, tag #sfx", "if the type is audio,
  add to collection *SFX*". Preview shows how many assets match and a sample before you apply; rules are saved per project.
- **N9 Naming rule on export:** each engine link can rename files as they are sent (e.g. `spr_{name}`).
- **N11 External editors:** *Tools → Open in Editor* (`Ctrl+Shift+E`) remembers an editor per file type (Aseprite,
  Krita, Blender…); the thumbnail refreshes when you save. The Inspector's *Original* row says whether a Workspace copy
  is unchanged or edited since it was imported from its Source.
- **N12 Search all projects** (*Actions*): find files by name, `#tag` or note across every project; double-click opens
  the project and shows the file.
- **B5 Import summary:** before an import, see new files, name clashes, size and free disk space, then keep both, skip
  clashes or cancel.
- **B10 Game backdrop** in Quick Look: preview a sprite over a screenshot of your game.
- **B15 Restore a backup** (*Actions → Restore Project from Backup*): restores the Workspace into a folder you choose,
  recreates the project with its tags, notes and credits (paths rewritten to the new location) and lists any Source
  packs that need reconnecting.
- Libraries: miniz (ZIP), stb_vorbis, dr_wav, dr_mp3, dr_flac (all MIT / public domain).

### New — wave 3

- **H1 Source pack updates** (*Actions → Review a Source Pack Update*): compare the installed pack with its new version.
  Files you never edited are updated automatically; files where both you and the creator changed something are flagged
  as conflicts with a side-by-side view (installed / new / yours). Optionally re-points the Source at the new folder.
- **H3 Where is this used?** (*Tools*, Godot): scans scenes, resources and scripts for `res://` and `uid://` references.
  Scripts that build paths at runtime are listed as "unknown" rather than guessed.
- **H4 Dependencies on export:** sending a `.gltf` brings its `.bin` and textures, an `.obj` its `.mtl` and texture maps,
  a Godot `.tres`/`.tscn` its resources; missing ones are reported.
- **H6 Variants** (*Tools → Make Variant*): pixel-perfect 2–8× scale, trim, outline and exact palette swaps. The original
  is never touched; *Actions → Rebuild Variants* regenerates any variant whose source changed.
- **H7 Version history** (*Tools → Version History*, `Ctrl+Shift+H`): save labelled local versions, compare any version
  with the current file (side by side + changed pixels highlighted) and restore as a new file.
- **H8 Releases** (*Actions → Record / Verify Release*): record every Workspace file with its SHA-256, origin and engine
  settings; verify later, on any PC, that exactly those files are present.
- **H9 Release audit** (*Actions → Release Audit*): one table of Workspace assets with engine usage, credits, changes since
  import and readability, sorted by what needs attention; export as Markdown.
- **H10 Command line:** `pixeltrunk-cli.exe` runs scan, validate, atlas, credits, release record/verify and godot-usage,
  with `--json` output and exit codes for build scripts.
- **H12 Review packages:** *Tools → Export Review Package* writes a `.ptreview` file; a teammate opens it
  (*Actions → Open Review Package*), stars and comments, and sends back a small `.ptfeedback` file that
  *Import Review Feedback* merges into favourites, notes and a `#reviewed` tag (matched by content, so renames don't matter).
- **H13 Animation alignment** (*Tools*): onion skin of neighbouring frames, the median ground line, and frames whose feet
  jump more than the tolerance flagged.
- **3D Wireframe and UV views** in Quick Look (W / U).
- **B14 Accessibility:** clearer focus rings, screen-reader text for every asset card (name, type, size, favourite, tags)
  and accessible names on all new controls.

### Tests

- New `test_v2` suite (39 tests): rename patterns and collisions, engine detection and reference paths, send policies,
  link persistence, GLB/FBX/OBJ loading and corrupt files, rendering, scanner + search, Dropbox config parsing,
  backups, preference migration, accent contrast, fonts and the selection bar.
- Wave 1 adds notes/tags/recent persistence, atlas determinism and overlap checks, SpriteFrames output, nine-slice
  corners, validation rules and contact sheets.
- Wave 2 adds audio decoding and waveforms, font coverage, ZIP reading and zip-slip protection, rules, backup restore,
  cross-project search and export renaming.
- Wave 3 adds version history and diffs, variants, alignment, Godot usage, dependencies, releases, pack updates,
  review packages and UV layouts.
- Full suite under Wine: 117 passed, 3 skipped, 2 failed. The 2 failures are the same Wine-only cases as v1.0/v1.1
  (a locked-directory ACL and a shutdown-timing check).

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
