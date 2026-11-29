#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""BMP(32bit BGRA, top-down) -> PNG。探针截图用，避免额外依赖 Pillow。"""
import struct, zlib, sys, glob, os

def read_bmp(path):
    d = open(path, 'rb').read()
    off = struct.unpack_from('<I', d, 10)[0]
    w, h = struct.unpack_from('<ii', d, 18)
    bpp = struct.unpack_from('<H', d, 28)[0]
    if bpp != 32:
        raise SystemExit('only 32bpp supported, got %d' % bpp)
    top_down = h < 0
    h = abs(h)
    stride = w * 4
    px = d[off:off + stride * h]
    rows = []
    for y in range(h):
        sy = y if top_down else (h - 1 - y)
        row = px[sy * stride:(sy + 1) * stride]
        out = bytearray(w * 3)
        for x in range(w):
            b, g, r = row[x * 4], row[x * 4 + 1], row[x * 4 + 2]
            out[x * 3] = r; out[x * 3 + 1] = g; out[x * 3 + 2] = b
        rows.append(bytes(out))
    return w, h, rows

def write_png(path, w, h, rows):
    raw = b''.join(b'\x00' + r for r in rows)
    def chunk(t, data):
        c = t + data
        return struct.pack('>I', len(data)) + c + struct.pack('>I', zlib.crc32(c) & 0xffffffff)
    png = b'\x89PNG\r\n\x1a\n'
    png += chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(raw, 6))
    png += chunk(b'IEND', b'')
    open(path, 'wb').write(png)

if __name__ == '__main__':
    for src in sys.argv[1:]:
        w, h, rows = read_bmp(src)
        dst = os.path.splitext(src)[0] + '.png'
        write_png(dst, w, h, rows)
        print(dst, w, h)
