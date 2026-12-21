#!/bin/sh
# Make the LUKS test volumes with Linux's cryptsetup, in a privileged
# Alpine container (Docker Desktop's Linux has dm-crypt). Each holds the
# same files; tests/luks.rs reads them.
#
#   sh crates/luks/tests/vectors/make-luks.sh
set -eu
cd "$(dirname "$0")"
docker run --rm --privileged -v "$PWD:/out" alpine:3.20 \
	sh -eu -c "apk add -q cryptsetup e2fsprogs dosfstools xz jq >/dev/null; sh /out/make-luks-steps.sh"
ls -la *.img.xz
