#!/usr/bin/env python3
"""
The OnePlus Ace 5's Bluetooth configuration for iOS, from the phone's own (/vendor/bt_firmware/image/hmtnv20.bin):

  tag 2   the address: the phone's own with the "locally administered" bit turned over. Not the same as Android's, so that a
          headset paired with both systems keeps both pairings (it knows a phone, and its link key, by the address)
  tag 17  in-band sleep off (the driver does not do it); the speed in it is the driver's to set
  tag 27  deep sleep off

usage: python3 -I bt-nvm.py hmtnv20.bin ADDRESS_FILE OUT        (ADDRESS_FILE: aa:bb:cc:dd:ee:ff, kept off the screen)
"""
import re
import sys


def main():
    nvm = bytearray(open(sys.argv[1], 'rb').read())
    text = open(sys.argv[2]).read().strip()
    assert re.fullmatch(r'([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}', text), 'not an address'
    address = bytearray(int(x, 16) for x in text.split(':'))
    address[0] ^= 2
    assert nvm[0] == 2, 'not a TLV configuration'
    at, end, seen = 4, min(len(nvm), 4 + int.from_bytes(nvm[1:4], 'little')), set()
    while at + 12 <= end:
        tag, length = int.from_bytes(nvm[at:at + 2], 'little'), int.from_bytes(nvm[at + 2:at + 4], 'little')
        value = at + 12
        if value + length > end:
            break
        if tag == 2 and length == 6:
            nvm[value:value + 6] = address[::-1]
            seen.add(tag)
        elif tag == 17 and length >= 3:
            nvm[value] &= 0x7f
            seen.add(tag)
        elif tag == 27 and length >= 1:
            nvm[value] &= 0xfe
            seen.add(tag)
        at = value + length
    assert seen == {2, 17, 27}, f'tags not found: {({2, 17, 27} - seen)}'
    open(sys.argv[3], 'wb').write(nvm)
    print(f'{sys.argv[3]}: {len(nvm)} bytes')


main()
