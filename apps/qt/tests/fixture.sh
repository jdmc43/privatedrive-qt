#!/bin/bash
# The test folders the suite browses: made fresh in <dir> (test data only).
# usage: fixture.sh <dir>
set -e
root=${1:?a folder to make the fixture in}
[ -d "$root" ] && chmod -R u+rwx "$root"
rm -rf "$root"; mkdir -p "$root/files/Folder A" "$root/files/Folder B" "$root/edge" "$root/docs"
cd "$root/files"
: >"Folder A/inside.txt"
head -c 300000 /dev/zero >archive.zip
# A real picture (green stripes), padded to its size in the tests' order.
python3 - <<'PY'
import struct, zlib
w, h = 64, 48
rows = b"".join(b"\0" + b"".join(bytes([30, 200 if (x // 8) % 2 else 120, 40]) for x in range(w)) for _ in range(h))
chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff)
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")
open("forest.png", "wb").write(png + b"\0" * (10000 - len(png)))
PY
printf 'hello\n' >notes.txt
head -c 30000 /dev/zero >ocean.png
head -c 112 /dev/zero >photo.png
printf '%%PDF-1.4' >report.pdf
head -c 19000 /dev/zero >sunset.png
: >.hidden-test
# A real PDF of two pages, to zoom.
python3 - "$root/docs/paper.pdf" <<'PY'
import sys
pages = 2
objects = ["<< /Type /Catalog /Pages 2 0 R >>",
	"<< /Type /Pages /Kids [%s] /Count %d >>" % (" ".join("%d 0 R" % (3 + 2 * i) for i in range(pages)), pages)]
for i in range(pages):
	text = b"BT /F1 36 Tf 72 700 Td (Page %d) Tj ET" % (i + 1)
	objects.append("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents %d 0 R /Resources << /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >> >>" % (4 + 2 * i))
	objects.append("<< /Length %d >>\nstream\n%s\nendstream" % (len(text), text.decode()))
out = b"%PDF-1.4\n"
offsets = []
for number, body in enumerate(objects, 1):
	offsets.append(len(out))
	out += b"%d 0 obj\n%s\nendobj\n" % (number, body.encode())
xref = len(out)
out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1) + b"".join(b"%010d 00000 n \n" % o for o in offsets)
out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objects) + 1, xref)
open(sys.argv[1], "wb").write(out)
PY
cd "$root/edge"
mkdir "Plain" "With Space" 'Quote "and" apostrophe'"'"'s' 'Percent %20 hash #1' 'Ünïcödé 文件' "Locked" "Fake.app" "Sym target"
mkdir -p "Deep/a/b/c/d" "Fake.app/Contents"
: >"Sym target/inside.txt"; printf 'deep' >"Deep/a/b/c/d/deep.txt"; printf '{}' >"Fake.app/Contents/Info.plist"
ln -s "Sym target" "Link to folder"; ln -s "nowhere" "Broken link"; ln -s "../files/notes.txt" "Link to file"
printf 'x' >"tab	name.txt"
chmod 000 Locked
