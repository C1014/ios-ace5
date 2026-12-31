#!/usr/bin/env python3
"""darwin/tools/objchash.py: the function it writes, run instruction by instruction on names, makes CRC32C of them with their final zero; the
one it replaces makes the EOR; and a cache with the function not there, or there twice, is left as it is."""
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '../darwin/tools'))
import objchash  # noqa: E402

M = (1 << 64) - 1


def crc32c(data, crc=0):
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = crc >> 1 ^ (0x82f63b78 if crc & 1 else 0)
    return crc


def run(code, name):
    """the few instructions there are in it; x9 the length with the final zero, x19 the name"""
    mem, x, carry, zero = name + b'\0', {0: 0, 8: 0xdead, 9: len(name) + 1, 10: 0, 19: 0}, False, False
    pc = 0 if x[9] >= 8 else 7                          # (just before: cmp x9, #8; b.lo to the second mov x8, #0)
    w = [int.from_bytes(code[i:i + 4], 'little') for i in range(0, len(code), 4)]
    for _ in range(10000):
        if pc >= len(w):
            return x[0]
        i, d, n, m, step = w[pc], w[pc] & 31, w[pc] >> 5 & 31, w[pc] >> 16 & 31, 1
        if i == 0xd2800008:                             # mov x8, #0
            x[8] = 0
        elif i & 0xffe00c00 in (0xf8400400, 0xb8400400, 0x78400400):    # ldr/ldrh, post-indexed
            size = {0xf8: 8, 0xb8: 4, 0x78: 2}[i >> 24]
            assert x[n] + size <= len(mem), 'read past the name'
            x[d] = int.from_bytes(mem[x[n]:x[n] + size], 'little')
            x[n] += i >> 12 & 0x1ff
        elif i & 0xfffffc00 == 0x39400000:              # ldrb
            x[d] = mem[x[n]]
        elif i & 0xffe0fc00 == 0xca000000:              # eor
            x[d] = x[n] ^ x[m]
        elif i & 0x7fe0f000 == 0x1ac05000:              # crc32c
            size = 1 << (i >> 10 & 3)
            assert (size == 8) == bool(i >> 31), 'no such instruction'
            x[d] = crc32c((x[m] & (1 << 8 * size) - 1).to_bytes(size, 'little'), x[n] & 0xffffffff)
        elif i >> 24 in (0xd1, 0xf1):                   # sub, subs, cmp (immediate)
            v = i >> 10 & 0xfff
            if i >> 24 == 0xf1:
                carry, zero = x[n] >= v, x[n] == v
            if d != 31:
                x[d] = x[n] - v & M
        elif i & 0xff000010 == 0x54000000:              # b.lo, b.hi
            off = (i >> 5 & 0x7ffff) - ((i >> 23 & 1) << 19)
            step = off if {3: not carry, 8: carry and not zero}[i & 15] else 1
        elif i >> 26 == 5:                              # b
            step = i & 0x3ffffff
        elif i >> 24 == 0xb4:                           # cbz
            step = (i >> 5 & 0x7ffff) if x[d] == 0 else 1
        elif i & 0xffe0ffe0 == 0xaa0003e0:              # mov x
            x[d] = x[m]
        elif i & 0xffe0ffe0 == 0x2a0003e0:              # mov w
            x[d] = x[m] & 0xffffffff
        elif i & 0xfffffc00 == 0xd360fc00:              # lsr #32
            x[d] = x[n] >> 32
        else:
            raise AssertionError(f'not known here: {i:#010x}')
        pc += step
    raise AssertionError('no end')


NAMES = [b'', b'A', b'AB', b'NSObject', b'NSObjects', b'FBFeedStoryViewController', b'_TtC10CAFCombine23CAFStatusItemObservable',
         *(b'x' * n for n in range(40))]


class Hash(unittest.TestCase):
    def test_new(self):
        for name in NAMES:
            self.assertEqual(run(objchash.NEW, name), crc32c(name + b'\0'), name)

    def test_old(self):
        for name in NAMES:
            data, h = name + b'\0', 0
            for size in (8, 4, 2, 1):
                while len(data) >= size:
                    h ^= int.from_bytes(data[:size], 'little')
                    data = data[size:]
                    if size != 8:
                        break
            self.assertEqual(run(objchash.OLD, name), h >> 32, name)

    def test_left_alone(self):
        for body in (b'', objchash.OLD * 2, objchash.OLD + objchash.NEW):
            with tempfile.TemporaryDirectory() as d:
                path = os.path.join(d, 'dyld_shared_cache_arm64e')
                with open(path, 'wb') as f:
                    f.write(b'dyld' + bytes(60) + body)
                r = subprocess.run([sys.executable, objchash.__file__, d], capture_output=True, env={**os.environ, 'PACSTRIP': '/bin/true'})
                self.assertNotEqual(r.returncode, 0)
                with open(path, 'rb') as f:
                    self.assertEqual(f.read(), b'dyld' + bytes(60) + body)

    def test_written(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, 'dyld_shared_cache_arm64e.01')
            with open(path, 'wb') as f:
                f.write(b'dyld' + bytes(60) + objchash.OLD + b'tail')
            for _ in range(2):
                subprocess.run([sys.executable, objchash.__file__, d], check=True, capture_output=True, env={**os.environ, 'PACSTRIP': '/bin/true'})
                with open(path, 'rb') as f:
                    self.assertEqual(f.read(), b'dyld' + bytes(60) + objchash.NEW + b'tail')


if __name__ == '__main__':
    unittest.main()
