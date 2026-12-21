#!/bin/sh
# A whole disk as Linux makes one, for the disk tests in sd-core: a GPT
# disk image with a LUKS2 partition (Argon2id, 4 KiB sectors, ext4), a
# plain FAT partition between them that must never change, and a LUKS1
# partition (FAT). Made and checked by cryptsetup in a privileged Alpine
# container (Docker Desktop's Linux has dm-crypt).
#
#   linux-disk.sh make <folder>    disk.img; prints "part <n> <start> <size>"
#   linux-disk.sh check <folder>   each LUKS partition opened by cryptsetup,
#                                  its filesystem checked, its files hashed
set -eu
mode=$1
folder=$(cd "$2" && pwd)
# The steps (linux-disk-steps.sh) run in Alpine through Docker; or with
# PD_NATIVE=1, here (as root on Linux, with cryptsetup, e2fsprogs,
# dosfstools, sfdisk, jq and util-linux's losetup).
here=$(cd "$(dirname "$0")" && pwd)
if [ "${PD_NATIVE:-}" = 1 ]; then
	MODE="$mode" WORK="$folder" sh "$here/linux-disk-steps.sh"
else
	docker run --rm --privileged -v "$folder:/work" -v "$here:/steps:ro" -e MODE="$mode" -e WORK=/work alpine:3.20 \
		sh -eu -c "apk add -q cryptsetup e2fsprogs dosfstools sfdisk jq losetup >/dev/null; sh /steps/linux-disk-steps.sh"
fi
