"""A screenshot of the desktop includes Zygone's keyboard where it is drawn.
usage: test_shot_keyboard.py PNG WIDTH HEIGHT"""
import sys
from png import Png, expect

image = Png(sys.argv[1], int(sys.argv[2]), int(sys.argv[3]))
w, h = image.width, image.height
short, long = sorted((w, h))
u = min(short / 360, long / 780)  # menu_u(), as osk.c counts it
top = h - round((194 if w > h else 250) * u)
unit = (w / u - 2 * 12 - 9 * 4) / 10  # one key in u; OSK_EDGE, OSK_GAP
x = round((12 + unit / 2) * u)
# The first key of the strip and of qwerty: inside each key, above its glyph.
expect(image, {
    (w // 2, 10): (32, 64, 96),
    (w // 2, top - 10): (32, 64, 96),
    (x, top + round(12 * u)): (38, 38, 38),
    (x, top + round(56 * u)): (38, 38, 38),
})
