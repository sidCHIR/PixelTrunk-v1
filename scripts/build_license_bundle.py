"""Generate licenses/LICENSE_QT_BUNDLED_LIBRARIES.txt from the exact Qt 6.8.3 source tarballs that are
distributed as corresponding source. Usage: python scripts/build_license_bundle.py <dir with *.tar.xz>"""
import sys
import tarfile
from pathlib import Path

WANTED = {
    "qtbase-everywhere-src-6.8.3.tar.xz": [
        ("libpng", "LibPNG 1.6.47"),
        ("zlib", "zlib 1.3.1"),
        ("freetype", "FreeType 2.13.3"),
        ("harfbuzz-ng", "HarfBuzz 10.4.0"),
        ("libjpeg", "libjpeg-turbo 3.1.0"),
        ("pcre2", "PCRE2 10.45"),
        ("double-conversion", "double-conversion 3.3.0"),
        ("icc", "Qt Gui bundled ICC profile data"),
        ("easing", "Qt Gui easing functions"),
        ("tinycbor", "TinyCBOR"),
        ("blake2", "BLAKE2"),
        ("rfc6234", "RFC 6234 SHA code"),
        ("D3D12MemoryAllocator", "D3D12 Memory Allocator"),
        ("VulkanMemoryAllocator", "Vulkan Memory Allocator"),
        ("iaccessible2", "IAccessible2"),
    ],
    "qtimageformats-everywhere-src-6.8.3.tar.xz": [("libwebp", "libwebp 1.5.0")],
}
NAMES = {"license", "licence", "copying", "license.txt", "licence.txt", "ijg-license.txt", "licence.md", "licence-sljit"}


def main() -> int:
    src = Path(sys.argv[1])
    out = [
        "LICENSES OF LIBRARIES BUNDLED INSIDE THE SHIPPED Qt 6.8.3 BINARIES\n",
        "Extracted verbatim from the exact Qt 6.8.3 source archives distributed as PixelTrunk's corresponding source\n"
        "(src/3rdparty/<name>/ of qtbase-everywhere-src-6.8.3 and qtimageformats-everywhere-src-6.8.3).\n",
        "Qt's own modules (Qt6Core/Gui/Widgets/Network/Svg and plugins) are LGPL-3.0: see LGPL_3_0.txt and GPL_3_0.txt.\n",
    ]
    for tarname, comps in WANTED.items():
        with tarfile.open(src / tarname, "r:xz") as tf:
            members = {m.name: m for m in tf.getmembers() if m.isfile()}
            for d, title in comps:
                found = False
                for name, m in sorted(members.items()):
                    parts = name.split("/")
                    if len(parts) == 5 and parts[2] == "3rdparty" and parts[3] == d and parts[4].lower() in NAMES:
                        data = tf.extractfile(m).read().decode("utf-8", errors="replace")
                        out.append("\n" + "=" * 78 + f"\n{title}  --  {parts[4]}\n" + "=" * 78 + "\n" + data.strip() + "\n")
                        found = True
                if not found:
                    out.append("\n" + "=" * 78 + f"\n{title}: no standalone license file in archive; see "
                               f"{tarname}:src/3rdparty/{d}/qt_attribution.json\n" + "=" * 78 + "\n")
    dst = Path(__file__).resolve().parent.parent / "licenses" / "LICENSE_QT_BUNDLED_LIBRARIES.txt"
    dst.write_text("".join(out), encoding="utf-8", newline="\r\n")
    print(dst, dst.stat().st_size)
    return 0


if __name__ == "__main__":
    sys.exit(main())
