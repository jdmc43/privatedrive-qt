#!/bin/sh
# The steps of make-luks.sh, on Linux: the volumes, written to /out.
set -eu
# Runs only on Linux as root: in a container, or a Linux test machine.
[ "$(uname -s)" = Linux ] && [ "$(id -u)" = 0 ] || { echo "$0: Linux and root only" >&2; exit 2; }
# The mapping lives in the shared Linux VM; close it whatever happens.
trap "s=\$?; set +e; umount /mnt/v 2>/dev/null; cryptsetup close vector 2>/dev/null; exit \$s" EXIT
PASSWORD="correct horse battery staple violet"
SECOND="second password for slot one"

mkdir -p /src/docs/nested
printf "hello from Linux\n" > /src/hello.txt
printf "deep inside\n" > /src/docs/nested/deep.txt
printf "unicode name\n" > "/src/Ünïcødé.txt"
seq 1 20000 > /src/big.txt
# The LUKS1 volumes hold less: their ciphers matter, not their size.
mkdir -p /small && cp -r /src/. /small/ && seq 1 3000 > /small/big.txt

# Small volumes, so they can live in git: the header areas as small as
# cryptsetup allows for one or two keyslots, and a 2.5 MiB filesystem.
SMALL="--luks2-metadata-size 16k --luks2-keyslots-size 1m"

# Unused keyslot space is random, which does not compress: zero it (it is
# never read). Used areas come from the header: offset and size in bytes.
zero_unused() {
	if cryptsetup luksDump "$1" | grep -q "^Version:.*1"; then
		cryptsetup luksDump "$1" > /tmp/dump
		bytes=$(($(awk "/^MK bits:/ {print \$3}" /tmp/dump) / 8))
		at=4096
		end=$(($(awk "/^Payload offset:/ {print \$3}" /tmp/dump) * 512))
		awk -v bytes="$bytes" "/Key material offset:/ {o = \$4} /AF stripes:/ && o {print o * 512, int((bytes * \$3 + 511) / 512) * 512; o = 0}" /tmp/dump > /tmp/used
	else
		cryptsetup luksDump --dump-json-metadata "$1" > /tmp/meta.json
		at=$(jq ".config.json_size | tonumber + 4096 | . * 2" /tmp/meta.json)
		end=$(jq -r ".segments[\"0\"].offset" /tmp/meta.json)
		jq -r "[.keyslots[].area | [(.offset|tonumber), (.size|tonumber)]] | sort | .[] | @tsv" /tmp/meta.json > /tmp/used
	fi
	echo "$end 0" >> /tmp/used
	sort -n /tmp/used | while read -r offset size; do
		[ "$offset" -gt "$at" ] && dd if=/dev/zero of="$1" bs=512 seek=$((at / 512)) \
			count=$(((offset - at) / 512)) conv=notrunc 2>/dev/null
		at=$((offset + size))
	done
}

# name, filesystem, then luksFormat options
make() {
	name=$1; fs=$2; shift 2
	img=/tmp/$name.img
	rm -f "$img"; truncate -s ${SIZE:-4M} "$img"
	printf %s "$PASSWORD" | cryptsetup luksFormat -q --key-file=- "$@" "$img"
	printf %s "$PASSWORD" | cryptsetup open --key-file=- "$img" vector
	case $fs in
	ext4) mke2fs -q -t ext4 -E root_owner=0:0,nodiscard,lazy_itable_init=1 -d /src /dev/mapper/vector ;;
	vfat|vfat-small)
		[ $fs = vfat ] && from=/src || from=/small
		mkfs.vfat -F 12 -n PDTEST /dev/mapper/vector >/dev/null
		mkdir -p /mnt/v && mount -o utf8 /dev/mapper/vector /mnt/v
		cp -r $from/. /mnt/v/ && umount /mnt/v ;;
	esac
	cryptsetup close vector
	zero_unused "$img"
	xz -9 -c "$img" > "/out/$name.img.xz"
	echo "$name: $(cryptsetup luksDump "$img" | grep -E "^Version|cipher:|Cipher name|Cipher mode|PBKDF:|sector:" | tr -s " \t" " " | tr "\n" ";")"
}

make luks2-argon2id-aes-xts-4k-ext4 ext4 --type luks2 $SMALL --pbkdf argon2id \
	--pbkdf-memory 65536 --pbkdf-parallel 4 --iter-time 100 --sector-size 4096 --label PrivateDriveTest
# A second password, in a PBKDF2 keyslot.
printf %s "$SECOND" > /tmp/second
printf %s "$PASSWORD" | cryptsetup luksAddKey -q --key-file=- --pbkdf pbkdf2 --iter-time 50 \
	/tmp/luks2-argon2id-aes-xts-4k-ext4.img /tmp/second
zero_unused /tmp/luks2-argon2id-aes-xts-4k-ext4.img
xz -9 -c /tmp/luks2-argon2id-aes-xts-4k-ext4.img > /out/luks2-argon2id-aes-xts-4k-ext4.img.xz

make luks2-pbkdf2-serpent-xts-512-vfat vfat --type luks2 $SMALL --pbkdf pbkdf2 --hash sha512 \
	--iter-time 50 --cipher serpent-xts-plain64 --key-size 512 --sector-size 512

# LUKS1: payload after 2 MiB; small keys keep the keyslots small.
L1="--type luks1 --iter-time 50 --key-size 256"
SIZE=3M make luks1-aes-xts-plain64-sha256 vfat-small $L1 --hash sha256 --cipher aes-xts-plain64
SIZE=3M make luks1-aes-cbc-essiv-sha1 vfat-small $L1 --hash sha1 --cipher aes-cbc-essiv:sha256 --key-size 128
SIZE=3M make luks1-serpent-cbc-plain64-sha512 vfat-small $L1 --hash sha512 --cipher serpent-cbc-plain64
SIZE=3M make luks1-twofish-xts-plain-sha1 vfat-small $L1 --hash sha1 --cipher twofish-xts-plain
