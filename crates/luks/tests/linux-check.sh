#!/bin/sh
# Linux's cryptsetup as the reference for tests/luks.rs, in a privileged
# Alpine container (Docker Desktop's Linux has dm-crypt).
#
#   linux-check.sh make <folder>    LUKS volumes of several kinds, each
#                                   holding the same files
#   linux-check.sh check <folder>   each one opened by cryptsetup, its
#                                   filesystem checked, its files hashed
set -eu
mode=$1
folder=$(cd "$2" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
docker run --rm --privileged -v "$folder:/work" -v "$here:/steps:ro" -e MODE="$mode" alpine:3.20 \
	sh -eu -c "apk add -q cryptsetup e2fsprogs dosfstools >/dev/null; sh /steps/linux-check-steps.sh"
