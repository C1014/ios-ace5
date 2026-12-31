#!/usr/bin/env python3
# mkv2.py BOOT.img(v4, kernel only) VENDOR_BOOT.img DTBO.img OUT.img [LIMIT]: the same kernel in an image of header version 2, with the device
# trees in it: what this phone's bootloader asks of a recovery with a kernel of its own (it loads no vendor_boot and no init_boot for one)
import struct, sys
boot, vb, dtbo = (open(p, 'rb').read() for p in sys.argv[1:4])
PAGE = 4096
pad = lambda b: b + b'\0' * (-len(b) % PAGE)
ks = struct.unpack_from('<I', boot, 8)[0]; kernel = boot[4096:4096 + ks]
assert vb[:8] == b'VNDRBOOT'
ver, vp = struct.unpack_from('<II', vb, 8); vr = struct.unpack_from('<I', vb, 24)[0]
hs, ds = struct.unpack_from('<II', vb, 2096)
up = lambda n: (n + vp - 1) // vp * vp
at = up(hs) + up(vr); dtb = vb[at:at + ds]
print(f'vendor_boot v{ver} page {vp} ramdisk {vr} header {hs} dtb {ds}: {dtb[:4].hex()}')
assert dtb[:4] in (b'\xd0\x0d\xfe\xed', b'\xd7\xb7\xab\x1e')
total = struct.unpack_from('>I', dtbo, 4)[0]; assert dtbo[:4] == b'\xd7\xb7\xab\x1e'; dtbo = dtbo[:total]
print(f'dtbo {total} bytes, {struct.unpack_from(">I", dtbo, 16)[0]} entries; kernel {ks}')
os_version = struct.unpack_from('<I', boot, 16)[0]
ramdisk = b'\0' * 16                    # (one that is not empty: a size of 0 is refused by some)
k, r, o = pad(kernel), pad(ramdisk), pad(dtbo)
h = struct.pack('<8s10I16s512s32s1024sIQIIQ', b'ANDROID!', ks, 0x8000, len(ramdisk), 0x1000000, 0, 0, 0x100, PAGE, 2, os_version, b'', b'', b'', b'',
                len(dtbo), PAGE + len(k) + len(r), 1660, len(dtb), 0x1f00000)
assert len(h) == 1660
out = pad(h) + k + r + o + pad(dtb)
open(sys.argv[4], 'wb').write(out); print('image', len(out))
