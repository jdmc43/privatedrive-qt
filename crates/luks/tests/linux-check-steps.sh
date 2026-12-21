#!/bin/sh
# The steps of linux-check.sh, on Linux: MODE (make or check) in /work.
set -eu
# Runs only on Linux as root: in a container, or a Linux test machine.
[ "$(uname -s)" = Linux ] && [ "$(id -u)" = 0 ] || { echo "$0: Linux and root only" >&2; exit 2; }
trap "s=\$?; set +e; umount /mnt/v 2>/dev/null; cryptsetup close pdcheck 2>/dev/null; exit \$s" EXIT
PASSWORD="correct horse battery staple violet"
SMALL="--luks2-metadata-size 16k --luks2-keyslots-size 1m"
mkdir -p /mnt/v
cd /work

if [ "$MODE" = make ]; then
	mkdir -p /src/docs/nested
	printf "hello from Linux\n" > /src/hello.txt
	printf "deep inside\n" > /src/docs/nested/deep.txt
	seq 1 20000 > /src/big.txt
	# name, size, filesystem, then luksFormat options
	make() {
		name=$1; size=$2; fs=$3; shift 3
		rm -f "$name"; truncate -s "$size" "$name"
		printf %s "$PASSWORD" | cryptsetup luksFormat -q --key-file=- "$@" "$name"
		printf %s "$PASSWORD" | cryptsetup open --key-file=- "$name" pdcheck
		case $fs in
		raw) ;;
		ext4) mke2fs -q -t ext4 -E root_owner=0:0,nodiscard -d /src /dev/mapper/pdcheck ;;
		vfat)
			mkfs.vfat -F 16 -s 2 -n PDCHECK /dev/mapper/pdcheck >/dev/null
			mount -o utf8 /dev/mapper/pdcheck /mnt/v && cp -r /src/. /mnt/v/ && umount /mnt/v ;;
		esac
		cryptsetup close pdcheck
	}
	make luks1-aes-xts-ext4.img 8M ext4 --type luks1 --hash sha256 --iter-time 50
	make luks2-default-4k-ext4.img 20M ext4 --type luks2 $SMALL --pbkdf-memory 65536 --iter-time 100
	make luks2-twofish-essiv-vfat.img 12M vfat --type luks2 $SMALL --pbkdf pbkdf2 --iter-time 50 \
		--cipher twofish-cbc-essiv:sha256 --key-size 256 --sector-size 512
	make luks2-serpent-xts-2k-ext4.img 20M ext4 --type luks2 $SMALL --pbkdf argon2i --pbkdf-memory 32768 \
		--iter-time 50 --cipher serpent-xts-plain64 --sector-size 2048
	# No filesystem: random writes, compared byte for byte.
	make luks2-aes-xts-4k-raw.img 4M raw --type luks2 $SMALL --pbkdf pbkdf2 --iter-time 50 --sector-size 4096
	make luks2-twofish-essiv-raw.img 4M raw --type luks2 $SMALL --pbkdf pbkdf2 --iter-time 50 \
		--cipher twofish-cbc-essiv:sha256 --key-size 256 --sector-size 512
	make luks1-serpent-cbc-plain64-raw.img 4M raw --type luks1 --iter-time 50 --cipher serpent-cbc-plain64 --key-size 256
	exit 0
fi

for name in *.img; do
	printf %s "$PASSWORD" | cryptsetup open --key-file=- "$name" pdcheck
	case $name in *-raw.img)
		echo "$name raw $(sha256sum /dev/mapper/pdcheck | cut -c1-64)"
		cryptsetup close pdcheck
		continue ;;
	esac
	if blkid /dev/mapper/pdcheck | grep -q vfat; then
		fsck.vfat -n /dev/mapper/pdcheck >/tmp/fsck 2>&1 && echo "$name fsck clean" || { echo "$name fsck FAILED"; cat /tmp/fsck; }
	else
		e2fsck -fn /dev/mapper/pdcheck >/tmp/fsck 2>&1 && echo "$name fsck clean" || { echo "$name fsck FAILED"; cat /tmp/fsck; }
	fi
	mount -o ro$(blkid /dev/mapper/pdcheck | grep -q vfat && echo ,utf8) /dev/mapper/pdcheck /mnt/v
	(cd /mnt/v && find . -type f ! -path "./lost+found/*" | sort | while read -r file; do
		echo "$name $(sha256sum "$file" | cut -c1-64) $file"
	done)
	umount /mnt/v
	cryptsetup close pdcheck
done
