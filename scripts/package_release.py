import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def project_version(proj_root: Path) -> str:
    """Single source of truth: project(... VERSION x.y.z) in CMakeLists.txt."""
    import re
    text = (proj_root / "CMakeLists.txt").read_text(encoding="utf-8")
    m = re.search(r"project\([^)]*?VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)", text, re.S)
    if not m:
        raise RuntimeError("Cannot find project VERSION in CMakeLists.txt")
    return m.group(1)


def main() -> int:
    proj_root = Path(__file__).resolve().parent.parent
    version = project_version(proj_root)
    build_exe = proj_root / "build-release" / "PixelTrunk.exe"
    if not build_exe.is_file():
        raise FileNotFoundError(f"Missing Release executable: {build_exe}")

    qt_bin = proj_root / "toolchain" / "Qt" / "6.8.3" / "msvc2022_64" / "bin"
    windeployqt = qt_bin / "windeployqt.exe"
    crt_dir = (
        proj_root
        / "toolchain"
        / "msvc"
        / "VC"
        / "Redist"
        / "MSVC"
        / "14.44.35112"
        / "x64"
        / "Microsoft.VC143.CRT"
    )

    dist_root = proj_root / "dist"
    stage_outer = dist_root / f"PixelTrunk_v{version}_win64"
    app_dir = stage_outer / "PixelTrunk"

    if stage_outer.exists():
        shutil.rmtree(stage_outer)
    app_dir.mkdir(parents=True, exist_ok=True)

    # 1. Copy stripped Release executable
    staged_exe = app_dir / "PixelTrunk.exe"
    shutil.copy2(build_exe, staged_exe)

    # 2. Deploy minimal Qt 6.8.3 LGPLv3 runtime DLLs & imageformat/platform/style/iconengine plugins
    env = os.environ.copy()
    env["PATH"] = f"{qt_bin};{env.get('PATH', '')}"
    subprocess.run(
        [
            str(windeployqt),
            "--release",
            "--no-translations",
            "--no-opengl-sw",
            "--no-system-d3d-compiler",
            "--no-compiler-runtime",
            str(staged_exe),
        ],
        env=env,
        check=True,
    )

    # Remove unneeded Qt plugin folders (generic/networkinformation/tls) since app is 100% offline
    for extra_plugin_dir in ("generic", "networkinformation", "tls", "qmltooling"):
        p = app_dir / extra_plugin_dir
        if p.exists():
            shutil.rmtree(p)

    # Remove unneeded imageformat plugins outside approved scope (keep qgif, qico, qjpeg, qwebp; qsvg is deliberately REMOVED - PT-AUD-002)
    # TGA is decoded by PixelTrunk's own bounds-checked decoder (src/core/tga_decoder.cpp), not a Qt plugin.
    img_plugins = app_dir / "imageformats"
    allowed_img_dlls = {"qgif.dll", "qico.dll", "qjpeg.dll", "qwebp.dll"}
    if img_plugins.is_dir():
        for f in img_plugins.iterdir():
            if f.name.lower() not in allowed_img_dlls:
                f.unlink()

    if (img_plugins / "qsvg.dll").exists() or (app_dir / "imageformats" / "qsvgd.dll").exists():
        raise RuntimeError("imageformats/qsvg.dll must not be shipped (PT-AUD-002)")

    # 3. Copy official Microsoft VC143 x64 Redistributable CRT DLLs
    required_crt = [
        "concrt140.dll",
        "msvcp140.dll",
        "msvcp140_1.dll",
        "msvcp140_2.dll",
        "msvcp140_atomic_wait.dll",
        "msvcp140_codecvt_ids.dll",
        "vcruntime140.dll",
        "vcruntime140_1.dll",
        "vcruntime140_threads.dll",
    ]
    for dll_name in required_crt:
        src_dll = crt_dir / dll_name
        if not src_dll.is_file():
            raise FileNotFoundError(f"Missing CRT redistributable DLL: {src_dll}")
        shutil.copy2(src_dll, app_dir / dll_name)

    # 4. Bundle LGPLv3, GPLv3, Third-Party Notices, and Preview 1 Quick-Start / Migration Guide
    lic_dst = app_dir / "licenses"
    lic_dst.mkdir(exist_ok=True)
    for lic_name in ("THIRD_PARTY_NOTICES.txt", "LGPL_3_0.txt", "GPL_3_0.txt", "LGPL_SOURCE_OFFER_AND_RELINKING.txt", "LICENSE_QT_BUNDLED_LIBRARIES.txt"):
        shutil.copy2(proj_root / "licenses" / lic_name, lic_dst / lic_name)

    readme_txt = (
        f"PixelTrunk v{version} — Indie Asset Organizer (Windows x64)\n"
        "Organize faster. Create more. · Fast. Lightweight. Offline.\n"
        "===========================================================\n\n"
        "1. RUNNING THE APPLICATION\n"
        "   Double-click PixelTrunk.exe. No installation, Python runtime,\n"
        "   internet connection, or administrator privileges are required.\n\n"
        "2. ABOUT & OFFICIAL PAGE\n"
        "   PixelTrunk is a lightweight, offline-first asset organizer built\n"
        "   for indie game developers. Free to download and use, with no\n"
        "   subscriptions, accounts or locked features.\n"
        "   Official page: https://chirsid.itch.io/pixeltrunk\n\n"
        "3. DATA SAFETY & SIDE-BY-SIDE ISOLATION\n"
        "   - PixelTrunk stores projects and metadata in:\n"
        "     %USERPROFILE%\\.indie_asset_organizer_native\n"
        "   - Existing Python v0.9 RC6.2 data (%USERPROFILE%\\.indie_asset_organizer)\n"
        "     is NEVER modified or deleted.\n"
        "   - Existing Indie Asset Organizer Native Preview 1 projects and\n"
        "     preferences remain 100% compatible.\n\n"
        "4. LICENSING\n"
        "   See licenses\\THIRD_PARTY_NOTICES.txt, licenses\\LGPL_3_0.txt, and\n"
        "   licenses\\GPL_3_0.txt for third-party open-source notices and Qt 6.8.3\n"
        "   LGPLv3 dynamic-linking terms.\n"
    )
    (app_dir / "README.txt").write_text(readme_txt, encoding="utf-8", newline="\r\n")

    # 5. Strict Distribution Hygiene Audit (forbid Python, PDBs, Debug DLLs, LIB/OBJ, test files)
    forbidden_exts = {".pdb", ".ilk", ".obj", ".lib", ".exp", ".py", ".pyc", ".h", ".hpp", ".cpp"}
    unpacked_bytes = 0
    file_manifest = []

    for f in sorted(app_dir.rglob("*")):
        if not f.is_file():
            continue
        rel = f.relative_to(app_dir).as_posix()
        low = f.name.lower()
        if f.suffix.lower() in forbidden_exts:
            raise RuntimeError(f"Forbidden build/dev artifact in release package: {rel}")
        if "python" in low or "pytest" in low or "qt6test" in low:
            raise RuntimeError(f"Forbidden test/Python runtime artifact in release package: {rel}")
        if low.endswith("d.dll") and (low.startswith("qt6") or low.startswith("vcruntime") or low.startswith("msvcp")):
            raise RuntimeError(f"Forbidden Debug runtime DLL in release package: {rel}")
        sz = f.stat().st_size
        unpacked_bytes += sz
        file_manifest.append({"path": rel, "bytes": sz})

    # 6. Isolated Clean-Environment Smoke Test (PATH restricted strictly to Windows System32!)
    clean_env = {
        "SystemRoot": os.environ.get("SystemRoot", r"C:\Windows"),
        "WINDIR": os.environ.get("WINDIR", r"C:\Windows"),
        "PATH": r"C:\Windows\System32;C:\Windows",
        "QT_QPA_PLATFORM": "windows",
        "TEMP": os.environ.get("TEMP", tempfile.gettempdir()),
        "TMP": os.environ.get("TMP", tempfile.gettempdir()),
        "USERPROFILE": os.environ.get("USERPROFILE", tempfile.gettempdir()),
    }
    ver_proc = subprocess.run(
        [str(staged_exe), "--version"],
        cwd=str(app_dir),
        env=clean_env,
        capture_output=True,
        text=True,
        timeout=10,
        check=True,
    )

    # Also verify actual GUI startup + clean exit in offscreen/windows mode with isolated temp --data-dir
    with tempfile.TemporaryDirectory() as smoke_tmp:
        proc = subprocess.Popen(
            [
                str(staged_exe),
                "--data-dir",
                smoke_tmp,
                "--instance-id",
                "IAO_PackagedSmokeTest",
            ],
            cwd=str(app_dir),
            env={**clean_env, "QT_QPA_PLATFORM": "windows"},
        )
        try:
            proc.wait(timeout=1.2)
            if proc.returncode != 0:
                raise RuntimeError(f"Packaged executable exited prematurely with code {proc.returncode}")
        except subprocess.TimeoutExpired:
            # Running healthy as expected! Terminate cleanly.
            proc.terminate()
            proc.wait(timeout=5)

    # 7. Create Deterministic Release ZIP + .sha256 Checksum File
    zip_path = dist_root / f"PixelTrunk_v{version}_win64.zip"
    if zip_path.exists():
        zip_path.unlink()

    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for f in sorted(app_dir.rglob("*")):
            if f.is_file():
                arcname = Path("PixelTrunk") / f.relative_to(app_dir)
                zf.write(f, arcname.as_posix())

    zip_bytes = zip_path.stat().st_size
    zip_sha256 = sha256_file(zip_path)
    exe_sha256 = sha256_file(staged_exe)

    sha_file = dist_root / f"PixelTrunk_v{version}_win64.zip.sha256"
    sha_file.write_text(f"{zip_sha256}  {zip_path.name}\n", encoding="ascii")

    summary = {
        "package_zip": "dist/" + zip_path.name,
        "package_sha256_file": "dist/" + sha_file.name,
        "zip_sha256": zip_sha256,
        "exe_sha256": exe_sha256,
        "exe_bytes": staged_exe.stat().st_size,
        "unpacked_bytes": unpacked_bytes,
        "unpacked_mb": round(unpacked_bytes / (1024 * 1024), 2),
        "zip_bytes": zip_bytes,
        "zip_mb": round(zip_bytes / (1024 * 1024), 2),
        "file_count": len(file_manifest),
        "version_check_stdout": ver_proc.stdout.strip(),
        "files": file_manifest,
    }
    manifest_json = dist_root / f"PixelTrunk_v{version}_package_manifest.json"
    manifest_json.write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
