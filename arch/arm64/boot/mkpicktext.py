#!/usr/bin/env python3
"""mkpicktext.py FONT OUT.h -- the words of the K40's start menu as pictures: 4-bit coverage, runs of one value (high nibble the
value, low nibble the length less one). FONT is Noto Sans SC (SIL Open Font License 1.1), a variable font. The result is in the
repository (shared/pick_text.h), so that nobody needs the font or Pillow to build the menu; run this after changing a word."""
import sys
from PIL import Image, ImageDraw, ImageFont

WORDS = (('ios165', 'iOS 16.5', 112, 500), ('ios27', 'iOS 27', 112, 500), ('android', 'Android', 112, 500),
         ('title', '选择要启动的系统', 58, 400), ('keys', '音量键选择　　电源键启动', 46, 400), ('left', '秒后进入 Android', 46, 400))
DIGITS = '0123456'

def picture(font, text, size, weight):
    f = ImageFont.truetype(font, size); f.set_variation_by_axes([weight])
    top, bottom = f.getmetrics(); w = int(f.getlength(text)) + 4
    im = Image.new('L', (w, top + bottom), 0); ImageDraw.Draw(im).text((2, 0), text, 255, font=f)
    box = im.getbbox(); im = im.crop((box[0], 0, box[2], top + bottom))
    rows = [y for y in range(im.height) if im.crop((0, y, im.width, y + 1)).getbbox()]
    return im.crop((0, rows[0], im.width, rows[-1] + 1))

def runs(im):
    v = [(p + 8) // 17 for p in im.tobytes()]; out = bytearray(); i = 0
    while i < len(v):
        n = 1
        while i + n < len(v) and v[i + n] == v[i] and n < 16: n += 1
        out.append(v[i] << 4 | n - 1); i += n
    return bytes(out)

def main():
    font, out = sys.argv[1:3]; body = []; table = []
    items = [(n, picture(font, t, s, w)) for n, t, s, w in WORDS]
    # the digits all as tall as the tallest, so that they stand on one line
    f = ImageFont.truetype(font, 46); f.set_variation_by_axes([500])
    for d in DIGITS:
        im = Image.new('L', (int(f.getlength(d)) + 2, 40), 0); ImageDraw.Draw(im).text((1, 36), d, 255, font=f, anchor='ls'); items.append(('digit' + d, im))
    items.append(('starting', picture(font, '正在启动…', 58, 400)))
    for name, im in items:
        r = runs(im); body.append('static const uint8_t pick_%s[] = {\n%s};\n' % (name, ''.join('\t' + ', '.join('0x%02x' % b for b in r[i:i + 20]) + ',\n' for i in range(0, len(r), 20))))
        table.append('#define PICK_TEXT_%s { %d, %d, pick_%s, sizeof(pick_%s) }\n' % (name.upper(), im.width, im.height, name, name))
    text = ('/* Made by arch/arm64/boot/mkpicktext.py from Noto Sans SC (Copyright 2014-2021 Adobe, SIL Open Font License 1.1).\n'
            ' * Do not edit. 4-bit coverage in runs: the high nibble the value, the low one the length less one. */\n#pragma once\n\n'
            'struct pick_text { uint16_t w, h; const uint8_t *runs; uint32_t n; };\n\n' + '\n'.join(body) + '\n' + ''.join(table))
    open(out, 'w', encoding='ascii', newline='\n').write(text); print(out, len(text), 'bytes;', sum(len(runs(i)) for _, i in items), 'in the program')

if __name__ == '__main__': main()
