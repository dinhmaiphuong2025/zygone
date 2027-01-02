"""Clawd's colours are all there in Zygone's PNG, and nothing else is.
usage: test_shot.py PNG WIDTH HEIGHT"""
import sys
from png import Png

image = Png(sys.argv[1], int(sys.argv[2]), int(sys.argv[3]))
colours = image.colours()
wanted = {(0x1e, 0x1e, 0x1e), (0xd7, 0x77, 0x57)}
if not wanted <= colours or not colours <= wanted | {(0xbd, 0x68, 0x4c), (0, 0, 0)}:
    sys.exit("colours: %s" % sorted(colours))
