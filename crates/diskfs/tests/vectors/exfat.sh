#!/bin/bash
# How exfat.img was made, on macOS: a 16 MiB RAM disk formatted by
# newfs_exfat, filled through macOS's exFAT driver, copied out.
set -eu
out="$(pwd)/${1:-exfat.img}"
dev=$(hdiutil attach -nomount ram://32768 | awk '{print $1}')
mnt=$(mktemp -d)
trap 'umount "$mnt" 2>/dev/null || true; hdiutil detach "$dev" >/dev/null 2>&1 || true; rmdir "$mnt"' EXIT
newfs_exfat -v PDEXFAT "$dev" >/dev/null
mount -t exfat "$dev" "$mnt"
cd "$mnt"
mkdir -p docs/nested "Ünïcødé folder" many
printf 'hello from macOS exFAT\n' > docs/hello.txt
printf 'deep\n' > docs/nested/deep.txt
printf 'unicode\n' > "Ünïcødé folder/naïve café.txt"
python3 -c "import random; r=random.Random(7); open('big.bin','wb').write(bytes(r.getrandbits(8) for _ in range(400_000)))"
# A file in two pieces: written, other files after it, then appended to.
python3 -c "open('frag.bin','wb').write(bytes(i % 251 for i in range(100_000)))"
for i in $(seq -w 1 300); do printf "file $i" > "many/file-$i.txt"; done
python3 -c "open('frag.bin','ab').write(bytes((i * 7) % 253 for i in range(100_000)))"
: > empty.txt
touch -m -t 202402291234.56 docs/hello.txt
cd /
umount "$mnt"
dd if="$dev" of="$out" bs=1m 2>/dev/null
