#!/usr/bin/env bash
# Builds the portable Linux release of one edition: a folder with PixelTrunk, the Qt libraries and plugins it needs,
# and a launcher, packed as a .tar.gz. Unpack anywhere and run ./PixelTrunk (or ./install.sh for a menu entry).
#
#   scripts/package_linux.sh PRO|FREE <build-dir> <version> <out-dir>
#
# Release builds come from .github/workflows/linux-release.yml, which builds on Ubuntu 20.04 (glibc 2.31) so the
# result runs on that and every newer distribution. Building on a newer system ties the package to that system.
#
# Uses only ldd, cp and tar. Libraries every Linux desktop already has (glibc, libstdc++, graphics drivers, X11 core,
# fontconfig, D-Bus, systemd, TLS libraries) are left to the system, as AppImages do; everything Qt-specific is bundled.
set -euo pipefail

ed=${1:?PRO or FREE}; bd=$(realpath "${2:?build dir}"); ver=${3:?version}; out=$(realpath -m "${4:?out dir}")
here=$(cd "$(dirname "$0")/.." && pwd)
name=$([ "$ed" = PRO ] && echo Pro || echo Free)
lower=$(echo "$name" | tr A-Z a-z)
qt_plugins=$("${QMAKE:-qmake6}" -query QT_INSTALL_PLUGINS)   # QMAKE=<Qt>/bin/qmake for a non-system Qt
qt_libs=$("${QMAKE:-qmake6}" -query QT_INSTALL_LIBS)
work=$(mktemp -d)
dir="$work/PixelTrunk_${name}_${ver}"
trap 'rm -rf "$work"' EXIT

mkdir -p "$dir/bin" "$dir/lib" "$dir/plugins" "$dir/share/applications" "$dir/share/doc" "$out"
install -m755 "$bd/PixelTrunk" "$bd/pixeltrunk-cli" "$dir/bin/"
if [ "$ed" = PRO ] && [ -e "$bd/libonnxruntime.so.1" ]; then cp -L "$bd/libonnxruntime.so.1" "$dir/lib/"; fi
[ -f "$here/packaging/cloud_apps.json" ] && cp "$here/packaging/cloud_apps.json" "$dir/bin/"

for p in platforms/libqxcb.so platforms/libqwayland.so platforms/libqwayland-generic.so platforms/libqwayland-egl.so platforms/libqoffscreen.so \
         xcbglintegrations wayland-shell-integration wayland-decoration-client wayland-graphics-integration-client \
         imageformats iconengines tls/libqopensslbackend.so tls/libqcertonlybackend.so platforminputcontexts; do
    [ -e "$qt_plugins/$p" ] || continue
    mkdir -p "$dir/plugins/$(dirname "$p")"
    cp -r "$qt_plugins/$p" "$dir/plugins/$(dirname "$p")/"
done

# The system provides these on every desktop (same idea as the AppImage exclude list). Libraries that come in matched
# pairs, or that the system's own graphics drivers also load, must come from the system too: a bundled
# libxkbcommon-x11 from an older distribution next to the system's newer libxkbcommon crashes at start (seen on Arch),
# and an older bundled libzstd/libpng16 would shadow the newer one the system's Mesa and FreeType expect.
exclude='^(ld-linux|linux-vdso|libc\.|libm\.|libdl\.|libpthread|librt\.|libresolv|libutil|libgcc_s|libstdc\+\+|libGL|libEGL|libGLX|libOpenGL|libGLdispatch|libdrm|libgbm|libvulkan|libX11|libxcb\.so|libXau|libXdmcp|libXext|libXrender|libXi\.|libfontconfig|libfreetype|libexpat|libz\.|libdbus-1|libsystemd|libudev|libasound|libuuid|libselinux|libblkid|libmount|libcap\.|libgcrypt|libgpg-error|libcom_err|liblzma|liblz4|libbz2|libffi|libglib-2|libgobject-2|libgio-2|libgmodule-2|libpcre2-8|libkeyutils|libgssapi|libkrb5|libk5crypto|libp11-kit|libtasn1|libgnutls|libnettle|libhogweed|libgmp|libidn2|libunistring|libcrypto|libssl|libsasl2|libldap|liblber|libbsd|libmd\.|libwayland-|libxkbcommon\.|libxkbcommon-x11|libgthread-2|libzstd|libpng16)'

declare -A seen=()
queue=("$dir/bin/PixelTrunk" "$dir/bin/pixeltrunk-cli")
while IFS= read -r -d '' f; do queue+=("$f"); done < <(find "$dir/plugins" "$dir/lib" -name '*.so*' -print0)
while [ ${#queue[@]} -gt 0 ]; do
    obj=${queue[0]}; queue=("${queue[@]:1}")
    while read -r soname path; do
        [ -n "$path" ] && [ -e "$path" ] || continue
        [[ $soname =~ $exclude ]] && continue
        [ -n "${seen[$soname]:-}" ] && continue
        seen[$soname]=1
        cp -L "$path" "$dir/lib/$soname"
        queue+=("$dir/lib/$soname")
    done < <(LD_LIBRARY_PATH="$dir/lib:$qt_libs" ldd "$obj" 2>/dev/null | awk '/=>/ {print $1, $3}')
done

cat >"$dir/bin/qt.conf" <<'EOF'
[Paths]
Prefix = ..
Plugins = plugins
EOF

cat >"$dir/PixelTrunk" <<'EOF'
#!/bin/sh
# Launcher: use the libraries shipped next to PixelTrunk.
here=$(dirname "$(readlink -f "$0")")
export LD_LIBRARY_PATH="$here/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export QT_PLUGIN_PATH="$here/plugins"
exec "$here/bin/PixelTrunk" "$@"
EOF
chmod +x "$dir/PixelTrunk"

cat >"$dir/pixeltrunk-cli" <<'EOF'
#!/bin/sh
here=$(dirname "$(readlink -f "$0")")
export LD_LIBRARY_PATH="$here/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec "$here/bin/pixeltrunk-cli" "$@"
EOF
chmod +x "$dir/pixeltrunk-cli"

cp "$here/packaging/linux/pixeltrunk.png" "$dir/share/pixeltrunk.png"
sed "s|^Exec=.*|Exec=@DIR@/PixelTrunk %F|; s|^Icon=.*|Icon=@DIR@/share/pixeltrunk.png|" \
    "$here/packaging/linux/pixeltrunk-$lower.desktop" >"$dir/share/applications/pixeltrunk-$lower.desktop"

cat >"$dir/install.sh" <<EOF
#!/bin/sh
# Adds PixelTrunk $name to your application menu (and the Steam Deck desktop). Nothing is copied outside this folder
# except the menu entry; delete it from ~/.local/share/applications to remove it.
here=\$(dirname "\$(readlink -f "\$0")")
mkdir -p "\$HOME/.local/share/applications"
sed "s|@DIR@|\$here|g" "\$here/share/applications/pixeltrunk-$lower.desktop" >"\$HOME/.local/share/applications/pixeltrunk-$lower.desktop"
chmod +x "\$HOME/.local/share/applications/pixeltrunk-$lower.desktop"
command -v update-desktop-database >/dev/null && update-desktop-database "\$HOME/.local/share/applications" >/dev/null 2>&1
echo "PixelTrunk $name is now in your application menu."
EOF
chmod +x "$dir/install.sh"

cp "$here/LICENSE" "$here/CHANGELOG.md" "$here/docs/privacy.html" "$here/docs/terms.html" "$dir/share/doc/"
cp "$here/resources/fonts/Silkscreen-OFL.txt" "$dir/share/doc/" 2>/dev/null || true
[ "$ed" = PRO ] && cp "$here/docs/BLENDER_TO_UNREAL.md" "$here/docs/ONLINE_BACKUP_SETUP.md" "$here/docs/SMART_SEARCH.md" "$dir/share/doc/" 2>/dev/null || true
cat >"$dir/README.txt" <<EOF
PixelTrunk $name $ver for Linux (x86_64)

Run:      ./PixelTrunk
Menu:     ./install.sh   (adds PixelTrunk to your application menu / Steam Deck desktop)
CLI:      ./pixeltrunk-cli --help
Data:     ~/.local/share/PixelTrunk

Needs a 64-bit Linux desktop with X11 or Wayland and glibc 2.31 or newer: Ubuntu 20.04+, Linux Mint 20+,
Pop!_OS 20.04+, Zorin 16+, Debian 11+, Fedora 33+, openSUSE Leap 15.3+/Tumbleweed, Arch, Manjaro, SteamOS 3.
Uses the desktop's own graphics, X11/xkbcommon, FreeType, D-Bus, GLib and Kerberos libraries (installed on any
desktop). Online drives also need OpenSSL 3 (present on Ubuntu 22.04+, Debian 12+, Fedora 36+ and rolling distributions).
EOF

tarball="$out/PixelTrunk_${name}_${ver}_linux_x86_64.tar.gz"
tar -C "$work" -czf "$tarball" "PixelTrunk_${name}_${ver}"
(cd "$out" && sha256sum "$(basename "$tarball")" >"$(basename "$tarball").sha256")
echo "$tarball ($(du -h "$tarball" | cut -f1))"
