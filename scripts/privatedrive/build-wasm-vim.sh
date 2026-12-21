#!/usr/bin/env bash
# Build vim as WebAssembly (WASIX) for the private terminal on opened drives
# (crates/vault-shell): target/toolbox/resources/wasm/privatedrive-vim.webc,
# bundled with the other drive-shell tools (fetch-wasm-tools.sh runs this).
#
# - The toolchain is Wasmer's wasixcc with its LLVM and WASIX libc, pinned by
#   SHA-256 and unpacked in target/wasix; nothing is installed elsewhere.
#   The libc predates the drive shell's runtime (wasmer-wasix 0.705), so it
#   asks nothing of it the runtime doesn't have.
# - ncurses is built twice: for this computer (its tic and infocmp), then
#   for WASIX with the terminal descriptions compiled in, so vim reads no
#   terminfo files.
# - vim is the source the Mac's toolbox uses (fetch-toolbox.sh), patched the
#   same way: no viminfo (history, marks, registers), no persistent undo. It's
#   also always restricted (as rvim): no shell commands, filters or system(),
#   which the drive shell can't run from inside vim.
# - The package holds vim and xxd, vim's runtime (syntax, filetypes, indent)
#   and a system vimrc that keeps swap files and backups off the drive.
#
# usage: build-wasm-vim.sh   (macOS or Linux; the result runs anywhere)
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
target="${CARGO_TARGET_DIR:-$repo/target}"
work="$target/wasix"
downloads="$work/downloads"
out="$target/toolbox/resources/wasm"
package="$out/privatedrive-vim.webc"

wasixcc_version=0.4.7
llvm_version=21.1.206
sysroot_version=v2026-07-30.1
sysroot_sha=965a2ce5583e86fc4e3eddd02a5af75fd74796510c8aaa95ec69c56c57473c2d
ncurses_version=6.5
ncurses_sha=136d91bc269a9a5785e5f9e980bc76ab57428f604ce3e5a5a90cebc767971cc6
# The Mac toolbox's vim (fetch-toolbox.sh).
vim_version="$(sed -n 's/^vim_version=//p' "$repo/scripts/privatedrive/fetch-toolbox.sh")"
vim_sha="$(sed -n 's/^vim_sha=//p' "$repo/scripts/privatedrive/fetch-toolbox.sh")"
# Where vim looks for its runtime by default: vim92 for 9.2.x.
vim_runtime="vim$(echo "$vim_version" | cut -d. -f1-2 | tr -d .)"

# The shell loads it by this name and version (crates/vault-shell).
grep -q "\"privatedrive/vim\", \"$vim_version\"" "$repo/crates/vault-shell/src/session.rs" || {
	echo "crates/vault-shell/src/session.rs doesn't list privatedrive/vim $vim_version" >&2
	exit 1
}

# Rebuilt when this script (or what it pins) changes.
build_id="$(cat "$0" "$repo/scripts/privatedrive/vim-wasix.patch" "$repo/crates/vault-shell/examples/pack-webc.rs" | shasum -a 256 | cut -c1-16)-$vim_version"
# (Kept here, not beside the package, which is copied into the app.)
built="$work/privatedrive-vim.build-id"
if [ -f "$package" ] && [ "$(cat "$built" 2>/dev/null)" = "$build_id" ]; then
	echo "$package"
	exit 0
fi

case "$(uname -s)-$(uname -m)" in
	Darwin-arm64)
		wasixcc_asset=wasixcc-aarch64-apple-darwin.tar.gz
		wasixcc_sha=23a422875195814aae5ac42036baa6a1c3d7f3a6413c7d59afa47705e62013a8
		llvm_asset=LLVM-MacOS-aarch64.tar.gz
		llvm_sha=0ca2393e0445928fd6614688625415063fdf7842cf41a29e22e68834e648539b ;;
	Darwin-x86_64)
		wasixcc_asset=wasixcc-x86_64-apple-darwin.tar.gz
		wasixcc_sha=e2911f3ceb2af5e64a69b8bc2fa192eea43f284789688580b7962dd47e8000ee
		llvm_asset=LLVM-MacOS-x86_64.tar.gz
		llvm_sha=2e15d3c975ad4dba202a58220cb59897598296c29c6935cfb3caa4560d33acad ;;
	Linux-x86_64)
		wasixcc_asset=wasixcc-x86_64-unknown-linux-gnu.tar.gz
		wasixcc_sha=d39db81b6b76d9567e0f61955f390b8586d932ab683816989e23305f27099c2f
		llvm_asset=LLVM-Linux-x86_64.tar.gz
		llvm_sha=4066b52816c3382d10c5a7d7cfd6252a5f432459f007c143f07e23bf367c43ea ;;
	Linux-aarch64)
		wasixcc_asset=wasixcc-aarch64-unknown-linux-gnu.tar.gz
		wasixcc_sha=b4cf06f3ce00a0b2bdc376de24324bac2c963f4672914bf9a1ba99000a4866a7
		llvm_asset=LLVM-Linux-aarch64.tar.gz
		llvm_sha=470a2eb2ad54b3a2f3d9904aeb5f4fa4f4dc96ab9f8a6e903663f63fdb5bbfc3 ;;
	*) echo "No WASIX toolchain pinned for $(uname -s)-$(uname -m)" >&2; exit 1 ;;
esac
jobs="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"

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

# The toolchain, unpacked fresh for this build id.
tc="$work/toolchain-$wasixcc_version-$llvm_version-$sysroot_version"
if [ ! -x "$tc/bin/wasixcc" ]; then
	rm -rf "$tc" "$tc.part"
	mkdir -p "$tc.part/bin" "$tc.part/llvm" "$tc.part/sysroot"
	tar -xzf "$(fetch "https://github.com/wasix-org/wasixcc/releases/download/v$wasixcc_version/$wasixcc_asset" "$wasixcc_sha")" -C "$tc.part/bin"
	tar -xzf "$(fetch "https://github.com/wasix-org/llvm-project/releases/download/$llvm_version/$llvm_asset" "$llvm_sha")" -C "$tc.part/llvm"
	tar -xzf "$(fetch "https://github.com/wasix-org/wasix-libc/releases/download/$sysroot_version/sysroot.tar.gz" "$sysroot_sha")" \
		-C "$tc.part/sysroot" --strip-components 2
	mv "$tc.part" "$tc"
	# Its commands (wasixcc, wasixar...) are links to wasixccenv.
	"$tc/bin/wasixccenv" install-executables "$tc/bin" >/dev/null
fi
build="$work/build"
rm -rf "$build"
mkdir -p "$build"
# A static program, no exception handling (the plain libc) and no wasm-opt
# (asyncify is for fork and longjmp, which restricted vim doesn't use). The
# libc is copied to have ncurses added; the tools are called by name, so
# vim's :version names no folder of this computer.
cp -R "$tc/sysroot" "$build/sysroot"
export PATH="$tc/bin:$PATH" WASIXCC_SYSROOT="$build/sysroot" WASIXCC_LLVM_LOCATION="$tc/llvm" \
	WASIXCC_WASM_EXCEPTIONS=no WASIXCC_RUN_WASM_OPT=no WASIXCC_MODULE_KIND=static-main
cross=(CC=wasixcc AR=wasixar RANLIB=wasixranlib NM=wasixnm CFLAGS="-O2 -g0" LDFLAGS="-Wl,--strip-all")

# ncurses for this computer: tic and infocmp, which compile the terminal
# descriptions into the WASIX library.
fallbacks=xterm-256color,xterm,vt100,dumb
mkdir -p "$build/ncurses-host"
tar -xzf "$(fetch "https://ftp.gnu.org/gnu/ncurses/ncurses-$ncurses_version.tar.gz" "$ncurses_sha")" \
	-C "$build/ncurses-host" --strip-components 1
# The output of each step goes to a log, shown if the step fails.
quietly() {
	local log=$1
	shift
	"$@" >"$log" 2>&1 || { tail -30 "$log" >&2; return 1; }
}
build_triple="$(sh "$build/ncurses-host/config.guess")"
(
	cd "$build/ncurses-host"
	quietly "$build/ncurses-host.log" ./configure --prefix="$build/host" --without-cxx --without-cxx-binding \
		--without-ada --without-tests --without-manpages --without-debug --without-shared --disable-home-terminfo
	quietly "$build/ncurses-host.log" make -j"$jobs"
	quietly "$build/ncurses-host.log" make install
)

mkdir -p "$build/ncurses"
tar -xzf "$downloads/ncurses-$ncurses_version.tar.gz" -C "$build/ncurses" --strip-components 1
(
	cd "$build/ncurses"
	quietly "$build/ncurses.log" env "${cross[@]}" ./configure --host=wasm32-wasi --build="$build_triple" \
		--prefix=/usr --without-cxx --without-cxx-binding --without-ada --without-progs --without-tests \
		--without-manpages --without-debug --without-shared --with-normal --without-pkg-config \
		--disable-database --disable-home-terminfo --with-fallbacks="$fallbacks" \
		--with-tic-path="$build/host/bin/tic" --with-infocmp-path="$build/host/bin/infocmp" \
		--disable-widec --enable-const
	quietly "$build/ncurses.log" make -j"$jobs" libs
	quietly "$build/ncurses.log" make install.libs install.includes DESTDIR="$build/ncurses-installed"
)
cp -R "$build/ncurses-installed/usr/include/." "$build/sysroot/include/"
cp "$build/ncurses-installed/usr/lib/"*.a "$build/sysroot/lib/wasm32-wasi/"

# vim, patched as the Mac's.
mkdir -p "$build/vim"
tar -xzf "$(fetch "https://github.com/vim/vim/archive/refs/tags/v$vim_version.tar.gz" "$vim_sha")" -C "$build/vim" --strip-components 1
sed -i.orig \
	-e 's|^# define FEAT_VIMINFO$|/* PrivateDrive: no viminfo */|' \
	-e 's|^# define FEAT_PERSISTENT_UNDO$|/* PrivateDrive: no persistent undo */|' \
	"$build/vim/src/feature.h"
[ "$(grep -c '^/\* PrivateDrive:' "$build/vim/src/feature.h")" = 2 ] || {
	echo "vim's feature.h changed; update the patch" >&2
	exit 1
}
# This build's own changes (scripts/privatedrive/vim-wasix.patch):
# - always restricted (as rvim), whatever it's started as;
# - WASI files have no permission bits, so vim would take every file for
#   read-only: it opens a file to learn whether it can write it instead;
# - it waits for keys with poll(), not select(), which returns at once in
#   WASIX (vim would spin without ever reading); and in short steps, asking
#   the terminal's size between them, since a resize signal (SIGWINCH)
#   doesn't reach vim's handler here.
patch -s -p1 -d "$build/vim" <"$repo/scripts/privatedrive/vim-wasix.patch"
(
	cd "$build/vim/src"
	# What configure can't learn by running a program it built.
	env "${cross[@]}" \
		vim_cv_uname_output=WASIX vim_cv_uname_r_output=1 vim_cv_uname_m_output=wasm32 \
		PKG_CONFIG=false PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR=/nonexistent \
		vim_cv_toupper_broken=no vim_cv_terminfo=yes vim_cv_tgetent=zero vim_cv_getcwd_broken=no \
		vim_cv_stat_ignores_slash=no vim_cv_memmove_handles_overlap=yes vim_cv_bcopy_handles_overlap=yes \
		vim_cv_memcpy_handles_overlap=no vim_cv_tty_group=world vim_cv_tty_mode=0620 \
		ac_cv_sizeof_int=4 ac_cv_sizeof_long=4 ac_cv_sizeof_time_t=8 ac_cv_sizeof_off_t=8 \
		ac_cv_func_select=no ac_cv_func_fork=no ac_cv_func_vfork=no ac_cv_func_sigaltstack=no ac_cv_func_sigsetjmp=no \
		ac_cv_header_setjmp_h=no ac_cv_func_timer_create=no ac_cv_func_setitimer=no \
		ac_cv_lib_timer_create=no ac_cv_lib_rt_timer_create=no \
		./configure --quiet --host=wasm32-wasi --build="$build_triple" \
		--with-features=normal --with-compiledby=PrivateDrive \
		--prefix=/usr --with-vim-name=vim --with-modified-by=PrivateDrive \
		--disable-gui --without-x --without-wayland --disable-darwin --disable-smack --disable-selinux \
		--disable-netbeans --disable-channel --disable-terminal --disable-xattr --disable-acl \
		--disable-xsmp --disable-xsmp-interact --disable-autoservername \
		--disable-perlinterp --disable-pythoninterp --disable-python3interp \
		--disable-rubyinterp --disable-luainterp --disable-tclinterp \
		--disable-mzschemeinterp --disable-cscope \
		--disable-nls --disable-libsodium --disable-canberra \
		--disable-gpm --disable-sysmouse --with-tlib=ncurses >"$build/vim-configure.log" 2>&1 ||
		{ tail -30 "$build/vim-configure.log" >&2; exit 1; }
	# Nothing of the computer that built it (its libraries, its system).
	if grep -E '(/opt/homebrew|/usr/local|MACOS_X)' auto/config.mk auto/config.h | grep -v '^auto/config.h:/\*'; then
		echo "vim's configure picked up this computer's libraries" >&2
		exit 1
	fi
	quietly "$build/vim-make.log" make -j"$jobs"
)

# The package: vim and xxd, the runtime and a system vimrc.
pkg="$build/package"
mkdir -p "$pkg/share/vim/$vim_runtime"
cp "$build/vim/src/vim" "$pkg/vim.wasm"
if grep -aqE "$HOME|$repo|/opt/homebrew" "$pkg/vim.wasm"; then
	echo "vim names a folder of this computer" >&2
	exit 1
fi
cp "$build/vim/src/xxd/xxd" "$pkg/xxd.wasm"
(
	cd "$build/vim/runtime"
	cp defaults.vim filetype.vim ftoff.vim ftplugin.vim ftplugof.vim indent.vim \
		indoff.vim scripts.vim "$pkg/share/vim/$vim_runtime/"
	cp -R syntax ftplugin indent colors autoload import compiler "$pkg/share/vim/$vim_runtime/"
)
find "$pkg/share/vim/$vim_runtime" -type d \( -name testdir -o -name generator \) -prune -exec rm -rf {} +
cp "$build/vim/LICENSE" "$pkg/share/vim/LICENSE"
cat >"$pkg/share/vim/vimrc" <<'VIMRC'
" PrivateDrive private terminal on a drive. This vim is built without
" viminfo (history, marks, registers) and persistent undo, so neither is
" ever saved, and is always restricted: no shell commands.
set nocompatible
set runtimepath=$VIMRUNTIME packpath=
set noloadplugins nomodeline noexrc
source $VIMRUNTIME/defaults.vim
" No swap files or backups on the drive: what's being edited stays in
" memory until it's written, and writing overwrites the file in place.
set noswapfile nobackup nowritebackup backupcopy=yes
set nofsync
set spellfile= viewdir=
VIMRC
cat >"$pkg/wasmer.toml" <<TOML
[package]
name = "privatedrive/vim"
version = "$vim_version"
description = "Vim for PrivateDrive's private terminal on drives: no viminfo, no persistent undo, restricted"
license = "Vim"

[[module]]
name = "vim"
source = "vim.wasm"
abi = "wasi"

[[module]]
name = "xxd"
source = "xxd.wasm"
abi = "wasi"

[[command]]
name = "vim"
module = "vim"
runner = "wasi"

[[command]]
name = "vi"
module = "vim"
runner = "wasi"

[[command]]
name = "view"
module = "vim"
runner = "wasi"

[[command]]
name = "vimdiff"
module = "vim"
runner = "wasi"

[[command]]
name = "xxd"
module = "xxd"
runner = "wasi"

[fs]
"/usr/share/vim" = "share/vim"
TOML
mkdir -p "$out"
(cd "$repo/crates/vault-shell" && cargo run --quiet --release --example pack-webc -- "$pkg/wasmer.toml" "$package.part")
mv "$package.part" "$package"
echo "$build_id" >"$built"
echo "$package"
