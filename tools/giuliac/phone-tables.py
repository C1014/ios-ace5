#!/usr/bin/env python3
"""phone-tables.py FILES [OUT]: the tables the kernel needs of the OnePlus Ace 5's own files, made on your computer from YOUR phone's:
FILES is what pull-phone.sh brought (or an unpacked ROM: a folder with odm/ in it). OUT: drivers/board, where git ignores them.

  own_imx906.h, own_imx355.h, own_imx480.h     the three cameras' register lists (odm/lib64/camera/com.qti.sensormodule.sunny_*.bin)
  own_adsp_graph.h, own_adsp_rec.h             the speakers' and the microphones' graphs (odm/etc/acdbdata/acdb_cal.acdb)
  own_adsp_feedback.h                          the speaker amplifiers' feedback
  own_adsp_voice.h, own_adsp_voice_cal.h       a call's graphs and calibration

They hold OnePlus's, Sony's and Qualcomm's data: for your own phone, not to be passed on. Nothing is guessed: a file that is not of the kind
known stops it. The cameras' are needed for the kernel to build; without the others it builds and stays silent.
"""
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
AUDIO = os.path.join(HERE, '..', 'ios-hyper', 'audio')
NOTE = 'made by tools/giuliac/phone-tables.py from the phone\'s own files: never published'


def stop(why):
    sys.exit('phone-tables.py: ' + why)


# ---- the cameras: a table of 16 byte entries (number, place of the value, size, type) and the data; a setting is 40 bytes ----

class Module:
    def __init__(self, path):
        self.name = os.path.basename(path)
        self.d = open(path, 'rb').read()
        self.table, self.data, self.entries = self.u(0xb8), self.u(0xd0), self.u(0xbc) // 16
        self.lists, o = [], self.data
        while o + 40 <= len(self.d):
            if self.setting(o):
                start, settings = o, []
                while (w := self.setting(o)):
                    settings.append(w)
                    o += 40
                if len(settings) >= 6:
                    self.lists.append(self.registers(settings))
                    continue
                o = start
            o += 1

    def u(self, o):
        return struct.unpack_from('<I', self.d, o)[0]

    def setting(self, o):
        if o + 40 > len(self.d):
            return None
        w = struct.unpack_from('<10I', self.d, o)
        good = 0 < w[0] < 0x10000 and 1 <= w[1] < 4096 and 0 < w[2] <= self.entries and w[3] == 2 and w[4] in (1, 2) and w[5] < 8
        return w if good else None

    def registers(self, settings):
        r = {}
        for w in settings:
            row, off, _, _ = struct.unpack_from('<4I', self.d, self.table + 16 * (w[2] - 1))
            if row != w[2]:
                stop(self.name + ': not the format known')
            for k in range(w[1]):
                r[w[0] + k] = self.u(self.data + off + 4 * k) & (0xff if w[4] == 1 else 0xffff)
        return r

    def start(self):
        """the start-up list: it tells the sensor its clock (19.2 MHz: 0x0136 = 0x13, 0x33) and no picture's size"""
        found = [r for r in self.lists if r.get(0x136) == 0x13 and r.get(0x137) == 0x33 and 0x34c not in r]
        if len(found) != 1:
            stop(f'{self.name}: {len(found)} start-up lists')
        return found[0]

    def mode(self, width, height, lines=None, **more):
        def two(r, a):
            return r.get(a, 0) << 8 | r.get(a + 1, 0)
        found = [r for r in self.lists if two(r, 0x34c) == width and two(r, 0x34e) == height and (lines is None or two(r, 0x340) == lines) and
                 all(r.get(int(k[1:], 16)) == v for k, v in more.items())]
        if not found:
            stop(f'{self.name}: no mode of {width} x {height}')
        return min(found, key=len)      # (the same picture is there with and without more registers: the plain one)


def header(path, comment, arrays):
    with open(path, 'w') as f:
        f.write(f'/* {comment}; {NOTE} */\n')
        for name, regs in arrays:
            f.write('static const struct { uint16_t reg; uint8_t value; } %s[] = {\n' % name)
            items = list(regs.items())
            for i in range(0, len(items), 6):
                f.write('\t' + ' '.join('{ 0x%04x, 0x%02x },' % x for x in items[i:i + 6]) + '\n')
            f.write('};\n')
    print('  ' + os.path.basename(path))


def cameras(folder, out):
    def module(chip):
        path = os.path.join(folder, f'com.qti.sensormodule.sunny_{chip}.bin')
        if not os.path.isfile(path):
            stop('no ' + path)
        return Module(path)
    # the main one: its mode of 2048 x 1152 (the whole width, 4 x 4 pixels as one) over all the rows, 13312 lines a frame: 30 a second. That
    # mode's own link, C-PHY, three trios, 2489 Msym/s (0x030e, 0x030f): with a slower one lines went missing
    m = module('imx906')
    mode = m.mode(2048, 1152, _30e=0x04, _30f=0x0d)
    whole = {0x340: 13312 >> 8, 0x341: 13312 & 255, 0x346: 0, 0x347: 0, 0x34a: 0x17, 0x34b: 0xff, 0x34e: 0x06, 0x34f: 0, 0x40e: 0x06, 0x40f: 0}
    if not all(k in mode for k in whole):
        stop('the IMX906\'s mode is not the one known')
    # its photographs: 4 pixels as one, over the same link; and every pixel, over a faster one (0x0552; over the other the sensor loses pieces of lines)
    header(os.path.join(out, 'own_imx906.h'), 'the main camera, IMX906: start-up, 2048 x 1536, 4096 x 3072 and 8192 x 6144 RAW10',
           [('imx906_start', m.start()), ('imx906_2048x1536', {k: whole.get(k, v) for k, v in mode.items()}),
            ('imx906_4096x3072', m.mode(4096, 3072, 9410, _30e=0x04, _30f=0x0d)), ('imx906_8192x6144', m.mode(8192, 6144, _30e=0x05, _30f=0x52))])
    # the front one, as it is: 30 a second, D-PHY, four lanes of 1459 Mbit/s
    m = module('imx480')
    header(os.path.join(out, 'own_imx480.h'), 'the front camera, IMX480 (it says 0x0471): start-up, 2304 x 1728 RAW10',
           [('imx480_start', m.start()), ('imx480_2304x1728', m.mode(2304, 1728, 7526))])
    # the ultra-wide: half its size each way, D-PHY, four lanes of 506 Mbit/s; the kernel makes its frames 30 a second
    m = module('imx355')
    regs = m.start()
    regs.update(m.mode(1632, 1224, 4586))
    header(os.path.join(out, 'own_imx355.h'), 'the ultra-wide camera, IMX355: start-up, 1632 x 1224 RAW10', [('imx355_1632x1224', regs)])


# ---- the sound: tools/ios-hyper/audio's readers of Qualcomm's calibration database, asked for this phone's key vectors (usecaseKvManager.xml) ----

FEEDBACK = """
import struct, sys
sys.path.insert(0, sys.argv[1])
from acdb import load, chunks
from acdbgraph import GKV, find_gkv, sg_list
from acdbsg import sg_records
tree, sys.argv = sys.argv[2], sys.argv[:1]
import acdbopen as o
d = load(tree, 'odm/etc/acdbdata/Mi/Mi_acdb_cal.acdb')
_, _, cs = chunks(d)
sgl, prop = find_gkv(d, cs, GKV)
graph = sg_list(d, cs, sgl)
recs = sg_records(d, cs, prop)
o.CKV, o.TAGS = {}, []
opened = b''.join(o.sg_blob(recs[sg][1], []) for sg, _ in graph)
cfg, _ = o.cfg_blob(d, cs, graph, [])
print('@' + opened.hex() + ' ' + cfg.hex())
"""


def words(name, blob):
    w = struct.unpack('<%dI' % (len(blob) // 4), blob)
    return 'static const uint32_t %s[%d] = {\n' % (name, len(w)) + \
        ''.join('\t' + ' '.join('0x%08x,' % v for v in w[i:i + 8]) + '\n' for i in range(0, len(w), 8)) + '};\n'


def listening(opened):
    """the feedback graph with its last block, the maker's (0x4068), made an end that memory of ours is filled from: the test adsp_hear=1"""
    w, out, at = list(struct.unpack('<%dI' % (len(opened) // 4), opened)), [], 0
    while at < len(w):
        iid, pid, size, _ = w[at:at + 4]
        p = w[at + 4:at + 4 + (size + 3) // 4]
        at += 4 + (size + 7) // 8 * 2
        if pid == 0x08001002:                   # the modules
            p = [1, p[1], p[2], 3, 0x700101a, 0x4587, 0x700100b, 0x4617, 0x07001001, 0x4068]
        elif pid == 0x08001004:                 # their links
            p = [2, 0x4617, 1, 0x4587, 2, 0x4587, 1, 0x4068, 2]
        elif pid == 0x08001003:                 # their properties, without 0x4763's
            keep, i, count = [], 1, 0
            for _ in range(p[0]):
                module, props = p[i:i + 2]
                end = i + 2
                for _ in range(props):
                    end += 2 + (p[end + 1] + 3) // 4
                if module != 0x4763:
                    keep += p[i:end]
                    count += 1
                i = end
            p = [count] + keep
        elif pid not in (0x08001000, 0x08001001):
            continue
        out += [iid, pid, 4 * len(p), 0] + p + ([0] if len(p) % 2 else [])
    return struct.pack('<%dI' % len(out), *out)


def run(args, **env):
    r = subprocess.run([sys.executable] + args, env={**os.environ, **env}, capture_output=True, text=True)
    if r.returncode != 0:
        stop(f'{args[0] if args[0] != "-c" else "feedback"}: ' + (r.stderr.strip().splitlines() or ['no answer'])[-1])
    return r.stdout


def sound(acdb, out):
    opener, blobs = os.path.join(AUDIO, 'acdbopen.py'), os.path.join(AUDIO, 'vcpmblob.py')

    def write(name, text):
        with open(os.path.join(out, name), 'w') as f:
            f.write(f'/* {NOTE} */\n' + text)
        print('  ' + name)
    with tempfile.TemporaryDirectory() as tmp:
        tree = os.path.join(tmp, 'tree')
        os.makedirs(os.path.join(tree, 'odm/etc/acdbdata/Mi'))          # (where the readers, the Xiaomi's, look for it)
        os.symlink(os.path.abspath(acdb), os.path.join(tree, 'odm/etc/acdbdata/Mi/Mi_acdb_cal.acdb'))

        def graph(which, gkv, *drop, tags=''):
            made = os.path.join(tmp, which)
            run([opener, tree, made, *drop], HAKIOS_GRAPH=which, HAKIOS_GKV=gkv, HAKIOS_TAGS=tags)
            return open(made).read()
        # without 0x4761, the amplifier maker's speaker protection: a file of Android's the DSP would have to load. So playback is kept 12 dB down
        write('own_adsp_graph.h', graph('spk', 'A1000000=A100000E,A2000000=A2000001,AB000000=1', '0x4761', tags='C0000004=2'))
        write('own_adsp_rec.h', graph('rec', 'A3000000=A3000001,AB000000=1,B1000000=B1000001'))
        write('own_adsp_voice.h',
              graph('vrx', 'A1000000=A1000010,A2000000=A2000004,AC000000=AC000005,AF000000=AF000001,B3000000=B3000001', tags='C0000004=2') +
              graph('vtx', 'A3000000=A3000004,AD000000=AD000009,B1000000=B1000007,B3000000=B3000001'))
        line = [x for x in run(['-c', FEEDBACK, AUDIO, tree], HAKIOS_GKV='A3000000=A3000009').splitlines() if x.startswith('@')][0]
        opened, cfg = (bytes.fromhex(x) for x in line[1:].split(' '))
        write('own_adsp_feedback.h', words('adsp_feedback_open', opened) + words('adsp_feedback_cfg', cfg) +
              words('adsp_feedback_read', listening(opened)))
        # the voice modules' tables, one after the other at pages' beginnings: 0 the way to the ear, 1 from the mouth
        plan = [(0, 0xb0000044), (0, 0xb0000041), (0, 0xb0000040), (1, 0xb000003f), (1, 0xb00000b1)]
        cal = os.path.join(tmp, 'cal')
        os.makedirs(cal)
        run([blobs, tree, cal] + [hex(sg) for _, sg in plan])
        region, entries = bytearray(), []
        for which, sg in plan:
            b = open(os.path.join(cal, '%08x.bin' % sg), 'rb').read()
            if struct.unpack_from('<I', b)[0] != sg:
                stop('the voice calibration is not the one known')
            region += bytes(-len(region) % 4096)
            entries.append((which, sg, len(region), len(b)))
            region += b
        if len(region) > 0x20000:
            stop('the voice calibration is too large (%d bytes)' % len(region))
        region += bytes(-len(region) % 4)
        write('own_adsp_voice_cal.h', 'static const struct { uint32_t graph, sg, offset, size; } vcal_g_entries[%d] = {\n' % len(entries) +
              ''.join('\t{ %d, 0x%08x, 0x%x, 0x%x },\n' % e for e in entries) + '};\n' + words('vcal_g_words', bytes(region)))


if __name__ == '__main__':
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    src = os.path.abspath(sys.argv[1])
    out = os.path.abspath(sys.argv[2]) if len(sys.argv) == 3 else os.path.join(HERE, '..', '..', 'drivers', 'board')
    cameras(os.path.join(src, 'odm', 'lib64', 'camera'), out)
    acdb = os.path.join(src, 'odm', 'etc', 'acdbdata', 'acdb_cal.acdb')
    if os.path.isfile(acdb):
        sound(acdb, out)
    else:
        print('  no ' + acdb + ': no speakers, microphones or call sound')
