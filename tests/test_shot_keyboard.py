"""Checks that a screenshot of the desktop includes Zygone's keyboard.
usage: test_shot_keyboard.py PNG WIDTH HEIGHT"""
import struct
import sys
import zlib

path, width, height = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
raw = open(path, "rb").read()
if raw[:8] != b"\x89PNG\r\n\x1a\n":
    sys.exit("not a PNG")
pos = 8
idat = b""
while pos + 8 <= len(raw):
    size, kind = struct.unpack(">I4s", raw[pos:pos + 8])
    body = raw[pos + 8:pos + 8 + size]
    pos += 12 + size
    if kind == b"IHDR":
        w, h = struct.unpack(">II", body[:8])
        if (w, h) != (width, height):
            sys.exit("wrong size: %dx%d" % (w, h))
    elif kind == b"IDAT":
        idat += body
pixels = zlib.decompress(idat)
stride = 1 + width * 4


def pixel(x, y):
    row = pixels[y * stride:(y + 1) * stride]
    i = 1 + x * 4
    return tuple(row[i:i + 3])


# The guest's window is 0xff204060 in the keyboard test. A key's opaque
# fill is 0x262626.
if pixel(width // 2, 10) != (32, 64, 96):
    sys.exit("the guest is not at the top")
found = False
for y in range(height // 2, height, 5):
    for x in range(0, width, 5):
        if pixel(x, y) == (38, 38, 38):
            found = True
            break
    if found:
        break
if not found:
    sys.exit("no keyboard keys in the bottom half")
