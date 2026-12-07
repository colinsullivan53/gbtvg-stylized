#!/usr/bin/env python3
# mkicon.py: draws gblaunch.ico (a slime drop on a dark tile), PNG entries, no external libraries
# SPDX-License-Identifier: GPL-3.0-or-later
import math, os, struct, sys, zlib

SIZES = (16, 20, 24, 32, 40, 48, 64, 256)
SS = 4  # supersamples per axis


def mix(a, b, t):
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(len(a)))


def over(dst, src, a):
    return mix(dst, src, a)


def in_tile(x, y):
    r, m = 0.22, 0.03
    cx, cy = min(max(x, m + r), 1 - m - r), min(max(y, m + r), 1 - m - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def in_drop(x, y):
    cx, cy, r, tip = 0.5, 0.60, 0.25, 0.13
    if (x - cx) ** 2 + (y - cy) ** 2 <= r * r:
        return True
    d = cy - tip
    l2 = d * d - r * r
    if y <= tip or y > tip + l2 / d:
        return False
    return abs(x - cx) <= (y - tip) * r / math.sqrt(l2)


def in_shine(x, y):
    return ((x - 0.405) / 0.055) ** 2 + ((y - 0.56) / 0.10) ** 2 <= 1


def pixel(px, py, n):
    acc = [0.0, 0.0, 0.0, 0.0]
    for sy in range(SS):
        for sx in range(SS):
            x, y = (px + (sx + 0.5) / SS) / n, (py + (sy + 0.5) / SS) / n
            if not in_tile(x, y):
                continue
            c = mix((0x1C, 0x24, 0x20), (0x0C, 0x0F, 0x0E), y)
            if not in_tile((x - 0.5) * 1.06 + 0.5, (y - 0.5) * 1.06 + 0.5):
                c = (0x2E, 0x4A, 0x2A)  # rim
            if in_drop(x, y):
                c = mix((0xC6, 0xFF, 0x7A), (0x3A, 0xA8, 0x1E), min(1, max(0, (y - 0.15) / 0.7 + (x - 0.5) * 0.4)))
                if in_shine(x, y):
                    c = over(c, (255, 255, 255), 0.55)
            acc[0] += c[0]; acc[1] += c[1]; acc[2] += c[2]; acc[3] += 255
    k = SS * SS
    a = acc[3] / k
    if a == 0:
        return (0, 0, 0, 0)
    f = 255 / acc[3]
    return (round(acc[0] * f), round(acc[1] * f), round(acc[2] * f), round(a))


def png(n):
    rows = b''
    for y in range(n):
        rows += b'\0' + bytes(v for x in range(n) for v in pixel(x, y, n))
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', n, n, 8, 6, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(rows, 9)) + chunk(b'IEND', b''))


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), 'gblaunch.ico')
    imgs = [png(n) for n in SIZES]
    head = struct.pack('<HHH', 0, 1, len(imgs))
    off = 6 + 16 * len(imgs)
    for n, d in zip(SIZES, imgs):
        head += struct.pack('<BBBBHHII', n % 256, n % 256, 0, 0, 1, 32, len(d), off)
        off += len(d)
    with open(out, 'wb') as f:
        f.write(head + b''.join(imgs))
    print(out)


if __name__ == '__main__':
    main()
