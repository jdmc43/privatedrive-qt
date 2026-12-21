#!/usr/bin/env python3
"""Pictures for the memory scenario (test data only), made in <dir>:
bomb.png (a header claiming 60000 x 60000 pixels), big.png (9000 x 7000),
big.jpg (the same, as JPEG) and small-01..60.png (300 x 300)."""
import os, struct, subprocess, sys, zlib

out = sys.argv[1]
os.makedirs(out, exist_ok=True)
chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff)

def png(path, w, h, rows=None):
    if rows is None:
        row = b"\0" + bytes([40, 120, 200]) * w
        rows = zlib.compress(row * h, 1)
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", rows) + chunk(b"IEND", b"")
    open(path, "wb").write(data)

png(os.path.join(out, "bomb.png"), 60000, 60000, rows=zlib.compress(b"\0" * 1000))
png(os.path.join(out, "big.png"), 9000, 7000)
big_png, big_jpg = os.path.join(out, "big.png"), os.path.join(out, "big.jpg")
if sys.platform == "darwin":
    convert = ["sips", "-s", "format", "jpeg", big_png, "--out", big_jpg]
else:
    convert = ["ffmpeg", "-loglevel", "error", "-y", "-i", big_png, big_jpg]
subprocess.run(convert, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
for n in range(1, 61):
    png(os.path.join(out, "small-%02d.png" % n), 300, 300)
