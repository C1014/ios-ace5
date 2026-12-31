#!/usr/bin/env python3
"""mkgiuliac.py BASE.img -o OUT.img: mkbase.py's image in the layout the OnePlus Ace 5's bootloader takes: header v4, the
kernel (BootShim + UEFI + payload) uncompressed, no ramdisk, no signature block, no device tree appended (the bootloader
takes vendor_boot's). The AVB footer is avbtool's, after."""
import argparse, struct, zlib
ap = argparse.ArgumentParser()
ap.add_argument('base'); ap.add_argument('-o', '--output', required=True)
a = ap.parse_args()
d = open(a.base, 'rb').read()
if d[:8] != b'ANDROID!' or struct.unpack_from('<I', d, 40)[0] != 4:
    raise SystemExit(f'{a.base}: not a boot image with header v4')
size = struct.unpack_from('<I', d, 8)[0]
kernel = zlib.decompressobj(31).decompress(d[4096:4096 + size])
if kernel[56:60] != b'ARMd':
    raise SystemExit('the BootShim has no arm64 kernel header (REQUIRES_KERNEL_HEADER=1)')
text, image, flags = struct.unpack_from('<QQQ', kernel, 8)
print(f'kernel {len(kernel)} bytes; its header: text offset {text:#x}, image size {image:#x}, flags {flags:#x}')
os_version = 17 << 25 | (2026 - 2000) << 4 | 10        # as the ROM's own boot image: Android 17, 2026-10
# The header as a GKI kernel's: BootShim's says text offset = FD_BASE, with which this bootloader answers OKAY and stays in
# fastboot. The shim finds itself with adr and copies to FD_BASE whatever the header says.
kernel = bytearray(kernel)
struct.pack_into('<QQQ', kernel, 8, 0, (len(kernel) + 0xffff) & ~0xffff, 0xa)
kernel = bytes(kernel)
head = struct.pack('<8sIIII16xI1536sI', b'ANDROID!', len(kernel), 0, os_version, 1584, 4, b'', 0)
out = head.ljust(4096, b'\0') + kernel
open(a.output, 'wb').write(out + b'\0' * (-len(out) % 4096))
