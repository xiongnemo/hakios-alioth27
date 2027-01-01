#!/usr/bin/env python3
"""The picture the alioth's video unit encoded (venus=1 venus_step=5, drivers/board/venus_encode.h): out of a run's log, and
against what was given to the encoder.

  tools/venus-stream.py LOG OUT.h264         the bytes of its "venus: h264" lines, checked against the length and the checksum the
                                             driver says, and what H.264's own headers say they are
  tools/venus-stream.py --picture PICTURE    what a decoder made of them (640 x 480, NV12 or I420) against the picture the driver
                                             made up: how far off each of its planes is

Between the two goes a decoder that is not ours, on any computer that has one, for example

  ffmpeg -i OUT.h264 -pix_fmt nv12 -f rawvideo PICTURE

Status 0 when the bytes are whole and are one picture of H.264 of that size; with --picture, when it is the driver's picture.
"""
import argparse
import math
import re
import sys
import zlib
from pathlib import Path

WIDTH, HEIGHT = 640, 480
LINE = re.compile(r'venus: h264 ([0-9a-f]{4}) ((?:[0-9a-f]{2}){1,64})\s*$')
DONE = re.compile(r'venus: step=5 the picture is (\d+) bytes of H\.264, crc ([0-9a-f]{8})')
LEAST_PSNR = 30.0                       # in dB: what two megabits a second keep of eight bars is far above it


def from_log(text):
    """(the stream, what is wrong with it or None): its parameters, if they came by themselves, and the picture behind them. A
    log may hold a run's lines twice, where the loader kept them and where they were written."""
    pieces, piece, wrong = [], bytearray(), 'no "venus: step=5 the picture is ..." line: the encoder has given no picture'
    for line in text.splitlines():
        found = LINE.search(line)
        if found:
            at, data = int(found[1], 16), bytes.fromhex(found[2])
            if at == 0:
                piece = bytearray()
                pieces.append(piece)
            if at != len(piece):
                return b'', f'the line at {at:#x} follows {len(piece):#x} bytes: a line of the log is missing'
            piece += data
            continue
        found = DONE.search(line)
        if found:
            length, crc = int(found[1]), int(found[2], 16)
            if not pieces:
                return b'', 'the picture is said and its lines are not there'
            stream = b''.join(pieces)
            if len(pieces[-1]) != length:
                wrong = f'{len(pieces[-1])} of the picture\'s {length} bytes are in the log'
                return stream, wrong
            if zlib.crc32(pieces[-1]) != crc:
                return stream, f'the checksum is {zlib.crc32(pieces[-1]):08x} and not {crc:08x}'
            return stream, None
    return b'', wrong


def units(stream):
    """H.264's units: [(kind, the bytes behind its first)]."""
    starts = [m.end() for m in re.finditer(b'\0\0\1', stream)]
    ends = [m.start() for m in re.finditer(b'\0\0\1', stream)][1:] + [len(stream)]
    return [(stream[a] & 0x1f, stream[a + 1:b].rstrip(b'\0')) for a, b in zip(starts, ends) if a < b]


class Bits:
    """What an H.264 header is written in, without the bytes put in so that no start code is in it."""

    def __init__(self, data):
        self.bits = ''.join(f'{byte:08b}' for byte in data.replace(b'\0\0\3', b'\0\0'))
        self.at = 0

    def u(self, count):
        if self.at + count > len(self.bits):
            raise ValueError('a header that ends too early')
        value = int(self.bits[self.at:self.at + count] or '0', 2)
        self.at += count
        return value

    def ue(self):
        zeros = 0
        while self.u(1) == 0:
            zeros += 1
        return (1 << zeros) - 1 + self.u(zeros)

    def se(self):
        value = self.ue()
        return (value + 1) // 2 if value & 1 else -(value // 2)


def parameters(data):
    """Of a sequence's parameters (H.264, 7.3.2.1.1): (profile, level, width, height)."""
    b = Bits(data)
    profile, _, level, _ = b.u(8), b.u(8), b.u(8), b.ue()
    chroma = 1
    if profile in (100, 110, 122, 244, 44, 83, 86, 118, 128):
        chroma = b.ue()
        if chroma == 3:
            b.u(1)
        b.ue(), b.ue(), b.u(1)
        if b.u(1):
            for which in range(12 if chroma == 3 else 8):
                last = following = 8
                for _ in range((16 if which < 6 else 64) if b.u(1) else 0):
                    following = (last + b.se()) % 256 if following else 0
                    last = following or last
    b.ue()
    order = b.ue()
    if order == 0:
        b.ue()
    elif order == 1:
        b.u(1), b.se(), b.se()
        for _ in range(b.ue()):
            b.se()
    b.ue(), b.u(1)
    across, down, frames = b.ue() + 1, b.ue() + 1, b.u(1)
    if not frames:
        b.u(1)
    b.u(1)
    width, height = across * 16, down * 16 * (2 - frames)
    if b.u(1):
        x, y = (1 if chroma in (0, 3) else 2), (2 if chroma == 1 else 1) * (2 - frames)
        width, height = width - x * (b.ue() + b.ue()), height - y * (b.ue() + b.ue())
    return profile, level, width, height


def made_up():
    """The driver's picture (made_up() there): its light, and its two colours at half the lines and columns."""
    light = bytearray()
    for y in range(HEIGHT):
        for bar in range(8):
            light += bytes([235 if y < 16 else 16 if y >= HEIGHT - 16 else 40 + 24 * bar if y < HEIGHT // 2 else 232 - 24 * bar]) * 80
    blue = b''.join(bytes([168 if bar & 1 else 88]) * 40 for bar in range(8)) * (HEIGHT // 2)
    red = b''.join(bytes([158 if bar & 2 else 98]) * 40 for bar in range(8)) * (HEIGHT // 2)
    return bytes(light), blue, red


def psnr(one, other):
    square = sum((a - b) ** 2 for a, b in zip(one, other)) / len(one)
    return math.inf if square == 0 else 10 * math.log10(255 ** 2 / square)


def compare(picture):
    """[(how it was read, the three planes' PSNR)], the best first: as NV12 and as I420, and each with its colours the other way
    round, which is a fault one should be told by name."""
    light, blue, red = made_up()
    points, half = WIDTH * HEIGHT, WIDTH * HEIGHT // 4
    of_light, colour = psnr(picture[:points], light), picture[points:]
    ways = {'NV12': (colour[0::2], colour[1::2]), 'I420': (colour[:half], colour[half:])}
    result = []
    for name, (one, two) in ways.items():
        result.append((name, (of_light, psnr(one, blue), psnr(two, red))))
        result.append((f'{name} WITH ITS COLOURS THE OTHER WAY ROUND', (of_light, psnr(two, blue), psnr(one, red))))
    return sorted(result, key=lambda way: -min(way[1]))


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--picture', metavar='PICTURE', type=Path)
    parser.add_argument('log', nargs='?', type=Path)
    parser.add_argument('out', nargs='?', type=Path)
    given = parser.parse_args(arguments)
    if (given.picture is None) == (given.log is None or given.out is None) or (given.picture and given.log):
        parser.error('LOG OUT.h264, or --picture PICTURE')
    if given.picture:
        picture = given.picture.read_bytes()
        if len(picture) != WIDTH * HEIGHT * 3 // 2:
            print(f'{len(picture)} bytes, and one picture of {WIDTH} x {HEIGHT} is {WIDTH * HEIGHT * 3 // 2}')
            return 1
        name, (light, blue, red) = compare(picture)[0]
        good = min(light, blue, red) >= LEAST_PSNR and 'OTHER WAY' not in name
        print(f'read as {name}: light {light:.1f} dB, blue {blue:.1f} dB, red {red:.1f} dB: '
              f'{"the picture the driver made up" if good else "NOT THE PICTURE THE DRIVER MADE UP"}')
        return 0 if good else 1
    stream, wrong = from_log(given.log.read_text(errors='replace'))
    if stream:
        given.out.write_bytes(stream)
    if wrong:
        print(f'{given.log}: {wrong}')
        return 1
    found = units(stream)
    print(f'{given.out}: {len(stream)} bytes, whole by their checksum; units ' + ', '.join(f'{kind} ({len(data)} bytes)' for kind, data in found))
    size = None
    for kind, data in found:
        if kind == 7:
            try:
                profile, level, *size = parameters(data)
                print(f'  its parameters: profile {profile}, level {level / 10:g}, {size[0]} x {size[1]}')
            except ValueError as problem:
                print(f'  its parameters: {problem}')
    if size != [WIDTH, HEIGHT] or not {5, 7, 8} <= {kind for kind, _ in found}:
        print(f'NOT one picture of {WIDTH} x {HEIGHT} with its parameters')
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
