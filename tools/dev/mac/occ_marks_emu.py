"""The write marks of our macOS compiler (tools/mac/occ_arm.c In.marks), checked without a Mac: its arm64 code run in an emulator.
Any system with clang and Python's `unicorn`. Run in a work folder of the game (recomp.py, hostrt.c), with RECOMP_BIN set.

  occ_marks_emu.py OUT [--sample N] [--first K] [--runs N] [--workers N] [--marks 1|2] [--fault N] [--only ADDR,ADDR]

Every N-th function of main is compiled twice, without and with marks, and entered at its start and at each of its blocks (occ_arm.c
In.way) from the same made-up states. A run that ends without marks must end with them, and:
  - the context at every call and at the end, the calls themselves and the game's memory are the same;
  - at every call and at the end each byte written outside the guest's stack is spoken for by a mark made after it was written
    (runtime.h: the block of 256 bytes and the R1_REACH bytes after it).
Calls return at once and change nothing. --fault N: a planted mistake (occ_arm.c FAULT 49, 50, 51); it must be found."""
import argparse
import ctypes
import multiprocessing
import os
import pickle
import random
import struct
import subprocess
import sys
from collections import Counter

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(os.path.dirname(HERE))
CODE, STUB, HSTACK, CTX, HEAP, GSTACK = 0x100000000, 0x104000000, 0x300000000, 0x310000000, 0x7000000000, 0x5000000000
TABLE, TABLE_BYTES, REACH = 0x10000000000, 0x20000000, 128
CTX_BYTES, END = 0x400, STUB + 0xfff0
FLAGS = 768

# what occ_macho.h uses of the Mach-O headers, for a system that has none
HEADERS = {'mach-o/loader.h': '''#include <stdint.h>
enum { MH_MAGIC_64 = 0xfeedfacf, CPU_TYPE_ARM64 = 0x100000c, CPU_SUBTYPE_ARM64_ALL = 0, MH_OBJECT = 1, MH_SUBSECTIONS_VIA_SYMBOLS = 0x2000,
       LC_SEGMENT_64 = 0x19, LC_BUILD_VERSION = 0x32, LC_SYMTAB = 2, LC_DYSYMTAB = 0xb, PLATFORM_MACOS = 1, S_REGULAR = 0, S_CSTRING_LITERALS = 2 };
#define S_ATTR_PURE_INSTRUCTIONS 0x80000000
#define S_ATTR_SOME_INSTRUCTIONS 0x400
#define S_ATTR_DEBUG 0x02000000
struct mach_header_64 { uint32_t magic; int32_t cputype, cpusubtype; uint32_t filetype, ncmds, sizeofcmds, flags, reserved; };
struct segment_command_64 { uint32_t cmd, cmdsize; char segname[16]; uint64_t vmaddr, vmsize, fileoff, filesize; int32_t maxprot, initprot; uint32_t nsects, flags; };
struct section_64 { char sectname[16], segname[16]; uint64_t addr, size; uint32_t offset, align, reloff, nreloc, flags, reserved1, reserved2, reserved3; };
struct build_version_command { uint32_t cmd, cmdsize, platform, minos, sdk, ntools; };
struct symtab_command { uint32_t cmd, cmdsize, symoff, nsyms, stroff, strsize; };
struct dysymtab_command { uint32_t cmd, cmdsize, ilocalsym, nlocalsym, iextdefsym, nextdefsym, iundefsym, nundefsym, tocoff, ntoc, modtaboff, nmodtab,
    extrefsymoff, nextrefsyms, indirectsymoff, nindirectsyms, extreloff, nextrel, locreloff, nlocrel; };
''', 'mach-o/nlist.h': '''struct nlist_64 { union { uint32_t n_strx; } n_un; uint8_t n_type, n_sect; uint16_t n_desc; uint64_t n_value; };
enum { N_SECT = 0xe, N_EXT = 1, N_PEXT = 0x10, N_UNDF = 0, N_ALT_ENTRY = 0x200 };
''', 'mach-o/reloc.h': '', 'mach-o/arm64/reloc.h': 'enum { ARM64_RELOC_UNSIGNED, ARM64_RELOC_SUBTRACTOR, ARM64_RELOC_BRANCH26, ARM64_RELOC_PAGE21, ARM64_RELOC_PAGEOFF12 };\n'}


def compiler(out):
    """occ_arm.c with OCC_TEST as a library of this system"""
    inc = os.path.join(out, 'inc')
    for n, t in HEADERS.items():
        os.makedirs(os.path.dirname(os.path.join(inc, n)), exist_ok=True)
        with open(os.path.join(inc, n), 'w') as f:
            f.write(t)
    path = os.path.join(out, 'occ_arm_test.dll')
    names = ('occ_words', 'occ_compile', 'occ_flags', 'occ_starts', 'occ_outside')
    r = subprocess.run([os.environ.get('RECOMP_CLANG', 'clang'), '-O2', '-w', '-shared', '-DOCC_TEST', '-I', inc,
                        *(['-Wl,-export:' + n for n in names] if os.name == 'nt' else ['-fPIC']), '-o', path, os.path.join(TOOLS, 'mac', 'occ_arm.c')],
                       capture_output=True, text=True, errors='replace')
    if r.returncode:
        raise SystemExit('occ_arm.c did not compile:\n' + r.stdout + r.stderr)
    return path


class Obj:
    """an object of occ_macho.h: its code, with the calls bound (defined functions to themselves, the rest to a stub each)"""

    def __init__(self, path):
        with open(path, 'rb') as f:
            d = f.read()
        ncmds = struct.unpack_from('<I', d, 16)[0]
        at, sect = 32, []
        for _ in range(ncmds):
            cmd, size = struct.unpack_from('<2I', d, at)
            if cmd == 0x19:
                n = struct.unpack_from('<I', d, at + 64)[0]
                sect = [struct.unpack_from('<16s16sQQIIIIIIII', d, at + 72 + 80 * i) for i in range(n)]
            elif cmd == 2:
                symoff, nsyms, stroff, _ = struct.unpack_from('<4I', d, at + 8)
            at += size
        text = sect[0]
        self.text = bytearray(d[text[4]:text[4] + text[3]])
        self.strings, self.strat = d[sect[1][4]:sect[1][4] + sect[1][3]], (len(self.text) + 0xfff) & ~0xfff
        self.sym, self.stubs = [], []
        for i in range(nsyms):
            strx, typ, sec, _desc, value = struct.unpack_from('<IBBHQ', d, symoff + 16 * i)
            name = d[stroff + strx:d.index(b'\0', stroff + strx)].decode()
            if typ & 0xe:
                self.sym.append((name, CODE + value if sec == 1 else CODE + self.strat + value - sect[1][2]))
            else:
                self.sym.append((name, STUB + 16 * len(self.stubs)))
                self.stubs.append(name)
        for i in range(text[7]):
            pc, x = struct.unpack_from('<2I', d, text[6] + 8 * i)
            to, kind, here = self.sym[x & 0xffffff][1], x >> 28, CODE + pc
            w = struct.unpack_from('<I', self.text, pc)[0]
            if kind == 2:
                w = w & 0xfc000000 | (to - here >> 2) & 0x3ffffff
            elif kind == 3:
                p = (to >> 12) - (here >> 12)
                w |= (p & 3) << 29 | (p >> 2 & 0x7ffff) << 5
            elif kind == 4:
                w |= (to & 0xfff) << 10
            else:
                raise SystemExit('relocation %d' % kind)
            struct.pack_into('<I', self.text, pc, w)
        self.at = {n: v for n, v in self.sym if v < STUB}
        assert len(self.stubs) < 0xf00


def templates(seed):
    """pages of made-up memory: pointers into the heap, small numbers, floats"""
    r, out = random.Random(seed), []
    for _ in range(8):
        out.append(b''.join(word(r) for _ in range(512)))
    return out


def word(r):
    k = r.random()
    if k < 0.55:
        return struct.pack('<Q', HEAP + (r.randrange(1 << 20) & ~7 | (r.randrange(8) if r.random() < 0.1 else 0)))
    if k < 0.75:
        return struct.pack('<Q', r.randrange(64))
    if k < 0.9:
        return struct.pack('<2f', r.uniform(-100, 100), r.uniform(-2, 2))
    return struct.pack('<Q', r.getrandbits(64))


class Machine:
    def __init__(self, img, base):
        import unicorn as U
        import unicorn.arm64_const as A
        self.U, self.A, self.img, self.base = U, A, img, base
        self.uc = uc = U.Uc(U.UC_ARCH_ARM64, U.UC_MODE_ARM)
        uc.ctl_set_cpu_model(A.UC_CPU_ARM64_MAX)
        uc.reg_write(A.UC_ARM64_REG_CPACR_EL1, 3 << 20)
        uc.mem_map(STUB, 0x10000)
        uc.mem_write(STUB, b'\xc0\x03\x5f\xd6' * 0x4000)
        uc.mem_map(HSTACK, 0x40000)
        uc.mem_map(CTX, 0x1000)
        self.code = 0
        uc.hook_add(U.UC_HOOK_MEM_UNMAPPED, self.unmapped)
        uc.hook_add(U.UC_HOOK_MEM_WRITE, self.write)
        uc.hook_add(U.UC_HOOK_CODE, self.call, begin=STUB, end=STUB + 0xffff)

    def load(self, obj):
        if self.code:
            self.uc.mem_unmap(CODE, self.code)
        self.code = (obj.strat + len(obj.strings) + 0x1fff) & ~0xfff
        self.uc.mem_map(CODE, self.code)
        self.uc.mem_write(CODE, bytes(obj.text))
        self.uc.mem_write(CODE + obj.strat, obj.strings)

    def unmapped(self, uc, access, a, size, value, _):
        U = self.U
        if access == U.UC_MEM_FETCH_UNMAPPED:                      # (a function called by its address)
            self.event('fetch', a)
            uc.reg_write(self.A.UC_ARM64_REG_PC, uc.reg_read(self.A.UC_ARM64_REG_LR))
            return False
        for p in {a & ~0xfff, (a + max(size, 1) - 1) & ~0xfff}:
            if p in self.pages or a >= 1 << 47:
                continue
            uc.mem_map(p, 0x1000)
            if TABLE <= p < TABLE + TABLE_BYTES:
                self.pages[p] = None
                continue
            o = p - self.base
            if 0 <= o < len(self.img):
                b = self.img[o:o + 0x1000].ljust(0x1000, b'\0')
            else:
                b = self.mem[(p >> 12) * 0x9e3779b1 >> 7 & 7]
            self.pages[p] = b
            uc.mem_write(p, b)
        return a < 1 << 47

    def write(self, uc, access, a, size, value, _):
        if CTX <= a < CTX + 0x1000 or HSTACK <= a < HSTACK + 0x40000 or GSTACK <= a < GSTACK + 0x100000:
            return
        if TABLE <= a < TABLE + TABLE_BYTES:
            self.nmarks += 1
            if size != 1 or value != 1:
                self.bad.append('a mark that is no mark: %x size %d' % (a, size))
            b = a - TABLE
            self.open = [w for w in self.open if not ((w[0] >> 8 & 0x1fffffff) in (b, b + 1) and
                                                       (w[0] >> 8 & 0x1fffffff) * 256 + (w[0] & 255) + w[1] <= b * 256 + 256 + REACH)]
            return
        self.nwrites += 1
        self.open.append((a, size, uc.reg_read(self.A.UC_ARM64_REG_PC)))

    def event(self, what, arg):
        A, uc = self.A, self.uc
        if self.marks and self.open:
            self.bad.append('at %s %s: written and not marked: %s' % (what, arg, ', '.join('%x+%d by %x' % w for w in self.open[:4])))
        self.open = []
        self.events.append((what, arg, uc.reg_read(A.UC_ARM64_REG_X1) if what == '_occ_lookup' else 0, bytes(uc.mem_read(CTX, CTX_BYTES))))
        if len(self.events) > 60:
            uc.emu_stop()

    def call(self, uc, at, size, _):
        if at == END:
            return
        i = (at - STUB) >> 4
        self.event(self.obj.stubs[i] if i < len(self.obj.stubs) else 'by address', 0)

    def run(self, obj, entry, ctx, mem, marks, count, pad=0):
        """(ended, events, memory written, bad)"""
        U, A, uc = self.U, self.A, self.uc
        self.obj, self.marks, self.mem, self.pages, self.open, self.events, self.bad = obj, marks, mem, {}, [], [], []
        self.nmarks = self.nwrites = 0
        uc.mem_write(CTX, ctx)
        uc.mem_write(HSTACK + 0x38000, bytes(0x8000))                # (what an earlier run left there is not the same in both)
        for i in range(2, 29):
            uc.reg_write(A.UC_ARM64_REG_X0 + i, 0)
        for i in range(32):
            uc.reg_write(A.UC_ARM64_REG_Q0 + i, 0)
        uc.reg_write(A.UC_ARM64_REG_X29, 0)
        uc.reg_write(A.UC_ARM64_REG_NZCV, 0)
        uc.reg_write(A.UC_ARM64_REG_X0, CTX)
        uc.reg_write(A.UC_ARM64_REG_X1, pad)
        uc.reg_write(A.UC_ARM64_REG_SP, HSTACK + 0x3f000)
        uc.reg_write(A.UC_ARM64_REG_LR, END)
        uc.reg_write(A.UC_ARM64_REG_FPCR, 0)
        pc, ended = entry, False
        for _ in range(64):
            try:
                uc.emu_start(pc, END, count=count)
            except U.UcError as e:
                if e.errno == U.UC_ERR_FETCH_UNMAPPED and self.events and self.events[-1][0] == 'fetch':
                    pc = uc.reg_read(A.UC_ARM64_REG_LR)
                    if pc == END:
                        ended = True
                        break
                    continue
                break
            ended = uc.reg_read(A.UC_ARM64_REG_PC) == END
            break
        if ended:
            self.event('end', 0)
        after = {}
        for p, b in self.pages.items():
            if b is not None and ended:
                now = bytes(uc.mem_read(p, 0x1000))
                if now != b:
                    after[p] = now
            uc.mem_unmap(p, 0x1000)
        return ended, self.events, after, self.bad


def context(r, ways):
    x = [word(r) for _ in range(31)] + [struct.pack('<Q', GSTACK + 0x80000 - 16 * r.randrange(64))]
    v = [word(r) + word(r) for _ in range(32)]
    c = bytearray(b''.join(x) + b''.join(v)).ljust(CTX_BYTES, b'\0')
    struct.pack_into('<I', c, FLAGS, r.randrange(16) << 28)
    struct.pack_into('<Q', c, 784, HEAP + 0x200000)
    return bytes(c)


def work(job):
    out, img, base, k, runs, marks = job
    with open(img, 'rb') as f:
        image = f.read()
    with open(os.path.join(out, 'part%d.pkl' % k), 'rb') as f:
        plain, marked = pickle.load(f)
    objs, m = [Obj(os.path.join(out, 'part%d_%d.o' % (k, i))) for i in (0, 1)], None
    st, bad = Counter(), []
    entries = [('_f_%x' % (base + a), None, None, 0) for a in plain['done']]
    ways = [{(w[0], w[1]): (w[2] - (w[2] >> 31 << 32), w[6] and base + w[6]) for w in p['ways']} for p in (plain, marked)]     # (a landing pad: before the function's start, with the pad's address)
    names = ['_f_%x' % (base + a) for a, _z in plain['funcs']]
    two = {n.replace('_hu_', '_f_') for n in objs[0].at if '_hu_' in n}
    for a, z in plain['funcs']:                                      # (mov sp, xN: from its middle, with a made-up xN, the stack would be anywhere)
        if any(w & 0xfffffc1f == 0x9100001f and w >> 5 & 31 != 31 for w in struct.unpack_from('<%dI' % (z // 4), image, a)):
            two.add('_f_%x' % (base + a))
    for key, at in ways[0].items():
        if key in ways[1] and names[key[0]] not in two:
            entries.append((names[key[0]], at[0], ways[1][key][0], at[1]))
    res = {}
    for i, (name, a0, _a1, _pad) in enumerate(entries):
        st['entries'] += 1
        for q in range(runs):
            seed = '%s/%s/%d' % (name, a0, q)
            res[i, q] = seed
    ms = [Machine(image, base), Machine(image, base)]
    for j in (0, 1):
        ms[j].load(objs[j])
    seen = set()
    for (i, q), seed in res.items():
        name, a0, a1, pad = entries[i]
        r = random.Random(seed)
        ctx, mem = context(r, None), templates(seed) if q else templates(name)
        e0 = objs[0].at[name] + (a0 or 0)
        A = ms[0].run(objs[0], e0, ctx, mem, 0, 3000, pad)
        st['runs'] += 1
        if not A[0] or ms[0].nmarks:                                 # (a made-up pointer into the table itself: no game has one)
            continue
        st['ended'] += 1
        st['writes'] += ms[0].nwrites
        seen.add(i)
        B = ms[1].run(objs[1], objs[1].at[name] + (a1 or 0), ctx, mem, marks, 40000, pad)
        st['marks'] += ms[1].nmarks
        why = list(B[3])
        if not B[0]:
            why.append('does not end with marks')
        elif A[1] != B[1]:
            why.append('the calls or the context differ')
        elif A[2] != B[2]:
            why.append('the memory differs')
        if why:
            st['bad'] += 1
            if len(bad) < 5:
                bad.append('%s way %s%s state %d: %s' % (name, a0, ' pad %x' % pad if pad else '', q, '; '.join(why)[:300]))
    st['entries that ended'] = len(seen)
    return st, bad


def main():
    p = argparse.ArgumentParser()
    p.add_argument('out')
    p.add_argument('--sample', type=int, default=400)
    p.add_argument('--first', type=int, default=0)
    p.add_argument('--runs', type=int, default=2)
    p.add_argument('--workers', type=int, default=6)
    p.add_argument('--marks', type=int, default=2)
    p.add_argument('--fault', type=int, default=0)
    p.add_argument('--only', default='', help='these functions (addresses, hexadecimal, with commas)')
    a = p.parse_args()
    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    sys.path[:0] = [os.getcwd(), os.path.join(TOOLS, 'mac'), os.path.join(TOOLS, 'lifter')]
    import occ_arena as O
    u64 = ctypes.c_uint64
    d = ctypes.CDLL(compiler(out))
    d.occ_words.restype = d.occ_compile.restype = d.occ_outside.restype = u64
    d.occ_words.argtypes = [ctypes.POINTER(O.In), ctypes.c_void_p, u64]
    d.occ_compile.argtypes = d.occ_flags.argtypes = [ctypes.POINTER(O.In)]
    d.occ_flags.restype = d.occ_starts.restype = None
    O.dll = lambda folder, test=False: d
    m = O.main_module(out, test=True)
    some = m.every[a.first::a.sample]
    if a.only:
        some = [x for x in m.every if m.base + x[0] in {int(y, 16) for y in a.only.split(',')}]
    img = os.path.join(out, 'img.bin')
    with open(img, 'wb') as f:
        f.write(m.img)
    parts = [some[i::4 * a.workers] for i in range(4 * a.workers)]
    parts = [sorted(x) for x in parts if x]
    size, left = [0, 0], Counter()
    for k, funcs in enumerate(parts):
        got = []
        for i in (0, 1):
            m.marks = a.marks if i else 0
            done, no, stats = m.compile(funcs, os.path.join(out, 'part%d_%d.o' % (k, i)), fault=a.fault if i else 0)
            got.append({'done': done, 'funcs': funcs, 'ways': m.ways})
            size[i] += stats['host']
        left.update(no.values())
        assert got[0]['done'] == got[1]['done']
        with open(os.path.join(out, 'part%d.pkl' % k), 'wb') as f:
            pickle.dump(got, f)
    print('%d functions of %d, %d left to clang; host instructions %d without marks, %d with (test build)' % (len(some), len(m.every), sum(left.values()), *size), flush=True)
    total, shown = Counter(), 0
    with multiprocessing.Pool(a.workers) as pool:
        for st, bad in pool.imap_unordered(work, [(out, img, m.base, k, a.runs, a.marks) for k in range(len(parts))]):
            total.update(st)
            for b in bad:
                if shown < 25:
                    print('  ' + b, flush=True)
                shown += 1
    print('RESULT %s: %s' % ('BAD' if total['bad'] else 'good', ', '.join('%s %d' % x for x in sorted(total.items()))))
    return bool(total['bad']) != bool(a.fault)


if __name__ == '__main__':
    sys.exit(main())
