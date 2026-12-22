#!/usr/bin/env bash
# Build PrivateDrive for Linux with its own Qt: a Debian package (Debian 12
# and later, Ubuntu 24.04 and later) and a portable AppImage (one file, for
# any Linux with glibc 2.36 or later).
#
#   QT=<Qt's folder, e.g. ~/Qt/6.11.3/gcc_64> scripts/privatedrive/build-linux-bundle.sh
#
# Build on the oldest system to support (Debian 12). Needs what
# build-linux.sh needs, and patchelf, dpkg-dev and mksquashfs.
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$repo"
qt="$(cd "${QT:?the folder of the Qt to bundle}" && pwd)"
version="$(tr -d '[:space:]' < VERSION)"
runtime_version=20251108
case "$(uname -m)" in
	x86_64) arch=x86_64 deb_arch=amd64 runtime_sha=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d ;;
	aarch64) arch=aarch64 deb_arch=arm64 runtime_sha=00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444 ;;
	*) echo "No bundle for $(uname -m)" >&2; exit 1 ;;
esac

CMAKE_PREFIX_PATH="$qt" BUILD_DIR=target/qt-linux-bundle scripts/privatedrive/build-linux.sh bundle
rm -f "dist/privatedrive-$version-bundle-$arch.tar.gz"
app="$repo/dist/privatedrive"
rm -f "$app/README.txt"

echo "== Its Qt, and the libraries that needs"
mkdir -p "$app/lib" "$app/plugins"
plugins=(platforms/libqxcb.so platforms/libqwayland.so platforms/libqoffscreen.so
	iconengines/libqsvgicon.so imageformats/libqgif.so imageformats/libqicns.so imageformats/libqico.so
	imageformats/libqjpeg.so imageformats/libqpdf.so imageformats/libqsvg.so imageformats/libqtiff.so imageformats/libqwebp.so
	multimedia/libffmpegmediaplugin.so platforminputcontexts/libcomposeplatforminputcontextplugin.so
	platforminputcontexts/libibusplatforminputcontextplugin.so
	wayland-decoration-client/libadwaita.so wayland-decoration-client/libbradient.so wayland-graphics-integration-client/libqt-plugin-wayland-egl.so
	wayland-shell-integration/libxdg-shell.so xcbglintegrations/libqxcb-egl-integration.so xcbglintegrations/libqxcb-glx-integration.so)
for plugin in "${plugins[@]}"; do
	[ -f "$qt/plugins/$plugin" ] || { echo "Qt has no plugin $plugin" >&2; exit 1; }
	mkdir -p "$app/plugins/$(dirname "$plugin")"
	cp "$qt/plugins/$plugin" "$app/plugins/$plugin"
done
# Every system has these, or must bring its own (its graphics driver, its C
# library, its fonts, its display server's own library): never bundled.
system='^(ld-linux.*|libc|libm|libdl|librt|libpthread|libresolv|libgcc_s|libstdc\+\+|libGL|libEGL|libGLX|libOpenGL|libGLdispatch|libdrm|libgbm|libva|libva-drm|libva-x11|libvdpau|libX11|libX11-xcb|libxcb|libwayland-client|libwayland-egl|libwayland-cursor|libwayland-server|libfontconfig|libfreetype|libexpat|libz|libglib-2\.0|libgobject-2\.0|libgio-2\.0|libgthread-2\.0|libgmodule-2\.0|libasound|libpulse.*|libpipewire.*|libdbus-1|libsystemd)\.so'
libraries_of() { LD_LIBRARY_PATH="$qt/lib" ldd "$1" 2>/dev/null | awk '$2 == "=>" {print $1, $3, $4}'; }
pending=("$app/privatedrive")
while IFS= read -r plugin; do pending+=("$plugin"); done < <(find "$app/plugins" -name '*.so')
while [ ${#pending[@]} -gt 0 ]; do
	file="${pending[0]}"
	pending=("${pending[@]:1}")
	while read -r name path rest; do
		[ -e "$app/lib/$name" ] && continue
		grep -qE "$system" <<<"$name" && continue
		if [ "$path $rest" = "not found" ]; then
			echo "$(basename "$file") needs $name, which isn't here" >&2
			exit 1
		fi
		cp -L "$path" "$app/lib/$name"
		pending+=("$app/lib/$name")
	done < <(libraries_of "$file")
done
patchelf --set-rpath '$ORIGIN/lib' "$app/privatedrive"
find "$app/lib" -type f -exec patchelf --set-rpath '$ORIGIN' {} \;
find "$app/plugins" -name '*.so' -exec patchelf --set-rpath '$ORIGIN/../../lib' {} \;
find "$app/lib" "$app/plugins" -type f -exec strip --strip-unneeded {} \;
find "$app/lib" "$app/plugins" -type f -exec chmod 0644 {} \;
printf '[Paths]\nPrefix = .\nPlugins = plugins\nLibraries = lib\n' > "$app/qt.conf"
# Nothing of it comes from the Qt it was built with any more.
if env -u LD_LIBRARY_PATH ldd "$app/privatedrive" $(find "$app/plugins" -name '*.so') | grep -F "$qt"; then
	echo "Still uses the Qt it was built with" >&2
	exit 1
fi

desktop() {
	cat <<TEXT
[Desktop Entry]
Type=Application
Name=PrivateDrive
Comment=Browse your files and encrypted drives, keeping nothing about them
Exec=$1
Icon=privatedrive
Terminal=false
Categories=Utility;FileTools;FileManager;Qt;
StartupWMClass=PrivateDrive
TEXT
}

echo "== Debian package"
deb="$repo/target/deb"
rm -rf "$deb"
mkdir -p "$deb/root/DEBIAN" "$deb/root/usr/lib" "$deb/root/usr/bin" "$deb/root/usr/share/applications" \
	"$deb/root/usr/share/icons/hicolor/scalable/apps" "$deb/root/usr/share/doc/privatedrive" "$deb/debian"
cp -R "$app" "$deb/root/usr/lib/privatedrive"
(cd "$deb/root/usr/lib/privatedrive" && mv LICENSE NOTICE PRIVACY.md ../../share/doc/privatedrive/)
cp "$deb/root/usr/share/doc/privatedrive/NOTICE" "$deb/root/usr/share/doc/privatedrive/copyright"
ln -s ../lib/privatedrive/privatedrive "$deb/root/usr/bin/privatedrive"
desktop privatedrive > "$deb/root/usr/share/applications/privatedrive.desktop"
cp apps/qt/icons/PrivateDriveIcon.svg "$deb/root/usr/share/icons/hicolor/scalable/apps/privatedrive.svg"
# What it needs of the system, from the libraries it's linked with.
printf 'Source: privatedrive\n\nPackage: privatedrive\nArchitecture: any\n' > "$deb/debian/control"
depends="$(cd "$deb" && dpkg-shlibdeps -O --ignore-missing-info -lroot/usr/lib/privatedrive/lib \
	root/usr/lib/privatedrive/{privatedrive,sd-containers} $(find root/usr/lib/privatedrive/{lib,plugins} -type f -name '*.so*') 2>/dev/null |
	sed -n 's/^shlibs:Depends=//p')"
[ -n "$depends" ] || { echo "dpkg-shlibdeps found nothing" >&2; exit 1; }
cat > "$deb/root/DEBIAN/control" <<TEXT
Package: privatedrive
Version: ${version/-/\~}
Architecture: $deb_arch
Maintainer: jdmc43 <77458717+jdmc43@users.noreply.github.com>
Installed-Size: $(du -sk "$deb/root/usr" | cut -f1)
Depends: $depends
Recommends: gnome-keyring | kwalletmanager | org.freedesktop.secrets, fuse3
Section: utils
Priority: optional
Homepage: https://github.com/jdmc43/privatedrive-qt
Description: file manager for your computer and your encrypted drives
 PrivateDrive browses folders, encrypted drives (rclone crypt) and
 VeraCrypt and LUKS containers. What it learns about your files stays in
 memory and goes when it quits.
TEXT
find "$deb/root" -type d -exec chmod 0755 {} \;
package="$repo/dist/privatedrive_${version/-/\~}_$deb_arch.deb"
package="${package//\~/-}" # GitHub renames files with a ~
dpkg-deb --root-owner-group -Zxz --build "$deb/root" "$package" >/dev/null

echo "== AppImage"
dir="$repo/target/appdir"
rm -rf "$dir"
mkdir -p "$dir"
cp -R "$app" "$dir/app"
desktop privatedrive > "$dir/privatedrive.desktop"
cp apps/qt/icons/PrivateDriveIcon.svg "$dir/privatedrive.svg"
ln -s privatedrive.svg "$dir/.DirIcon"
ln -s app/privatedrive "$dir/AppRun"
runtime="$repo/target/appimage-runtime-$runtime_version-$arch"
[ -f "$runtime" ] || curl -fsSL --retry 2 -o "$runtime" \
	"https://github.com/AppImage/type2-runtime/releases/download/$runtime_version/runtime-$arch"
echo "$runtime_sha  $runtime" | sha256sum -c - >/dev/null
image="$repo/dist/PrivateDrive-$version-$arch.AppImage"
rm -f "$image" "$repo/target/app.squashfs"
mksquashfs "$dir" "$repo/target/app.squashfs" -root-owned -noappend -comp zstd -quiet -no-progress
cat "$runtime" "$repo/target/app.squashfs" > "$image"
rm -f "$repo/target/app.squashfs"
chmod 0755 "$image"
echo "Built ${package#"$repo/"}"
echo "      ${image#"$repo/"}"
