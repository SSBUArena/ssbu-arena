#!/usr/bin/env python3
"""Functions compiled by occ_opt.c, checked against an interpreter that runs the lifter's own C statement of every instruction:
registers, memory, calls and the rollback's page marks (occsweep.c says what is compared).

    occsweep.py --images DIR --gen DIR --work DIR [--modules main,lua2cpp_mario,...|all] [--sample N | --only addr,...|@file]
                [--rounds 8] [--turning 4] [--states 16] [--seed 1] [--jobs 1] [--source occ_opt.c] [--expect]
    ... --moved      half of the rounds also lead branches that were run to blocks no run got to; --before FILE: go on from an earlier --seen
    occsweep.py ... --modules M --replay N        the N-th difference of the last run again, with what both sides did

--images: the folder that holds binaries/<version>/main.elf and work/ro_study (the lift's inputs); --gen: the lift's output
(gen_eh_o2, gen_nro_eh_o2: only the list of functions is read). Exit code 0: nothing differs (--expect: something does).

A run stops at a bad access or never takes a branch, however many states it is given; so in each further round a branch that
only went one way is turned round in the guest code (cbz for cbnz, eq for ne) for both sides, and from round --turning on runs
also start at blocks in the middle (occ_opt.c, In.enter). Half of the compares that never saw equal values compare a register with itself in a round. Before each run occsweep.c
repairs its inputs (`plan`): a pointer that cannot be, a value that keeps a branch on one side. An entry changes the code of its own block's head, so what a run did
in the block it started in does not count as covered. (After OpenSmash's tools/dev/occsweep.py.)"""
import bisect
import ctypes
import glob
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..', '..')
RUNTIME = os.path.join(ROOT, 'runtime')
sys.path[:0] = [HERE, os.path.join(ROOT, 'tools', 'lifter'), os.path.join(ROOT, 'tools', 'nro')]
import occ
import check_stores

IDLE = subprocess.IDLE_PRIORITY_CLASS
NUMBER = re.compile(r'(?<![\w.])(?<![pP][+-])(0x[0-9A-Fa-f]+|\d+)(ULL|LL|U|)(?![\w.])')
KIND = {'ULL': 'p[{}]', 'LL': '(int64_t)p[{}]', 'U': '(uint32_t)p[{}]', '': '(int)p[{}]'}


def arg(name, default=None):
    return sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default


def shape(text):
    """(the statement with its numbers taken out, the numbers)."""
    nums = []

    def out(m):
        v = int(m.group(1), 0)
        nums.append(v & (1 << 64) - 1)
        return KIND['U' if m.group(2) == '' and v > 0x7FFFFFFF else m.group(2)].format(len(nums) - 1)
    return NUMBER.sub(out, text), nums


def same_word(w):
    """Each instruction that compares, as one that compares a register with itself (`ands`: with zero): Z set, flags of the same
    kind. 0: no compare, or one with the stack pointer."""
    w = np.asarray(w, '<u4').astype('i8')
    rn, sf, out = w >> 5 & 31, w & 0x80000000, np.zeros(len(w), 'i8')
    def put(mask, value, new, free=True):
        k = ((w & mask) == value) & (out == 0) & free
        out[k] = new[k]
    itself = sf | 0x6B000000 | rn << 16 | rn << 5 | w & 31
    put(0x3F000000, 0x31000000, itself, rn != 31)              # adds, subs with a number
    put(0x3F200000, 0x2B000000, itself)                        # ... with a register
    put(0x3FE00000, 0x2B200000, itself, rn != 31)              # ... extended
    zero = sf | 0x6A1F0000 | rn << 5 | w & 31
    put(0x7F800000, 0x72000000, zero)
    put(0x7F000000, 0x6A000000, zero)
    put(0x3FE00410, 0x3A400000, sf | 0x7A400000 | rn << 16 | w & 0xF3EF)
    put(0xFF20FC07, 0x1E202000, w & ~0x1F0008 | rn << 16)
    put(0xFF200C00, 0x1E200400, w & ~0x1F0000 | rn << 16)
    out[out == w] = 0
    return out.astype('<u4')


def arithmetic(w):
    """Which of these instructions work something out (no plain move, no address, no constant): --aim wants these run first."""
    c = w >> 25 & 15
    move = ((w & 0x7FE0FFE0) == 0x2A0003E0) | ((w & 0x7FFFFC00) == 0x11000000) | ((w & 0x1F000000) == 0x10000000) | ((w & 0x1F800000) == 0x12800000)
    fmove = ((w & 0xFF3FFC00) == 0x1E204000) | ((w & 0xFF201FE0) == 0x1E201000) | (((w & 0xBFE0FC00) == 0x0EA01C00) & ((w >> 16 & 31) == (w >> 5 & 31)))
    return (((c & 14) == 8) | ((c & 7) == 5)) & ~move | ((c & 7) == 7) & ~fmove


def clang(args):
    r = subprocess.run([occ.CLANG, *args], capture_output=True, text=True, errors='replace', creationflags=IDLE)
    return r.returncode, r.stdout + r.stderr


def finer(work):
    """runtime.h with the size of a mark in a variable (r1_sh), and the mark routines with a byte for a mark: for every second round
    of the sweep. With the game's 256 (a module's 4096) a store hides that another one to the same page has left its mark out."""
    folder = os.path.join(work, 'finer')
    os.makedirs(folder, exist_ok=True)
    for src, name, changes in (
            (os.path.join(RUNTIME, 'runtime.h'), 'runtime.h', (
                ('#define R1_BT_OF(a) ((uint8_t *)(uintptr_t)(R1_BT + (((uint64_t)(a) >> 8) & R1_BT_MASK)))',
                 'extern int r1_sh;\n#define R1_BT_OF(a) ((uint8_t *)(uintptr_t)(R1_BT + (((uint64_t)(a) >> r1_sh) & R1_BT_MASK)))', 1),
                ('extern __declspec(dllexport) uint64_t r1_lo1, r1_n1, r1_n2;', 'extern __declspec(dllexport) uint64_t r1_lo1, r1_n1, r1_n2;\nextern int r1_sh;', 1),
                ('r1_m1[o >> 12]', 'r1_m1[o >> r1_sh]', 1), ('r1_m2[o >> 12]', 'r1_m2[o >> r1_sh]', 1),
                ('(((a) & 0xfff) + (n) > 0x1000)', '(((a) & ((1ull << r1_sh) - 1)) + (n) > (1ull << r1_sh))', 1))),
            (os.path.join(HERE, 'occ_marks.S'), 'marks_fine.S', (('    shrq    $8, %r11\n    andl    $0x1fffffff, %r11d\n    movb    $1, 0x10000000(%r11)\n',
                 '    andl    $0x1fffffff, %r11d\n    movb    $1, 0x10000000(%r11)\n', 1), ('    shrq    $12, %rax\n', '', 2), ('    ja      21f\n', '    jmp     21f\n', 1)))):
        text = open(src, encoding='utf-8').read()
        for a, b, n in changes:
            if text.count(a) != n:
                sys.exit('%s: "%s" is there %d times, not %d' % (src, a, text.count(a), n))
            text = text.replace(a, b)
        open(os.path.join(folder, name), 'w', encoding='utf-8').write(text)
    return folder


# ---------------------------------------------------------------- a module as the build lifts it
def generated(folder, name):
    """(functions, {landing pad's function}) of the lift's table.c."""
    text = open(os.path.join(folder, 'table.c')).read()
    head = text.index('fn_table[' if name == 'main' else 'fn_table_')
    end = text.index('};', head)
    return [int(x, 16) for x in re.findall(r'\{ 0x([0-9a-f]+)ULL, f_', text[head:end])]


def compute_starts(lifter, base, n):
    """The lifter's Env.compute_starts, a hundred times faster (--starts compares them)."""
    img, text, size = lifter.IMG[lifter.FILE_OFF:], None, lifter.TEXT_SIZE
    w = np.frombuffer(img[:size & ~3], '<u4').astype('i8')
    at, out = np.arange(len(w)), []
    bl = (w & 0xFC000000) == 0x94000000
    out.append(at[bl] * 4 + (((w[bl] & 0x3FFFFFF) ^ 0x2000000) - 0x2000000) * 4)
    rela = np.frombuffer(img[lifter.RELA:lifter.RELA + lifter.RELASZ // 24 * 24], '<i8').reshape(-1, 3)
    out.append(rela[rela[:, 1] == 0x403, 2])
    imm = ((w >> 5 & 0x7FFFF) << 2 | (w >> 29 & 3)) ^ 0x100000
    imm -= 0x100000
    adrp, add = (w & 0x9F000000) == 0x90000000, np.nonzero((w & 0xFFC00000) == 0x91000000)[0]
    found = np.full(len(add), -1)
    for k in range(8, 0, -1):                              # (the nearest one before it wins)
        i = add - k
        hit = (i >= 0) & adrp[np.maximum(i, 0)] & ((w[np.maximum(i, 0)] & 31) == (w[add] >> 5 & 31))
        found[hit] = i[hit]
    add, found = add[found >= 0], found[found >= 0]
    out.append((found * 4 & ~0xFFF) + (imm[found] << 12) + (w[add] >> 10 & 0xFFF))
    adr = np.nonzero((w & 0x9F000000) == 0x10000000)[0]
    if hasattr(lifter, 'is_jump_table_adr'):
        text = img[:size]
        adr = np.array([i for i in adr.tolist() if not lifter.is_jump_table_adr(text, i)], 'i8')
    out.append(adr * 4 + imm[adr])
    out.append(np.array([v for info, sh, v in (struct.unpack_from('<4xBxHQ', img, lifter.SYMTAB + i * 24) for i in range(n)) if sh and info & 15 == 2], 'i8'))
    first = 0
    if hasattr(lifter, 'DYN_ENTRIES'):
        first = 0x80
        out.append(np.array(lifter.DYN_ENTRIES, 'i8'))
        extra = os.path.join(ROOT, 'tools', 'nro', 'nro_entries.json')
        if os.path.exists(extra):
            out.append(np.array([int(x, 16) for x in json.load(open(extra)).get(lifter.MODULE, [])], 'i8'))
    a = np.unique(np.concatenate(out))
    return (a[(a >= first) & (a < size) & (a % 4 == 0)] + base).tolist()


def load(images, gen, name):
    """What occ.Module and the sweep need of a module."""
    if name == 'main':
        os.environ['RECOMP_BIN'] = os.path.dirname(glob.glob(os.path.join(images, 'binaries', '*', 'main.elf'))[0])
        import recomp as lifter
        img = lifter.IMG[lifter.FILE_OFF:]
        phoff, phnum = struct.unpack_from('<Q', lifter.IMG, 0x20)[0], struct.unpack_from('<H', lifter.IMG, 0x38)[0]
        size = max(sum(struct.unpack_from('<Q', lifter.IMG, phoff + i * 56 + o)[0] for o in (16, 40)) for i in range(phnum) if struct.unpack_from('<I', lifter.IMG, phoff + i * 56)[0] == 1)
        eh = json.load(open(os.path.join(images, 'work', 'eh_main_tables.json')))
        pads, catchers, extra, folder = eh['pads'], set(eh['catchers']), eh['starts'], os.path.join(gen, 'gen_eh_o2')
        env = lifter.Env()
    else:
        import recomp_nro as lifter
        m = next(m for m in json.load(open(os.path.join(images, 'work', 'ro_study', 'nro_map.json'))) if m['name'] == name)
        path = os.path.join(images, 'work', 'ro_study', 'nro', os.path.basename(m['file']))
        env = lifter.select(path, m['base'] if isinstance(m['base'], int) else int(m['base'], 16))
        img, (pads, catchers, extra) = lifter.IMG, lifter.eh_info()
        size = struct.unpack_from('<I', img, 0x18)[0] + struct.unpack_from('<I', img, 0x38)[0]
        folder = os.path.join(gen, 'gen_nro_eh_o2', name)
    env.imports, env.full = set(), True
    base = lifter.BASE
    starts = compute_starts(lifter, base, (lifter.STRTAB - lifter.SYMTAB) // 24 if name == 'main' else lifter.NSYM)
    if '--starts' in sys.argv:
        slow = env.compute_starts()
        print('%s: %d function starts, %s' % (name, len(slow), 'the same as the lifter finds' if set(slow) | set(extra) == set(starts) | set(extra) else 'NOT the lifter\'s'))
    starts = sorted(set(starts) | set(extra))
    env.starts = starts
    entries = generated(folder, name)
    funcs, every, plt, aborts = [], [], 0, 0
    for a in entries:
        if env.plt_entry(a):
            plt += 1
            aborts = a if env.plt_symbol(a) == 'abort' else aborts
            continue
        end = env.extent(a)
        some = pads[bisect.bisect_left(pads, a):bisect.bisect_left(pads, end)]
        funcs.append((a - base, end - a, occ.CATCH if a in catchers else occ.TWO if some else occ.PLAIN))
        every += [(a - base, lp - base) for lp in some]
    relocated = bytearray(img[:size].ljust((size + 7) & ~7, b'\0'))
    for at, n in ((lifter.RELA, lifter.RELASZ), (lifter.JMPREL, lifter.PLTRELSZ)):
        for off, info, add in struct.iter_unpack('<QQq', img[at:at + n // 24 * 24]):
            if info & 0xFFFFFFFF == 0x403:
                struct.pack_into('<Q', relocated, off, base + add)
            elif off + 8 <= len(relocated):
                struct.pack_into('<Q', relocated, off, 0)    # (an import: filled as the empty words)
    return {'name': name, 'base': base, 'img': bytes(img), 'text': lifter.TEXT_SIZE & ~3, 'entries': [a - base for a in entries], 'funcs': funcs,
            'pads': every, 'plt': plt, 'abort': aborts, 'image': bytes(relocated)}, lifter


# ---------------------------------------------------------------- the check
class Sweep:
    moving, aiming, before = False, False, None            # (--moved, --aim, --before)

    def __init__(self, d, lifter, funcs, work, jobs, source=None):
        """funcs: those of d['funcs'] to do here; source: another occ_opt.c."""
        self.quiet = False
        self.name, self.base, self.jobs, self.funcs, self.work, self.main = d['name'], d['base'], jobs, funcs, os.path.join(work, d['name']), d['name'] == 'main'
        os.makedirs(self.work, exist_ok=True)
        self.flags = ['-O2', *occ.cflags(self.main), '-I', finer(self.work), '-I', RUNTIME]
        self.built = [occ.HELPER_OPT, *occ.cflags(self.main), *(['-DRECOMP_ICACHE'] if self.main else []), '-nostdlibinc', '-isystem', os.path.join(RUNTIME, 'nocrt'), '-DGAME_NOCRT',
                      '-I', finer(self.work), '-I', RUNTIME]   # (the reference's statements and the helpers: as the build compiles a cold unit)
        self.words = np.frombuffer(d['img'][:d['text']], '<u4').copy()
        self.d, self.lifter = d, lifter
        mine = np.concatenate([self.words[a // 4:(a + z) // 4] for a, z, _k in funcs]) if funcs else self.words[:0]
        more = [x for x in np.unique(same_word(np.unique(mine))).tolist() if x & 0xFF200C00 == 0x1E200400]   # (fccmp: made by its own C)
        self.module = occ.Module(d['img'], self.base, funcs, d['entries'], d['pads'], lifter, self.main, re.sub(r'\W', '_', self.name), more=more)
        self.module.source = source
        self.module.open = True
        self.at = np.concatenate([[0], np.cumsum([z // 4 for _a, z, _k in funcs])])          # a slot for each instruction of each function
        self.word = np.concatenate([np.arange(a // 4, (a + z) // 4) for a, z, _k in funcs]) if funcs else np.zeros(0, 'i8')
        self.func = np.repeat(np.arange(len(funcs)), np.diff(self.at))
        reach = ctypes.create_string_buffer(len(self.words) + 1)
        self.module.reach = ctypes.addressof(reach)
        self.obj = os.path.join(self.work, 'round.obj')
        self.done, self.left, self.stats = self.module.compile(funcs, self.obj)
        self.module.reach = None
        self.stores = None
        if self.done and self.at[-1] < 3000000:
            self.stores = self.check_stores()
        done = set(self.done)
        self.ok = np.array([f in done for f in funcs], bool)
        self.inside = (np.frombuffer(reach.raw, 'u1')[self.word] > 0) & self.ok[self.func]
        self.blocks()

    def check_stores(self, funcs=None):
        """check_stores.py on these functions' code as the build has it (no entries of a test's)."""
        m, obj = self.module, os.path.join(self.work, 'stores.obj')
        m.lines, enter, m.enter = obj + '.lines', m.enter, b''
        m.compile(funcs or self.done, obj)
        m.enter, m.lines = enter, None
        return check_stores.check(obj, obj + '.lines', self.d['img'][:self.d['text']], not self.main)

    def blocks(self):
        """Where a run may start: the first instruction of every block and the one after every call; and what leads to each."""
        w, at, n = self.words[self.word].astype('i8'), self.word, len(self.word)
        off = np.zeros(n, 'i8')
        wide, near, bit = (w & 0x7C000000) == 0x14000000, ((w & 0x7E000000) == 0x34000000) | ((w & 0xFF000010) == 0x54000000), (w & 0x7E000000) == 0x36000000
        jump = wide & (w >> 31 == 0) | near | bit
        off[wide] = ((w[wide] & 0x3FFFFFF) ^ 0x2000000) - 0x2000000
        off[near] = ((w[near] >> 5 & 0x7FFFF) ^ 0x40000) - 0x40000
        off[bit] = ((w[bit] >> 5 & 0x3FFF) ^ 0x2000) - 0x2000
        first, size = np.array([a // 4 for a, _z, _k in self.funcs])[self.func], np.array([z // 4 for _a, z, _k in self.funcs])[self.func]
        to = at + off - first
        good = jump & (to >= 0) & (to < size)
        lead = np.zeros(n + 1, bool)
        dest = self.at[:-1][self.func[good]] + to[good]
        lead[dest] = True
        lead[1:][jump | ((w & 0xFC000000) == 0x94000000) | ((w & 0xFFFFFC1F) == 0xD63F0000) | ((w & 0xFFFFFC1F) == 0xD65F0000) | ((w & 0xFFFFFC1F) == 0xD61F0000)] = True
        arcs = [(np.nonzero(good)[0], dest)]
        tabs, targets = np.frombuffer(self.module.tabs, '<u4').reshape(-1, 4), np.frombuffer(self.module.targets, '<u4')
        tab = {int(t[0]): targets[int(t[1]):int(t[1]) + int(t[2])] // 4 for t in tabs}
        for s in np.nonzero((w & 0xFFFFFC1F) == 0xD61F0000)[0].tolist():
            t = tab.get(int(at[s]) * 4)
            if t is not None and len(t):
                t = self.at[self.func[s]] + t.astype('i8') - first[s]
                lead[t] = True
                arcs.append((np.full(len(t), s), t))
        lead = lead[:n]
        lead[self.at[:-1]] = True
        self.block, self.leader = np.cumsum(lead) - 1, np.nonzero(lead)[0]
        self.arcs = [np.concatenate(x) for x in zip(*arcs)]
        self.compare = self.inside & (same_word(self.words[self.word]) != 0)
        self.cond = self.inside & (((w & 0x7E000000) == 0x34000000) | bit | (((w & 0xFF000010) == 0x54000000) & ((w & 15) < 14)))
        self.first, self.jumps = first, np.nonzero(good & self.inside)[0]

    def prepare(self):
        """The files occsweep.c reads, and the objects every round links."""
        w, used = self.words, np.zeros(len(self.words), bool)
        used[self.word[self.ok[self.func]]] = True
        for mask, value in ((0x7C000000, 0x14000000), (0x7E000000, 0x34000000), (0x7E000000, 0x36000000), (0xFF000010, 0x54000000), (0xFFFFFC1F, 0xD63F0000),
                            (0xFFFFFC1F, 0xD65F0000), (0xFFFFFC1F, 0xD61F0000), (0x1F000000, 0x10000000), (0x3B000000, 0x18000000)):
            used &= (w & mask) != value
        at = np.nonzero(used)[0]                               # (only these words: there are 15 million, and eleven parts side by side)
        same = same_word(w[at])
        distinct = np.unique(np.concatenate([w[at], same[same != 0]]))
        word_eq = np.zeros(len(w), '<u4')
        word_eq[at[same != 0]] = np.searchsorted(distinct, same[same != 0])
        word_of, unknown, rows, args, templates = np.zeros(len(w), '<u4'), [], [], [], {}
        word_of[used] = np.searchsorted(distinct, w[used])
        for x in distinct.tolist():
            text = occ.statement(self.lifter, x)
            if text is None or text.startswith('guest_trap("brk"'):
                rows += [0xFFFFFFFF if text is None else 0xFFFFFFFE, 0]
                if text is None:
                    unknown.append(x)
                continue
            if re.search(r'\bgoto\b|\breturn\b|guest_|call_indirect', text):
                sys.exit('%08x: %s' % (x, text))
            t, nums = shape(text)
            rows += [templates.setdefault(t, (len(templates), text))[0], len(args)]
            args += nums
        self.unknown = used & np.isin(w, np.array(unknown, '<u4'))
        self.objects = self.compile_templates(templates)
        dump = {'fns': struct.pack('<%dI' % (3 * len(self.funcs)), *(x for f in self.funcs for x in f)), 'pads': self.module.pads, 'tabs': self.module.tabs, 'targets': self.module.targets,
                'word_of': word_of.tobytes(), 'word_eq': word_eq.tobytes(), 'words': np.array(rows, '<u4').tobytes(), 'args': np.array(args, '<u8').tobytes(), 'entry': bytes(self.module.entry)}
        for n, data in dump.items():
            open(os.path.join(self.work, n + '.bin'), 'wb').write(data)
        set_of = set(self.d['entries'])
        names = {b'f_%x' % (self.base + a) for a in set_of}
        ends = {self.base + a + z for a, z, _k in self.funcs if a + z in set_of}   # (where one goes on when the last instruction is made a nop)
        w = self.words[self.word].astype('i8')
        far = (w & 0x7C000000) == 0x14000000
        ends |= {self.base + int(a) for a in np.unique(self.word[far] * 4 + ((w[far] & 0x3FFFFFF ^ 0x2000000) - 0x2000000) * 4).tolist() if a in set_of}
        called = sorted({int(x[2:], 16) for x in set(re.findall(rb'(?<![0-9A-Za-z_])f_[0-9a-f]{8,12}(?![0-9a-z])', open(self.obj, 'rb').read())) & names} | ends)
        done = {f[0] for f in self.done}
        t = ['#include "runtime.h"\ntypedef void Guest(Ctx *c, uint64_t rp);\ntypedef void Stmt(Ctx *c, const uint64_t *p);\nvoid occt_stub(Ctx *c, uint64_t addr);\nconst uint64_t sweep_abort = 0x%xULL;\n' % self.d['abort']]
        t += ['void f_%x(Ctx *c) { occt_stub(c, 0x%xULL); }\n' % (a, a) for a in called]
        t += ['Guest g_%x;\n' % (self.base + a) for a in sorted(done)]
        t.append('Guest *const sweep_code[] = {%s};\n' % ', '.join('g_%x' % (self.base + a) if k else '0' for (a, _z, _k), k in zip(self.funcs, self.ok)))
        t.append(''.join('Stmt T_%d;\n' % k for k in range(len(templates))) + 'Stmt *const sweep_fn[] = {%s};\n' % ', '.join(['T_%d' % k for k in range(len(templates))] + ['0']))
        table, helpers = os.path.join(self.work, 'table.c'), os.path.join(self.work, 'helpers.c')
        open(table, 'w').write(''.join(t))
        open(helpers, 'w').write(self.module.helpers_c())
        jobs = [(table, ['-O1']), (helpers, None), (os.path.join(HERE, 'occsweep.c'), ['-D_CRT_SECURE_NO_WARNINGS']), (os.path.join(HERE, 'occ_marks.S'), []),
                (os.path.join(self.work, 'finer', 'marks_fine.S'), [])]

        def one(j):
            out = os.path.join(self.work, os.path.basename(j[0]).split('.')[0] + '.o')
            r, text = clang(['-c', *(self.built if j[1] is None else self.flags + j[1]), j[0], '-o', out])
            if r:
                sys.exit('%s:\n%s' % (j[0], text[-3000:]))
            return out
        with ThreadPoolExecutor(self.jobs) as pool:
            self.objects += pool.map(one, jobs)
        fine = self.objects.pop()
        self.marks = [self.objects.pop(), fine]               # the routines as the game has them, and with a mark for every byte
        self.globals()

    def compile_templates(self, templates):
        """The statements, their numbers as arguments; one that takes no variable there is refused, not guessed at. At -O0, as
        Arena builds its cold code: with a NaN in both operands the first one's comes out, and -O2 swaps operands as it likes."""
        rows = sorted((k, t) for t, (k, _o) in templates.items())

        def one(n):
            path = os.path.join(self.work, 't%03d' % (n // 400))
            open(path + '.c', 'w').write('#include "runtime.h"\n' + ''.join('void T_%d(Ctx *c, const uint64_t *p) { %s }\n' % r for r in rows[n:n + 400]))
            r, text = clang(['-c', *self.built, '-ferror-limit=20', path + '.c', '-o', path + '.o'])
            if r:
                sys.exit('statements that take no variable:\n' + text[-4000:])
            return path + '.o'
        with ThreadPoolExecutor(self.jobs) as pool:
            return list(pool.map(one, range(0, len(rows), 400)))

    def globals(self):
        """The image as it is loaded, with pointers in nearly all the empty words of its data: one the game sets at run time is
        zero in the file, and every run ended at the first use of one."""
        raw = np.frombuffer(self.d['image'], '<u8').copy()
        a = (self.d['text'] + 7) // 8
        at = a + np.nonzero(raw[a:] == 0)[0]
        h = np.random.default_rng(7).integers(0, 1 << 40, len(at), dtype='u8')
        raw[at] = np.where(h % 16 < 13, 0x7E02000000 + (h >> 8 & 0x3FFF8), np.where(h % 16 < 15, h >> 8 & 7, 0))
        self.image = os.path.join(self.work, 'image.bin')
        raw.tofile(self.image)
        self.d['image'] = None                                 # (not needed any more, and large)

    def turn(self, turned, on, same=None, moved=()):
        """The guest code with these branches the other way round, these compares of a register with itself (on: a nop for each instruction the lifter does not know;
        moved: these branches lead somewhere else in their function, always)."""
        code, b = self.words.copy(), (self.words & 0xFF000010) == 0x54000000
        code[turned & b] ^= 1
        code[turned & ~b] ^= 1 << 24
        if same is not None and same.any():
            code[same] = same_word(code[same])
        if on:
            code[self.unknown] = 0xD503201F
        for at, to in moved:
            code[at] = 0x14000000 | (to - at) & 0x3FFFFFF
        return code

    def move(self, rng, seen):
        """Branches that were run, each led to a block no run got to (a case of a switch, what stands behind a call that does not return): [(word, word)]. The
        block is entered as in the game, by a jump, so it counts, which the block a run starts in does not."""
        lost = self.leader[(self.inside & ~seen)[self.leader]]
        ways = self.jumps[seen[self.jumps]]
        lost, ways = lost[rng.permutation(len(lost))], ways[rng.permutation(len(ways))]
        by, out = {}, []
        for i in ways.tolist():
            by.setdefault(int(self.func[i]), []).append(i)
        for i in lost.tolist():
            q = by.get(int(self.func[i]))
            if q and len(q) > 0:
                out.append((int(self.word[q.pop()]), int(self.word[i])))
        return [m for m in out if rng.random() < 0.5]

    def build(self, code, todo, enter, fine=0):
        path, exe = os.path.join(self.work, 'code.bin'), os.path.join(self.work, 'sweep.exe')
        code.tofile(path)
        todo.astype('u1').tofile(path + '.todo')
        self.module.enter = np.unique(np.asarray(enter, '<u4') * 4).astype('<u4').tobytes()
        open(path + '.enter', 'wb').write(self.module.enter)
        ctypes.memmove(self.module.img, code.tobytes(), len(code) * 4)
        now, _left, stats = self.module.compile(self.funcs, self.obj)
        if now != self.done:
            self.lost = sorted(set(self.done) - set(now))
            self.quiet or print('  this round leaves out %d functions the first did not (%s)' % (len(set(self.done) - set(now)), stats), flush=True)
            return None, None
        obj = self.obj
        if fine and self.main:                             # (marks made in the functions themselves, In.inl: a byte for a mark there too)
            obj += '.fine.obj'
            open(obj, 'wb').write(open(self.obj, 'rb').read().replace(b'\x49\xc1\xe3\x1b\x49\xc1\xeb\x23\x41\xc6\x83', b'\x49\xc1\xe3\x23\x49\xc1\xeb\x23\x41\xc6\x83'))
        r, text = clang([*self.objects, self.marks[fine], obj, '-o', exe])
        if r:
            sys.exit(text[-3000:])
        return exe, path

    def go(self, exe, path, todo, states, seed, fine=0):
        """One round's runs: (what they went over, the lines about differences, the counts)."""
        got, lines, counts, n = np.zeros(len(self.word), 'u1'), [], np.zeros(7, 'i8'), len(self.funcs)
        size = np.where(todo, np.diff(self.at) + 40, 0).cumsum()
        cuts = [0, *np.unique(np.searchsorted(size, np.linspace(0, size[-1], self.jobs + 1)[1:-1])).tolist(), n]

        env = {**os.environ, 'OCCSWEEP_FINE': '1'} if fine else None

        def part(p):
            a, b = p
            while a < b:
                out = os.path.join(self.work, 'cov%d.bin' % p[0])
                for t in range(30):                        # (now and then something of Windows' own is where the image or the heap must go)
                    with open(out + '.at', 'w') as err:
                        q = subprocess.run([exe, self.image, '%x' % self.base, self.work, str(a), str(b), str(states), str(seed), path, out], stdout=subprocess.PIPE, stderr=err, text=True, creationflags=IDLE, env=env)
                    if os.path.exists(out):
                        break
                    time.sleep(0.02 * t)
                else:
                    sys.exit('NOT TESTED: the program does not begin (%#x): %s' % (q.returncode & 0xFFFFFFFF, open(out + '.at').read()[-200:]))
                lines.extend(x for x in q.stdout.splitlines() if x.startswith(('DIFF', 'ONCE', 'SELF', 'STRAY')))
                for x in q.stdout.splitlines():
                    if x.startswith('RUNS'):
                        counts[:] += [int(v) for v in x.split()[1::2]]
                stop = b
                if q.returncode:                           # (it ended: a stray write into the program itself; on with the next)
                    last = open(out + '.at').read().split()
                    stop = int(last[-1]) if last and last[-1].isdigit() else a
                    lines.append('DIFF %d 0 %x the program ended with %#x' % (stop, self.base + self.funcs[stop][0], q.returncode & 0xFFFFFFFF))
                data = np.fromfile(out, 'u1')
                s, e = self.at[a], self.at[stop]
                if len(data) < e - s:
                    sys.exit('NOT TESTED: a short record, functions %d to %d, the program ended with %#x' % (a, stop, q.returncode & 0xFFFFFFFF))
                got[s:e] |= data[:e - s]
                os.remove(out)
                a = stop + 1 if q.returncode else b
        with ThreadPoolExecutor(self.jobs) as pool:
            list(pool.map(part, zip(cuts, cuts[1:])))
        return got, lines, counts

    def aim(self, rng, seen, part):
        """--aim: for every block no run got through, a short block of the same function that ends in a branch: a run starts there and the branch leads to it.
        (blocks, moves). The block a run starts in does not count; the one the branch leads to does.
        part: only so many of them this time, for a function in which every block with a branch is one of them."""
        w = self.words[self.word]
        lost, sums = np.unique(self.block[self.inside & ~seen]), np.unique(self.block[self.inside & ~seen & arithmetic(w)])
        lost = lost[rng.random(len(lost)) < part]
        sums = np.intersect1d(sums, lost)
        head = self.leader[self.block[self.jumps]]
        access = np.concatenate([[0], np.cumsum((w >> 27 & 1 > 0) & (w >> 25 & 1 == 0))])       # (loads and stores: they may end the run)
        ways = self.jumps[(self.word[head] != self.first[head]) & ~np.isin(self.block[self.jumps], lost)]
        head = self.leader[self.block[ways]]
        cost = ways - head + 20 * (access[ways] - access[head]) + rng.random(len(ways)) * 12
        order = np.lexsort((cost, self.func[ways]))
        ways, head, of = ways[order], head[order], self.func[ways][order]
        start, taken = np.searchsorted(of, np.arange(len(self.funcs) + 1)), {}
        enter, moved = [], []
        for b in [*rng.permutation(sums).tolist(), *rng.permutation(np.setdiff1d(lost, sums)).tolist()]:      # (those that work something out first)
            f = int(self.func[self.leader[b]])
            k = start[f] + taken.get(f, 0)
            if k < start[f + 1]:
                taken[f] = taken.get(f, 0) + 1
                enter.append(int(self.word[head[k]]))
                moved.append((int(self.word[ways[k]]), int(self.word[self.leader[b]])))
        return np.array(sorted(set(enter)), '<u4'), moved, np.isin(np.arange(len(self.funcs)), list(taken))

    def run(self, rounds, turning, states, seed):
        n, nw, func, inside, cond, compare = len(self.word), len(self.words), self.func, self.inside, self.cond, self.compare
        got, met, history = np.zeros(n, 'u1'), np.zeros(n, 'u1'), np.zeros(n, 'u8')
        counts, kept, t0 = np.zeros(7, 'i8'), [], time.time()
        if self.before:                                    # (what an earlier sweep of the same code went over: --before, a --seen file)
            z = dict(np.load(self.before))                     # (each read once: a file of thousands of functions)
            old = {int(a): z['got'][int(x):int(y)] for a, x, y in zip(z['start'], z['at'], z['at'][1:])}
            for k, f in enumerate(self.funcs):
                if f[0] in old:
                    got[self.at[k]:self.at[k + 1]] = old[f[0]]
        for r in range(rounds):
            rng = np.random.default_rng((seed, r))
            strong = got & 15 if r >= turning + 2 else got | got >> 4
            full = (strong & 1 > 0) & (~cond | (strong & 6 == 6)) & (~compare | (strong & 8 > 0))
            unfull = inside & ~full
            todo = self.ok & (np.bincount(func[unfull], minlength=len(self.funcs)) > 0)
            if not todo.any():
                break
            turned, enter, on, same = np.zeros(nw, bool), [], r % 4 == 3, np.zeros(nw, bool)
            if r and not self.aiming:                      # (half of the compares that never saw equal values: of one with itself this time)
                same[self.word[compare & (strong & 8 == 0) & (rng.random(n) < 0.5)]] = True
            if self.aiming:
                equal = compare & (strong & 8 == 0) if r % 2 == 0 else np.zeros(n, bool)
                same[self.word[equal]] = True              # (every second round: the compares that never saw equal values, of one with itself)
                enter, moved, some = self.aim(rng, ((got | got >> 4) & 1 > 0) & ~equal, (1, 1, .6, .6)[r % 4])
                todo &= some
                if not todo.any():
                    continue
            elif r >= turning:
                pick = cond & (strong & 1 > 0) & (strong & 6 != 6) & (rng.random(n) < 0.5) | cond & (strong & 1 == 0) & (rng.random(n) < 0.3)
                turned[self.word[pick]] = True
                wanted = np.zeros(len(self.leader) + 1, bool)
                wanted[self.block[unfull]] = True
                before = wanted.copy()
                before[:-1] |= wanted[1:]
                before[self.block[self.arcs[0]]] |= wanted[self.block[self.arcs[1]]]
                s = self.leader[before[:-1] & (rng.random(len(self.leader)) < (0.3, 0.12, 0.5, 0.05)[r % 4])]
                s = s[inside[s] & (self.word[s] != self.first[s]) & todo[func[s]]]
                enter = np.unique(self.word[s])
            elif r:
                one = np.nonzero(cond & (strong & 1 > 0) & (strong & 6 != 6))[0]
                one = one[np.lexsort((rng.random(len(one)), func[one]))]
                pick = one[np.concatenate([[True], func[one][1:] != func[one][:-1]])] if len(one) else one   # (one a function)
                when = np.zeros(len(self.funcs), 'u1')
                when[func[pick]] = met[pick]
                turned[self.word[cond & (history >> when[func].astype('u8') & 1 > 0)]] = True
                turned[self.word[pick]] ^= True
                turned[self.word[one[rng.random(len(one)) < (0.0, 0.15, 0.04, 0.4)[r % 4]]]] ^= True
            if not self.aiming:
                moved = self.move(rng, (got | got >> 4) & 1 > 0) if self.moving and r % 4 in (1, 2) else []
            history |= turned[self.word].astype('u8') << np.uint64(r)
            fine = int(r % 4 != 2)                             # (three rounds of four with a mark for every byte; the first both ways)
            exe, path = self.build(self.turn(turned, on, same, moved), todo, enter, fine)
            if not exe:                                    # (a changed function the compiler refuses: this round without the changes in it)
                for a, z, _k in self.lost:
                    turned[a // 4:(a + z) // 4] = same[a // 4:(a + z) // 4] = False
                    moved = [m for m in moved if not a <= m[0] * 4 < a + z]
                    todo &= np.array([f[0] != a for f in self.funcs])
                    enter = np.array([e for e in enter if not a <= e * 4 < a + z], '<u4')
                    print('  round %d: %s %x is refused with this round\'s changes, so it waits for the next' % (r, self.name, self.base + a), flush=True)
                exe, path = self.build(self.turn(turned, on, same, moved), todo, enter, fine)
            if not exe:
                kept.append({'module': self.name, 'line': 'DIFF 0 0 0 round %d: other functions left out' % r})
                break
            fresh, lines, c = self.go(exe, path, todo, states, seed, fine)
            lines = [(x, fine) for x in lines]
            counts += c
            if not r:
                exe, path = self.build(self.turn(turned, on, same, moved), todo, enter)
                _f, more, c = self.go(exe, path, todo, states, seed)
                lines += [(x, 0) for x in more]
                counts += c
            met[((fresh | fresh >> 4) & 1 > 0) & ((got | got >> 4) & 1 == 0)] = r
            if len(enter):                                 # (the block a run started in, whatever function's: not as in the game)
                own = np.zeros(len(self.leader), bool)
                own[self.block[np.isin(self.word, enter)]] = True
                fresh[own[self.block]] = 0
            got |= fresh
            for x, f in lines:
                k = int(x.split()[1])
                a, z, _k = self.funcs[k]
                kept.append({'module': self.name, 'line': x, 'round': r, 'state': int(x.split()[2]), 'seed': seed, 'on': on, 'fine': f, 'function': k, 'funcs': None,
                             'turned': (np.nonzero(turned[a // 4:(a + z) // 4])[0] * 4 + a).tolist(), 'same': (np.nonzero(same[a // 4:(a + z) // 4])[0] * 4 + a).tolist(), 'enter': [int(e) * 4 for e in enter if a <= e * 4 < a + z],
                             'moved': [m for m in moved if a <= m[0] * 4 < a + z]})
            ends = got & 15
            self.quiet or print('  round %d: %d functions, %d turned, %d entries; run %.2f %%, run to the end of the function %.2f %%; %d differences, %.0f s' % (
                r, todo.sum(), turned.sum(), len(enter), 100 * ((got | got >> 4) & 1 > 0)[inside].mean(), 100 * ((ends & 1 > 0) & (~cond | (ends & 6 == 6)))[inside].mean(),
                sum(k['line'][:4] != 'SELF' for k in kept), time.time() - t0), flush=True)
        ends = got & 15
        clear = (ends & 1 > 0) & (~cond | (ends & 6 == 6)) | ~inside
        self.got = got
        seen = (got | got >> 4) & 1 > 0
        w = self.words[self.word].astype('i8')
        kinds = [((w & 0xFF200C00) == 0x1E200800) | ((w & 0xFF000000) == 0x1F000000), ((w & 0x9F20C400) == 0x0E20C400) | ((w & 0x8F803400) == 0x0F801000)]   # (occsweep.c, floats)
        every = got | got >> 4
        self.quiet or print('  float arithmetic: ' + '; '.join('%s %d, %d run, %d with x86\'s own NaN in an operand, %d with a signalling one' % (
            name, (k & inside).sum(), (k & inside & (every & 1 > 0)).sum(), (k & inside & (every & 2 > 0)).sum(), (k & inside & (every & 4 > 0)).sum()) for name, k in zip(('scalar', 'vector'), kinds)), flush=True)
        self.quiet or print('  compares: %d, %d run, %d with equal values' % (compare.sum(), (compare & seen).sum(), (compare & ((got | got >> 4) & 8 > 0)).sum()), flush=True)
        self.clear = self.ok & (np.bincount(func[~clear], minlength=len(self.funcs)) == 0)
        return got, counts, kept


def main():
    ctypes.windll.kernel32.SetPriorityClass(ctypes.c_void_p(-1), IDLE)   # (what it starts is idle too)
    images, gen, work = os.path.abspath(arg('--images')), arg('--gen'), os.path.abspath(arg('--work'))
    gen = os.path.abspath(gen) if gen else os.path.join(images, 'work')
    os.makedirs(work, exist_ok=True)
    os.environ.setdefault('RECOMP_OCC_DIR', work)
    names, bad, jobs = arg('--modules', 'main').split(','), 0, int(arg('--jobs', '1'))
    if names == ['all']:
        names = ['main'] + [m['name'] for m in json.load(open(os.path.join(images, 'work', 'ro_study', 'nro_map.json')))]
    for name in names:
        t0 = time.time()
        d, lifter = load(images, gen, name)
        funcs, only = d['funcs'], arg('--only')
        if only:
            only = {int(x, 16) for x in (open(only[1:]).read().replace('\n', ',') if only[0] == '@' else only).split(',') if x}
            funcs = [f for f in funcs if f[0] in only or f[0] + d['base'] in only]
        elif arg('--sample'):
            n = min(len(funcs), int(arg('--sample')))
            funcs = [funcs[i] for i in sorted(np.random.default_rng(int(arg('--seed', '1'))).choice(len(funcs), n, replace=False).tolist())]
        s = Sweep(d, lifter, funcs, work, jobs, os.path.abspath(arg('--source')) if arg('--source') else None)
        size = sum(f[1] for f in s.funcs) // 4
        print('%s: %d functions of %d, %d instructions; %d compiled (%d instructions), %d left to clang; %s; %.0f s' % (
            name, len(funcs), len(d['funcs']), size, len(s.done), sum(f[1] for f in s.done) // 4, len(s.left), s.stats, time.time() - t0), flush=True)
        if s.stores:
            print('  the stores in the code: %s; %s' % (', '.join('%d %s' % (v, k) for k, v in s.stores[1].items()), '%d WRONG' % len(s.stores[0]) if s.stores[0] else 'none wrong'), flush=True)
            for x in s.stores[0][:5]:
                print('    %s' % (x,))
            bad += len(s.stores[0])
        kept_at = os.path.join(s.work, 'differences.json')
        if arg('--replay'):
            k = json.load(open(kept_at))[int(arg('--replay'))]
            s.prepare()
            turned, todo = np.zeros(len(s.words), bool), np.zeros(len(s.funcs), bool)
            turned[np.array(k['turned'], 'i8') // 4] = True
            todo[k['function']] = True
            same = np.zeros(len(s.words), bool)
            same[np.array(k.get('same', []), 'i8') // 4] = True
            exe, path = s.build(s.turn(turned, k['on'], same, k.get('moved', ())), todo, [e // 4 for e in k['enter']], k.get('fine', 0))
            print(k)
            env = dict(os.environ, OCCSWEEP_DUMP='1', OCCSWEEP_STATE=str(k['state']), **({'OCCSWEEP_FINE': '1'} if k.get('fine') else {}))
            subprocess.run([exe, s.image, '%x' % s.base, s.work, str(k['function']), str(k['function'] + 1), str(max(int(arg('--states', '16')), 16)), str(k['seed']), path, os.path.join(s.work, 'cov.replay')], env=env)
            return 0
        if not s.done:
            continue
        s.prepare()
        s.moving, s.aiming, s.before = '--moved' in sys.argv, '--aim' in sys.argv, arg('--before')
        got, counts, kept = s.run(int(arg('--rounds', '8')), int(arg('--turning', '4')), int(arg('--states', '16')), int(arg('--seed', '1')))
        json.dump(kept, open(kept_at, 'w'))
        if arg('--seen'):                                      # (what was run, an instruction a byte: occsweep.c, RAN ...; and which function's)
            np.savez_compressed(arg('--seen'), got=got, inside=s.inside, at=s.at, start=np.array([f[0] for f in s.funcs]), word=s.words[s.word])
        differ = [k for k in kept if k['line'][:4] != 'SELF']
        for k in differ[:int(arg('--show', '8'))]:
            print('   ' + k['line'][:420])
        print('%s: %d runs, %d to the end, %d to a bad access both make, %d without a verdict, %d DIFFERENT (%d functions), %d that did not repeat; %d pages marked; %d of %d functions seen whole; %.0f s' % (
            name, *counts[:5], len({k['line'].split()[3] for k in differ}), counts[5], counts[6], s.clear.sum(), len(s.done), time.time() - t0), flush=True)
        bad += len(differ)
    return int(bool(bad)) if '--expect' not in sys.argv else int(not bad)


if __name__ == '__main__':
    sys.exit(main())
