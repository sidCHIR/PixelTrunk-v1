# Indie Asset Organizer — Filesystem & Data Safety Contracts (`SAFETY_CONTRACTS.md`)

All safety invariants established through Indie Asset Organizer v0.6 → v0.9 RC6.2 are preserved as non-negotiable contracts in Project Native. Performance optimizations never weaken these guarantees.

---

## 1. Live User Data & Coexistence Isolation

1. **Isolated Default Data Directory**: Project Native stores its default configuration and metadata in `%USERPROFILE%\.indie_asset_organizer_native` (`projects.json`, `preferences_v09.json`, `metadata\<project_id>.db`), leaving `%USERPROFILE%\.indie_asset_organizer` completely untouched so the user can return to Python RC6.2 at any time.
2. **Non-Destructive Import**: Importing from v0.9 RC6.2 opens source databases in read-only mode (`SQLITE_OPEN_READONLY`) and copies snapshots into the native data directory without mutating live RC6.2 files.
3. **Cross-Process & Cross-Edition Workspace Lock**:
   - Single-instance mutex (`Local\iao_native_<sha256(data_dir + user)>`) prevents duplicate native instances sharing the same data directory across any installation path.
   - Active Workspace lock (`.<WorkspaceName>.iao-recovery\workspace.lock` via `CreateFileW` exclusive-write sharing or named kernel mutex keyed by canonical workspace path) prevents concurrent mutations by Python RC6.2 and Project Native on the same Workspace.

---

## 2. Protected Roots, Containment, and Reparse Point Refusal

1. **Protected Roots**: Neither the registered **Workspace root** nor any registered **Source root** may ever be renamed, cut, moved, hidden, managed-deleted, or sent to the Recycle Bin—enforced independently in both UI context menus/shortcuts and `FilesystemEngine` pre-flight/mutation checks.
2. **Workspace & Source Containment**:
   - Workspaces of distinct projects may never equal or contain one another.
   - No Source may equal or overlap any registered Workspace across any project.
   - Every mutation revalidates canonical path containment inside an owned project root immediately prior to executing the Win32 syscall.
3. **Strict Link & Reparse Refusal**:
   - Symbolic links, NTFS junctions, volume mount points, and any object carrying `FILE_ATTRIBUTE_REPARSE_POINT` (`0x400`) in any ancestor component, target component, or traversed folder subtree are conservatively **refused** for mutations and **skipped** during directory scanning and watching.

---

## 3. No Silent Overwrites & Filename Validation

1. **Kernel-Enforced No-Overwrite**:
   - Same-volume file/folder renames and moves use `SetFileInformationByHandle(..., FileRenameInfoEx, ...)` with `Flags = 0` (never `FILE_RENAME_FLAG_REPLACE_IF_EXISTS`) or `MoveFileExW(src, dst, 0)` (never `MOVEFILE_REPLACE_EXISTING`).
   - Cross-volume copies and staging files use `CopyFile2` with `COPY_FILE_FAIL_IF_EXISTS` / `CreateFileW(..., CREATE_NEW, ...)`.
   - Pre-flight collision checks use case-folded (`CompareStringOrdinal` / Unicode casefold) hash sets and prompt the user (`Keep Both (Rename Copy)`, `Skip Existing`, or `Cancel`, defaulting to `Cancel`).
2. **Windows Filename Validation**:
   - Rejects empty names, `.`, `..`, path separators (`\`, `/`), forbidden characters (`: * ? " < > |`), ASCII control characters (`< 32`), trailing spaces or trailing dots, UTF-16 code-unit length `> 255`, and reserved DOS/Windows device names (`CON`, `PRN`, `AUX`, `NUL`, `CLOCK$`, `CONIN$`, `CONOUT$`, `COM1`–`COM9`, `LPT1`–`LPT9`, including superscript `¹²³` variants and device names followed by extensions such as `CON.png`).
   - Source asset renames additionally require a non-empty stem and a verified supported image extension (`.png`, `.jpg`, `.jpeg`, `.webp`, `.bmp`, `.gif`).

---

## 4. Cut/Paste Clipboard & Drag-and-Drop Authorization

1. **Private Cut Token**: `Ctrl+X` does **not** mutate disk files. It records lightweight `FileIdentity` snapshots (`volume_serial`, 128-bit `FILE_ID_128`, `size`, `mtime_100ns`) and writes `text/uri-list` (`CF_HDROP`) plus private MIME `application/x-indie-asset-organizer-cut-token` containing an in-memory CSPRNG token.
2. **External Move Flags Ignored**: Windows Explorer `Preferred DropEffect = DROPEFFECT_MOVE` or another process's clipboard token **never** authorizes deleting or moving source files; external clipboard URLs are always treated as copy-only.
3. **Clipboard Replacement Cancels Cut**: External clipboard modifications automatically clear the pending cut state.
4. **Outbound Drag-and-Drop**: Outbound drags from the asset grid advertise `Qt::CopyAction` only so external drop targets cannot inadvertently delete library assets.

---

## 5. NTFS Alternate Data Streams & Cross-Volume Integrity

1. **Same-Volume Operations**: Native NTFS metadata rename (`FileRenameInfoEx` / `MoveFileExW`) preserves the exact MFT record, 128-bit File ID, all NTFS Alternate Data Streams (`FindFirstStreamW`), ACLs, and timestamps without copying file bytes.
2. **Cross-Volume Operations**:
   - Enumerates streams via `FindFirstStreamW` / `FindNextStreamW`: any non-trivial named alternate data stream (other than primary `::$DATA` and `:Zone.Identifier:$DATA`) either refuses unverified byte-loss or is verified preserved; consistent with RC6.2's conservative policy, unexpected named ADS refuses destructive source unlinking rather than risking silent stream loss.
   - Stages into `.iao_move_<id>.tmp` via `CopyFile2`, flushes via `FlushFileBuffers`, verifies exact byte size and hardware-accelerated CNG `BCrypt` SHA-256 digest against the source, publishes with no-overwrite rename, commits durable `published` state to `DurableRecoveryJournal`, re-verifies source `FileIdentity` + digest, and only then unlinks the source.

---

## 6. Deletion Safety & Recycle Bin Contract

1. **Zero Permanent-Delete Fallback**: Recycle Bin operations use Windows Shell COM `IFileOperation` configured strictly for recycling (`FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE`). If Windows Recycle Bin is disabled, unavailable, or fails on a volume, the operation **fails closed** and leaves the asset untouched on disk—it **never** falls back to `DeleteFileW` / `unlink`.
2. **Managed Undoable Deletion**: Workspace files and subfolders deleted via "Managed Delete (Undoable)" are relocated on the same volume into `.<WorkspaceName>.iao-recovery\stored\<id>\` with full tree identity verification and remain restorable via `Ctrl+Z` during the session or via Recovery Review after restart (no automatic purge).
3. **Source Protection**: Source roots and Workspace roots can never be deleted or recycled. Removing a Source reference or Project reference only unlinks it from `projects.json`. "Remove from Library (Hide)" only records a row in SQLite `hidden_items`.

---

## 7. Session Undo & Durable Crash Recovery

1. **Strict Chronological Undo**: `Ctrl+Z` reverses only the newest operation in the active project's stack (`Copy`, `Move`, `Rename`, `BatchRename`, `NewFolder`, `FolderRename`, `FolderMove`, `ManagedDelete`, `HideLibraryItems`). It never skips over an unverified or failed newer operation.
2. **Identity Revalidation**:
   - Undo Copy verifies exact `(volume_serial, file_id_128, size, mtime_100ns, sha256)` and primary-stream-only status before unlinking the copy; modified or replaced files are never deleted.
   - Undo New Folder verifies `(volume_serial, file_id_128)`, absence of reparse points, and complete directory emptiness before `RemoveDirectoryW`.
   - Undo Rename / Move verifies `FileIdentity` and unoccupied target paths before two-phase/no-replace reversal, then refreshes matching identities in older session undo entries and updates SQLite metadata paths atomically.
3. **Durable Recovery Journal & Reconciliation**:
   - Stored per-Workspace in `.<WorkspaceName>.iao-recovery\journal_v2.db` (WAL + `FULL` synchronous commits at mutation boundaries) alongside read support for legacy RC6.2 `*.json` manifests.
   - Unresolved interrupted records gate further destructive Workspace mutations until reviewed.
   - Unambiguous pre-mutation or post-completion crash states supported by verified `FileIdentity` evidence are classified clearly; genuinely ambiguous states are **never** auto-dismissed, and explicit recovery uses copy-only restoration to absent original paths without overwriting existing files or deleting staging evidence.
