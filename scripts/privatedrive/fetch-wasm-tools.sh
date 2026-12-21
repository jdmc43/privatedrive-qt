#!/usr/bin/env bash
# Fetch the WebAssembly (WASIX) shell and tools of the private terminal on
# opened drives (crates/vault-shell) into target/toolbox/resources/wasm,
# bundled with the app as toolbox/wasm. Pinned by SHA-256 (Wasmer's registry
# names each image by its hash).
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
out="${CARGO_TARGET_DIR:-$repo/target}/toolbox/resources/wasm"
mkdir -p "$out"
# file  package@version  sha256
while read -r file package sha; do
	[ -n "$file" ] || continue
	if [ -f "$out/$file" ] && echo "$sha  $out/$file" | shasum -a 256 -c - >/dev/null 2>&1; then
		continue
	fi
	echo "Downloading $package"
	curl -fsSL -o "$out/$file.part" "https://cdn.wasmer.io/webcimages/$sha.webc"
	echo "$sha  $out/$file.part" | shasum -a 256 -c - >/dev/null
	mv "$out/$file.part" "$out/$file"
done <<'LIST'
wasmer-bash.webc       wasmer/bash@1.0.25         059606d132e2e6bc1afe3b432ee64dcb1b1b059815c8bb213cf3b24798ef21e1
wasmer-coreutils.webc  wasmer/coreutils@1.0.27    35028c4e6b9fa8cccdffdcab2007d1df3af31b3f2b22fb890d022d7ae723bbd3
wasmer-grep.webc       wasmer/grep@3.12.0         42a2dd5452990c94a51036cfb5eb9574899beccb5ce8f83f75995f7ac5e0e1ca
wasmer-sed.webc        wasmer/sed@4.9.0           3fc12256be87f6b8b7810d68d642359a6220f63b39a2ea6ef7a2bb6d79ec1393
wasmer-findutils.webc  wasmer/findutils@0.10.1    4d775bd4d37f26e043a2c54e220c554a67bbe349000930f87c6bc81e4a91c1fb
wasmer-ripgrep.webc    wasmer/ripgrep@15.2.1      18fcf24a6af0dceaa72601d3c286d179b1338575a9c56bb6a48caa8d6487aea0
wasmer-less.webc       wasmer/less@685.0.1        6a4d00fa1bc7cedd8f7561d0c539c999c778bf1708a3e3912e616b23a2aefc98
wasmer-nano.webc       wasmer/nano@8.7.1          a374e0462aeeb1b9c8df64f9a728e79b04f2181e5f741d5e3ec3512dedaf9053
LIST
cat >"$out/SOURCES.txt" <<'SOURCES'
WebAssembly tools of the PrivateDrive private terminal on opened drives:
unmodified packages from Wasmer's registry (https://wasmer.io), where each
links its source and license.

bash 1.0.25        https://wasmer.io/wasmer/bash@1.0.25         GPL-3.0
coreutils 1.0.27   https://wasmer.io/wasmer/coreutils@1.0.27    MIT (uutils)
grep 3.12.0        https://wasmer.io/wasmer/grep@3.12.0         GPL-3.0
sed 4.9.0          https://wasmer.io/wasmer/sed@4.9.0           GPL-3.0
findutils 0.10.1   https://wasmer.io/wasmer/findutils@0.10.1    MIT (uutils)
ripgrep 15.2.1     https://wasmer.io/wasmer/ripgrep@15.2.1      MIT/Unlicense
less 685.0.1       https://wasmer.io/wasmer/less@685.0.1        GPL-3.0 or Less license
nano 8.7.1         https://wasmer.io/wasmer/nano@8.7.1          GPL-3.0

privatedrive-vim.webc is built from source by
scripts/privatedrive/build-wasm-vim.sh: vim (Vim license,
https://github.com/vim/vim) and ncurses (MIT-style license,
https://invisible-island.net/ncurses/), with WASIX libc (Apache-2.0 / MIT,
https://github.com/wasix-org/wasix-libc). Its source and changes are in
that script.
SOURCES
# vim, built here (needs a few minutes and the WASIX toolchain the first time).
"$repo/scripts/privatedrive/build-wasm-vim.sh" >/dev/null
echo "wasm tools ready in $out"
