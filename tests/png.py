"""Reads a PNG screenshot Zygone wrote. Standard library only."""
import struct
import sys
import zlib


class Png:
    def __init__(self, path, width, height):
        with open(path, "rb") as f:
            raw = f.read()
        if raw[:8] != b"\x89PNG\r\n\x1a\n":
            sys.exit("not a PNG")
        parts = []
        ihdr = None
        pos = 8
        while pos + 8 <= len(raw):
            size, kind = struct.unpack(">I4s", raw[pos:pos + 8])
            body = raw[pos + 8:pos + 8 + size]
            pos += 12 + size
            if kind == b"IHDR":
                ihdr = body
            elif kind == b"IDAT":
                parts.append(body)
        if ihdr is None:
            sys.exit("no IHDR")
        fields = struct.unpack(">IIBBBBB", ihdr)
        if fields != (width, height, 8, 6, 0, 0, 0):
            sys.exit("wrong IHDR: %r" % (fields,))
        self.width, self.height, self.stride = width, height, 1 + width * 4
        self.pixels = zlib.decompress(b"".join(parts))
        if len(self.pixels) != self.stride * height:
            sys.exit("wrong pixel count: %d, wanted %d" %
                     (len(self.pixels), self.stride * height))
        for y in range(height):
            if self.pixels[y * self.stride] != 0:
                sys.exit("unexpected PNG filter %d in row %d" %
                         (self.pixels[y * self.stride], y))

    def at(self, x, y):
        i = y * self.stride + 1 + x * 4
        return tuple(self.pixels[i:i + 3])

    def colours(self, step=7):
        return {self.at(x, y) for y in range(0, self.height, step)
                for x in range(0, self.width, step)}


def expect(image, points):
    bad = [(p, image.at(*p), c) for p, c in points.items() if image.at(*p) != c]
    if bad:
        sys.exit("wrong pixels (place, got, wanted): %s" % bad)
