#!/bin/sh
# The steps of linux-disk.sh, on Linux: MODE (make or check) in WORK.
set -eu
# Runs only on Linux as root: in a container, or a Linux test machine.
[ "$(uname -s)" = Linux ] && [ "$(id -u)" = 0 ] || { echo "$0: Linux and root only" >&2; exit 2; }
# Only the loop devices made here are detached: in a container the kernel,
# and its other loop devices, are the host ones.
LOOPS=$(mktemp)
trap "s=\$?; set +e; umount /mnt/v 2>/dev/null; cryptsetup close pddisk 2>/dev/null; xargs -r -n1 losetup -d < \$LOOPS 2>/dev/null; rm -f \$LOOPS; exit \$s" EXIT
PASSWORD="correct horse battery staple violet"
SMALL="--luks2-metadata-size 16k --luks2-keyslots-size 1m"
mkdir -p /mnt/v
cd "$WORK"

# Each partition as its own loop device: no partition nodes in a container.
part() {
	sfdisk -J disk.img | jq -r ".partitiontable.partitions[$1] | \"\(.start * 512) \(.size * 512)\""
}
loop() {
	set -- $(part "$1")
	# A container sees only the loop nodes that existed when it started.
	free=$(losetup -f)
	[ -e "$free" ] || mknod "$free" b 7 "${free#/dev/loop}"
	dev=$(losetup --show -o "$1" --sizelimit "$2" "$free" disk.img)
	echo "$dev" >> "$LOOPS"
	echo "$dev"
}

if [ "$MODE" = make ]; then
	mkdir -p /src/docs
	printf "hello from Linux\n" > /src/hello.txt
	printf "in a folder\n" > /src/docs/note.txt
	seq 1 20000 > /src/big.txt
	rm -f disk.img && truncate -s 64M disk.img
	sfdisk -q disk.img <<EOF
label: gpt
size=28MiB, type=CA7D7CCB-63ED-4C53-861C-1742536059CC, name=linux-luks2
size=8MiB, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name=canary
size=20MiB, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name=linux-luks1
EOF
	dev=$(loop 0)
	printf %s "$PASSWORD" | cryptsetup luksFormat -q --key-file=- --type luks2 $SMALL \
		--pbkdf-memory 65536 --iter-time 100 --sector-size 4096 "$dev"
	printf %s "$PASSWORD" | cryptsetup open --key-file=- "$dev" pddisk
	mke2fs -q -t ext4 -E root_owner=0:0,nodiscard -d /src /dev/mapper/pddisk
	cryptsetup close pddisk

	dev=$(loop 1)
	mkfs.vfat -F 16 -s 1 -n CANARY "$dev" >/dev/null
	mount "$dev" /mnt/v && cp /src/hello.txt /mnt/v/ && umount /mnt/v

	dev=$(loop 2)
	printf %s "$PASSWORD" | cryptsetup luksFormat -q --key-file=- --type luks1 --iter-time 50 "$dev"
	printf %s "$PASSWORD" | cryptsetup open --key-file=- "$dev" pddisk
	mkfs.vfat -F 16 -s 2 -n PDLUKS1 /dev/mapper/pddisk >/dev/null
	mount -o utf8 /dev/mapper/pddisk /mnt/v && cp -r /src/. /mnt/v/ && umount /mnt/v
	cryptsetup close pddisk
	for n in 0 1 2; do echo "part $((n + 1)) $(part $n)"; done
	exit 0
fi

for n in 0 2; do
	dev=$(loop $n)
	printf %s "$PASSWORD" | cryptsetup open --key-file=- "$dev" pddisk
	if blkid /dev/mapper/pddisk | grep -q vfat; then
		fsck.vfat -n /dev/mapper/pddisk >/tmp/fsck 2>&1 && echo "part$((n + 1)) fsck clean" || { echo "part$((n + 1)) fsck FAILED"; cat /tmp/fsck; }
		mount -o ro,utf8 /dev/mapper/pddisk /mnt/v
	else
		e2fsck -fn /dev/mapper/pddisk >/tmp/fsck 2>&1 && echo "part$((n + 1)) fsck clean" || { echo "part$((n + 1)) fsck FAILED"; cat /tmp/fsck; }
		mount -o ro /dev/mapper/pddisk /mnt/v
	fi
	(cd /mnt/v && find . -type f ! -path "./lost+found/*" | sort | while read -r file; do
		echo "part$((n + 1)) $(sha256sum "$file" | cut -c1-64) $file"
	done)
	umount /mnt/v
	cryptsetup close pddisk
done
