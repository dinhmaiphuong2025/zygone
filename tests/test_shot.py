"""Checks the PNG screenshot Zygone wrote. usage: test_shot.py PNG WIDTH HEIGHT"""
import struct
import sys
import zlib


def chunks(data):
    pos = 8
    while pos + 8 <= len(data):
        size, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + size]
        yield kind, body
        pos += 12 + size


path, width, height = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
raw = open(path, "rb").read()
if raw[:8] != b"\x89PNG\r\n\x1a\n":
    sys.exit("not a PNG")
parts = list(chunks(raw))
ihdr = dict(parts)[b"IHDR"]
w, h, depth, colour, compression, filtering, interlace = struct.unpack(
    ">IIBBBBB", ihdr)
if (w, h, depth, colour, compression, filtering, interlace) != (
        width, height, 8, 6, 0, 0, 0):
    sys.exit("wrong IHDR: %r" % ((w, h, depth, colour, compression, filtering,
                                  interlace),))
idat = b"".join(body for kind, body in parts if kind == b"IDAT")
pixels = zlib.decompress(idat)
stride = 1 + width * 4
if len(pixels) != stride * height:
    sys.exit("wrong pixel count: %d, wanted %d" % (len(pixels), stride * height))
colours = set()
for y in range(0, height, 7):
    row = pixels[y * stride:(y + 1) * stride]
    if row[0] != 0:
        sys.exit("unexpected PNG filter %d in row %d" % (row[0], y))
    for x in range(0, width, 7):
        i = 1 + x * 4
        colours.add(tuple(row[i:i + 3]))
wanted = {(0x1e, 0x1e, 0x1e), (0xd7, 0x77, 0x57)}
allowed = wanted | {(0xbd, 0x68, 0x4c), (0, 0, 0)}
if not wanted <= colours or not colours <= allowed:
    sys.exit("colours: %s" % sorted(colours))
print("png %dx%d, %d bytes" % (width, height, len(raw)))
