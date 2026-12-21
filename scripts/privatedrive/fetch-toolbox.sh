#!/usr/bin/env bash
# Build the private terminal's toolbox: the only programs its shell can run.
#
#   scripts/privatedrive/fetch-toolbox.sh [target-triple]
#
# Writes, for Tauri:
#   target/release/<tool>-<triple>       externalBin, beside the app's binaries
#   target/toolbox/resources/vim/        vim's runtime (syntax, filetypes, indent)
#   target/toolbox/resources/licenses/   each tool's license and source
# and copies the binaries to target/debug for development.
#
# - Prebuilt releases are pinned by SHA-256, matching each project's published
#   checksums where it publishes them (uutils, jq).
# - uutils coreutils is built from crates.io (cargo checks the crate
#   checksums), with only the tools the terminal offers.
# - vim, less and GNU grep are built from pinned source (grep's signature was
#   checked against the GNU keyring when pinning), without the features that
#   keep data or talk to other programs:
#   - vim: no viminfo (history, marks, registers), no persistent undo, no
#     clipboard, netbeans, channels or terminal window, no scripting languages;
#   - less: secure mode (no shell commands, editor, log, lesskey or history).
#
# ripgrep comes from fetch-ripgrep.sh. Bumping a version means pinning again.
# Only macOS for now; other platforms need their own sandbox first.
set -euo pipefail

triple="${1:-$(rustc -vV | sed -n 's/^host: //p')}"
host="$(rustc -vV | sed -n 's/^host: //p')"
repo="$(cd "$(dirname "$0")/../.." && pwd)"
target_dir="${CARGO_TARGET_DIR:-$repo/target}"
box="$target_dir/toolbox"
downloads="$box/downloads"

# Bump when any version, pin or build option below changes.
recipe=2

tools=(coreutils find xargs diffutils sed rg fd jq goawk ouch less vim xxd grep)

coreutils_version=0.13.0
coreutils_tools="base64 basename cat cksum b2sum md5sum sha1sum sha256sum sha512sum comm cp
	csplit cut date df dirname du echo env expand expr false fmt fold head join ln ls mkdir
	mktemp mv nl numfmt od paste printf pwd readlink realpath rm rmdir seq shuf sleep sort split
	stat tac tail tee touch tr true truncate unexpand uniq wc chmod"
vim_version=9.2.1514
vim_sha=64e9ac6cd9e3901dd52580ea813cb6e3ff4ae4ecb8eec02a291425777fac0a6b
less_version=710
less_sha=d1008fb78dcae1323ddab664bcb352a61f022b1b131bd8018548e021d975ec7a
grep_version=3.12
grep_sha=2649b27c0e90e632eadcd757be06c6e9a4f48d941de51e7c0f83ff76408a07b9

case "$triple" in
	aarch64-apple-darwin | x86_64-apple-darwin | universal-apple-darwin) ;;
	*) echo "No private terminal toolbox for $triple yet" >&2; exit 1 ;;
esac

# Prebuilt release: <name> <url> <sha256> for an architecture.
prebuilt() {
	local arch=$1 tool=$2 jq_arch go_arch
	jq_arch=$([ "$arch" = aarch64 ] && echo arm64 || echo amd64)
	go_arch=$jq_arch
	case "$tool-$arch" in
		findutils-aarch64) echo "https://github.com/uutils/findutils/releases/download/0.11.0/findutils-aarch64-apple-darwin.tar.xz e42773942fba2f0cd115b9f4a3c9637c0cfc54a30279d6a58819d0e51f27f327" ;;
		findutils-x86_64) echo "https://github.com/uutils/findutils/releases/download/0.11.0/findutils-x86_64-apple-darwin.tar.xz 5e4d866d25c4b7d91fc4cdf24aa09f2ede5e2771baf52a885908d27b03f9bc70" ;;
		diffutils-aarch64) echo "https://github.com/uutils/diffutils/releases/download/v0.6.0/diffutils-aarch64-apple-darwin.tar.xz 19bf7ad0fbb00ce8f1f628dd70c1db05f2d5a88ecc1167226930a456a2470f10" ;;
		diffutils-x86_64) echo "https://github.com/uutils/diffutils/releases/download/v0.6.0/diffutils-x86_64-apple-darwin.tar.xz 3fc55505760736bdd43d6124b7de9b1dbedc3b657bc7f2d7675194eec572da31" ;;
		sed-aarch64) echo "https://github.com/uutils/sed/releases/download/0.3.0/sed-aarch64-apple-darwin.tar.xz 96b97d41b294667549961ef6971bb87c01d1a7530a87cc289e4c6bf6c63dfb5f" ;;
		sed-x86_64) echo "https://github.com/uutils/sed/releases/download/0.3.0/sed-x86_64-apple-darwin.tar.xz 87e615ba21eec41e764a1c09b590bee31d6ffe6aec5024b392aa68c20b30bd54" ;;
		fd-aarch64) echo "https://github.com/sharkdp/fd/releases/download/v10.5.2/fd-v10.5.2-aarch64-apple-darwin.tar.gz 81bf98a16d3d7230e4a9123fcede243d71ea31a577113476ed43f1cdf4773162" ;;
		fd-x86_64) echo "https://github.com/sharkdp/fd/releases/download/v10.5.2/fd-v10.5.2-x86_64-apple-darwin.tar.gz 0f02e6000a8c896cd254cf4dccc7da1e604e77a32c6783609eed5e4cb07785e3" ;;
		jq-aarch64) echo "https://github.com/jqlang/jq/releases/download/jq-1.8.2/jq-macos-arm64 2d75340ba57a4b4b4c8708a21c2dc8e958a48aaa8bba13b27f77f6e4c0eca07e" ;;
		jq-x86_64) echo "https://github.com/jqlang/jq/releases/download/jq-1.8.2/jq-macos-amd64 e94b266e3c26690550006abe63152b782280f4e14374accdf04cbde844f00bc0" ;;
		goawk-aarch64) echo "https://github.com/benhoyt/goawk/releases/download/v1.33.0/goawk_v1.33.0_darwin_arm64.tar.gz 92459e181bd082af29d2ccdc998b0f797f44e54a90fe0bd32ae8c0e0f8c7f2d1" ;;
		goawk-x86_64) echo "https://github.com/benhoyt/goawk/releases/download/v1.33.0/goawk_v1.33.0_darwin_amd64.tar.gz d5e5720d908b0d95e8a35ddc990f904910cc2e7af14a0ff0a8a9ece1a8e3e3e5" ;;
		ouch-aarch64) echo "https://github.com/ouch-org/ouch/releases/download/0.8.3/ouch-aarch64-apple-darwin.tar.gz 969c1bd9105b5033cc9cac0a37c011d23482948d681b43f97c6f79311f3263d0" ;;
		ouch-x86_64) echo "https://github.com/ouch-org/ouch/releases/download/0.8.3/ouch-x86_64-apple-darwin.tar.gz c97188f4c09fb959ea0d3117781ae524431b62fcd8f1b8d19323550773cd438a" ;;
		*) echo "no pinned $tool for $arch" >&2; return 1 ;;
	esac
}

# Download $1 into the cache, checked against SHA-256 $2; prints the path.
fetch() {
	local url=$1 sha=$2 file
	file="$downloads/$(basename "$url")"
	mkdir -p "$downloads"
	if ! { [ -f "$file" ] && echo "$sha  $file" | shasum -a 256 -c - >/dev/null 2>&1; }; then
		echo "Downloading $(basename "$url")" >&2
		curl -fsSL -o "$file.part" "$url"
		echo "$sha  $file.part" | shasum -a 256 -c - >/dev/null
		mv "$file.part" "$file"
	fi
	echo "$file"
}

# Unpack a prebuilt archive (or plain binary) and print the folder holding it.
unpack() {
	local arch=$1 tool=$2 url sha file dir
	read -r url sha < <(prebuilt "$arch" "$tool")
	file="$(fetch "$url" "$sha")"
	dir="$work/$tool-$arch"
	mkdir -p "$dir"
	case "$file" in
		*.tar.*) tar -xf "$file" -C "$dir" --strip-components "$([ "$tool" = goawk ] && echo 0 || echo 1)" ;;
		*) cp "$file" "$dir/$tool" ;;
	esac
	echo "$dir"
}

# Strip, ad-hoc sign (Tauri re-signs when bundling) and install one binary.
install_bin() {
	local from=$1 to=$2
	rm -f "$to"
	cp "$from" "$to"
	chmod 755 "$to"
	strip -x "$to" 2>/dev/null || true
	codesign --force --sign - "$to" >/dev/null 2>&1
}

build_coreutils() {
	local arch=$1 out=$2 features
	features="$(echo $coreutils_tools | tr ' ' ',')"
	# The repository's pinned toolchain, which may lack the other Mac target.
	(cd "$repo" && rustup target add "$arch-apple-darwin" >/dev/null)
	# No path of this Mac in the binary (its panic messages name sources).
	(cd "$repo" && RUSTFLAGS="--remap-path-prefix=$HOME/.cargo=~/.cargo --remap-path-prefix=$HOME=~" cargo install coreutils --version "$coreutils_version" --locked --quiet \
		--no-default-features --features "$features" --bin coreutils \
		--target "$arch-apple-darwin" --target-dir "$box/cargo" --root "$work/coreutils-$arch")
	install_bin "$work/coreutils-$arch/bin/coreutils" "$out/coreutils"
}

# Autotools C build for an architecture, in a fresh copy of the source.
c_env() {
	local arch=$1
	local flag=$([ "$arch" = aarch64 ] && echo arm64 || echo x86_64)
	echo "CC=clang -arch $flag"
}

build_vim() {
	local arch=$1 out=$2 src
	src="$work/vim-$arch"
	mkdir -p "$src"
	tar -xzf "$(fetch "https://github.com/vim/vim/archive/refs/tags/v$vim_version.tar.gz" "$vim_sha")" -C "$src" --strip-components 1
	# Not compiled in at all, so no vimrc or command line can turn them on.
	sed -i '' \
		-e 's|^# define FEAT_VIMINFO$|/* PrivateDrive: no viminfo */|' \
		-e 's|^# define FEAT_PERSISTENT_UNDO$|/* PrivateDrive: no persistent undo */|' \
		"$src/src/feature.h"
	[ "$(grep -c '^/\* PrivateDrive:' "$src/src/feature.h")" = 2 ] || {
		echo "vim's feature.h changed; update the patch" >&2
		exit 1
	}
	(
		cd "$src/src"
		env "$(c_env "$arch")" ./configure --quiet \
			--with-features=normal --with-compiledby=PrivateDrive \
			--prefix=/nonexistent/privatedrive \
			--disable-gui --without-x --without-wayland --disable-darwin \
			--disable-netbeans --disable-channel --disable-terminal \
			--disable-xsmp --disable-xsmp-interact --disable-autoservername \
			--disable-perlinterp --disable-pythoninterp --disable-python3interp \
			--disable-rubyinterp --disable-luainterp --disable-tclinterp \
			--disable-mzschemeinterp --disable-cscope \
			--disable-nls --disable-libsodium --disable-canberra \
			--disable-gpm --disable-sysmouse --with-tlib=ncurses >/dev/null
		make -j"$(sysctl -n hw.ncpu)" >/dev/null 2>&1 || make
	)
	install_bin "$src/src/vim" "$out/vim"
	install_bin "$src/src/xxd/xxd" "$out/xxd"
	if [ "$arch-apple-darwin" = "$host" ]; then
		local version
		version="$("$out/vim" --version)"
		for feature in -viminfo -persistent_undo -clipboard -netbeans_intg -channel -terminal -python3; do
			grep -qE -- "(^|[[:space:]])$feature([[:space:]]|\$)" <<<"$version" || {
				echo "vim build has ${feature#-}" >&2
				exit 1
			}
		done
	fi
	if [ ! -d "$box/resources/vim" ]; then
		# Runtime for syntax, filetypes and indenting; no plugins, packages
		# (netrw lives there), docs, spelling or tutor.
		mkdir -p "$box/resources/vim"
		(
			cd "$src/runtime"
			cp defaults.vim filetype.vim ftoff.vim ftplugin.vim ftplugof.vim indent.vim \
				indoff.vim scripts.vim "$box/resources/vim/"
			cp -R syntax ftplugin indent colors autoload import compiler "$box/resources/vim/"
		)
		# Vim's own tests and generators, not needed to edit.
		find "$box/resources/vim" -type d \( -name testdir -o -name generator \) -prune -exec rm -rf {} +
		cp "$src/LICENSE" "$box/resources/licenses/vim.txt"
	fi
}

build_less() {
	local arch=$1 out=$2 src
	src="$work/less-$arch"
	mkdir -p "$src"
	tar -xzf "$(fetch "https://www.greenwoodsoftware.com/less/less-$less_version.tar.gz" "$less_sha")" -C "$src" --strip-components 1
	(
		cd "$src"
		env "$(c_env "$arch")" ./configure --quiet --with-secure --with-regex=posix >/dev/null
		make -j"$(sysctl -n hw.ncpu)" less >/dev/null
	)
	install_bin "$src/less" "$out/less"
	cp "$src/LICENSE" "$box/resources/licenses/less.txt"
}

build_grep() {
	local arch=$1 out=$2 src
	src="$work/grep-$arch"
	mkdir -p "$src"
	tar -xJf "$(fetch "https://ftp.gnu.org/gnu/grep/grep-$grep_version.tar.xz" "$grep_sha")" -C "$src" --strip-components 1
	(
		cd "$src"
		# gnulib's checks need to know when they build for the other Mac.
		local cross=()
		[ "$arch-apple-darwin" = "$host" ] || cross=(--host="$arch-apple-darwin" --build="$host")
		env "$(c_env "$arch")" ./configure --quiet ${cross[@]+"${cross[@]}"} \
			--disable-nls --disable-perl-regexp >/dev/null
		make -j"$(sysctl -n hw.ncpu)" -C lib >/dev/null
		make -j"$(sysctl -n hw.ncpu)" -C src grep >/dev/null
	)
	install_bin "$src/src/grep" "$out/grep"
	cp "$src/COPYING" "$box/resources/licenses/grep-GPL-3.0.txt"
}

# Every tool for one architecture, into target/toolbox/<arch>-apple-darwin/bin.
build_arch() {
	local arch=$1 out dir
	out="$box/$arch-apple-darwin/bin"
	if [ -f "$out/.recipe" ] && [ "$(cat "$out/.recipe")" = "$recipe" ]; then
		return
	fi
	echo "Building the private terminal toolbox for $arch-apple-darwin"
	rm -rf "$out"
	mkdir -p "$out" "$box/resources/licenses"
	export MACOSX_DEPLOYMENT_TARGET=11.0

	dir="$(unpack "$arch" findutils)"
	install_bin "$dir/find" "$out/find"
	install_bin "$dir/xargs" "$out/xargs"
	cp "$dir/LICENSE" "$box/resources/licenses/uutils-findutils.txt"
	dir="$(unpack "$arch" diffutils)"
	install_bin "$dir/diffutils" "$out/diffutils"
	cp "$dir/LICENSE-MIT" "$box/resources/licenses/uutils-diffutils.txt"
	dir="$(unpack "$arch" sed)"
	install_bin "$dir/sed" "$out/sed"
	cp "$dir/LICENSE" "$box/resources/licenses/uutils-sed.txt"
	dir="$(unpack "$arch" fd)"
	install_bin "$dir/fd" "$out/fd"
	cp "$dir/LICENSE-MIT" "$box/resources/licenses/fd.txt"
	dir="$(unpack "$arch" jq)"
	install_bin "$dir/jq" "$out/jq"
	dir="$(unpack "$arch" goawk)"
	install_bin "$dir/goawk" "$out/goawk"
	cp "$dir/LICENSE.txt" "$box/resources/licenses/goawk.txt"
	dir="$(unpack "$arch" ouch)"
	install_bin "$dir/ouch" "$out/ouch"
	cp "$dir/LICENSE" "$box/resources/licenses/ouch.txt"

	build_coreutils "$arch" "$out"
	build_vim "$arch" "$out"
	build_less "$arch" "$out"
	build_grep "$arch" "$out"

	echo "$recipe" >"$out/.recipe"
}

write_sources() {
	local licenses="$box/resources/licenses"
	cp "$HOME/.cargo/registry/src/"*/"coreutils-$coreutils_version/LICENSE" "$licenses/uutils-coreutils.txt"
	curl -fsSL -o "$licenses/jq.txt" "https://raw.githubusercontent.com/jqlang/jq/jq-1.8.2/COPYING"
	cat >"$licenses/SOURCES.txt" <<EOF
Tools of the PrivateDrive private terminal, their licenses and sources.

coreutils (uutils) $coreutils_version  MIT         https://crates.io/crates/coreutils/$coreutils_version
find, xargs (uutils findutils) 0.11.0  MIT    https://github.com/uutils/findutils/releases/tag/0.11.0
diff, cmp (uutils diffutils) 0.6.0  MIT/Apache-2.0  https://github.com/uutils/diffutils/releases/tag/v0.6.0
sed (uutils) 0.3.0                 MIT         https://github.com/uutils/sed/releases/tag/0.3.0
ripgrep 16.0.0                     MIT/Unlicense  https://github.com/BurntSushi/ripgrep/releases/tag/16.0.0
fd 10.5.2                          MIT/Apache-2.0  https://github.com/sharkdp/fd/releases/tag/v10.5.2
jq 1.8.2                           MIT         https://github.com/jqlang/jq/releases/tag/jq-1.8.2
goawk 1.33.0                       MIT         https://github.com/benhoyt/goawk/releases/tag/v1.33.0
ouch 0.8.3                         MIT         https://github.com/ouch-org/ouch/releases/tag/0.8.3
vim $vim_version                   Vim license https://github.com/vim/vim/archive/refs/tags/v$vim_version.tar.gz
less $less_version                 Less license (BSD-2-Clause)  https://www.greenwoodsoftware.com/less/less-$less_version.tar.gz
GNU grep $grep_version             GPL-3.0-or-later  https://ftp.gnu.org/gnu/grep/grep-$grep_version.tar.xz

vim is built without viminfo and persistent undo (two lines of src/feature.h
removed) and with the configure options in scripts/privatedrive/fetch-toolbox.sh
of the PrivateDrive repository. less is built with --with-secure. GNU grep is
unmodified, built with --disable-nls --disable-perl-regexp; its complete source
is at the address above.
EOF
	curl -fsSL -o "$licenses/ripgrep.txt" "https://raw.githubusercontent.com/BurntSushi/ripgrep/16.0.0/LICENSE-MIT"
}

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

case "$triple" in
	universal-apple-darwin) arches=(aarch64 x86_64) ;;
	*) arches=("${triple%%-*}") ;;
esac
for arch in "${arches[@]}"; do
	build_arch "$arch"
	"$repo/scripts/privatedrive/fetch-ripgrep.sh" "$arch-apple-darwin" >/dev/null
	cp "$target_dir/release/rg-$arch-apple-darwin" "$box/$arch-apple-darwin/bin/rg"
done
[ -f "$box/resources/licenses/SOURCES.txt" ] || write_sources
# Some source files are read-only; Tauri re-copies resources on every build.
chmod -R u+w "$box/resources"

if [ "$triple" = universal-apple-darwin ]; then
	mkdir -p "$box/$triple/bin"
	for tool in "${tools[@]}"; do
		lipo -create -output "$box/$triple/bin/$tool" \
			"$box/aarch64-apple-darwin/bin/$tool" "$box/x86_64-apple-darwin/bin/$tool"
	done
fi

mkdir -p "$target_dir/release" "$target_dir/debug"
for tool in "${tools[@]}"; do
	cp "$box/$triple/bin/$tool" "$target_dir/release/$tool-$triple"
	if [ "$triple" = "$host" ] || [ "$triple" = universal-apple-darwin ]; then
		cp "$box/$triple/bin/$tool" "$target_dir/debug/$tool"
	fi
done
echo "private terminal toolbox ready for $triple: ${tools[*]}"
