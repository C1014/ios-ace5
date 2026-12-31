#!/usr/bin/env python3
"""The Objective-C runtime's hash of class names, whole again in a dyld shared cache rewritten without PAC.

usage: [PACSTRIP=FILE] objchash.py CACHE_DIR   (darwin26/dyld-strip, after pacstrip cache and fips26.py)

iOS 27's libobjc finds a class by its name in a table hashed by namedClassTableHash(): eight bytes of the name at a time through
PACGA, the upper half of the last result. pacstrip makes PACGA an EOR (right where a value is only compared with another made the same
way), and of an EOR of letters the upper half has next to no bits that differ: with an app of 60000 classes (Facebook) a look-up read
1282 names, one for a class that is not there 5802, with the runtime's lock held -- three CPUs busy with nothing else while it scrolled
(OnePlus Ace 5, 2026-12-30). Here the five EORs of that function are CRC32C instructions (ARMv8.1; every phone here has them) and its
shift, which took the upper half, a move of the 32 bits: 1.5 names. The table is made anew in each process: nothing stored has the old hash.

The function is known by its instructions, all of them; a cache without them, or with them twice, is left as it is. Run again on a cache
that has it: nothing to do.
"""
import os
import struct
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PACSTRIP = os.environ.get('PACSTRIP') or os.path.join(REPO, 'arch/arm64/tools/pacstrip')
# from "mov x8, #0" to "lsr x0, x8, #32", as pacstrip leaves it; and what it becomes
STRIPPED = (0xd2800008, 0xf840866a, 0xca0a0108, 0xd1002129, 0xf1001d3f, 0x54ffff88, 0x14000002, 0xd2800008, 0xf100112a, 0x54000083,
            0xb8404669, 0xca090108, 0xaa0a03e9, 0xf100092a, 0x54000083, 0x78402669, 0xca090108, 0xaa0a03e9, 0xb4000069, 0x39400269,
            0xca090108, 0xd360fd00)
CHANGES = {
    2: 0x9aca5d08,      # crc32cx w8, w8, x10
    11: 0x1ac95908,     # crc32cw w8, w8, w9
    16: 0x1ac95508,     # crc32ch w8, w8, w9
    20: 0x1ac95108,     # crc32cb w8, w8, w9
    21: 0x2a0803e0,     # mov w0, w8
}


def words(w):
    return struct.pack(f'<{len(w)}I', *w)


OLD = words(STRIPPED)
NEW = words([CHANGES.get(i, w) for i, w in enumerate(STRIPPED)])


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    if not os.access(PACSTRIP, os.X_OK):
        sys.exit(f'objchash: no pacstrip at {PACSTRIP} (darwin/userland/env.sh builds it; or PACSTRIP=FILE)')
    old, new = [], []
    for name in sorted(os.listdir(sys.argv[1])):
        path = os.path.join(sys.argv[1], name)
        with open(path, 'rb') as f:
            if f.read(4) != b'dyld':
                continue
            f.seek(0)
            data = f.read()
        for found, code in ((old, OLD), (new, NEW)):
            at = data.find(code)
            while at >= 0:
                found.append((path, at))
                at = data.find(code, at + 4)
    if not old and len(new) == 1:
        print('objchash: the cache has it already')
        # (an earlier run may have stopped before its resign: it makes the same hashes of the same pages)
        subprocess.run([PACSTRIP, 'resign', new[0][0]], check=True, stdout=subprocess.DEVNULL)
        return
    if len(old) != 1 or new:
        sys.exit(f'objchash: the function is there {len(old)} times ({len(new)} changed): this cache is left as it is')
    path, at = old[0]
    with open(path, 'r+b') as f:
        f.seek(at)
        f.write(NEW)
    subprocess.run([PACSTRIP, 'resign', path], check=True, stdout=subprocess.DEVNULL)
    print(f'objchash: {os.path.basename(path)} at {at:#x}: class names hashed with CRC32C')


if __name__ == '__main__':
    main()
