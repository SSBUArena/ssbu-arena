"""What Arena's lifter finds out about a module by lifting all of it (recomp_eh.py, recomp_nro.py: function starts, extra branch
targets, landing pads, funcs.h, table.c, imports.c), found from the instruction words alone, for the build with our compiler
(occ_build.py). test_occ_lift.py compares every list and file with what the lifter wrote."""
import bisect
import json
import os
import re
import struct
import sys

import numpy as np

import occ


def lifter_of(name, entry=None, ro=None):
    """(the lifter's module set up for this module of the game, its Env). entry: the module's line of nro_map.json."""
    if name == 'main':
        import recomp as lifter
        env = lifter.Env()
        env.imports, env.full = set(), True
        return lifter, env
    import recomp_nro as lifter
    env = lifter.select(os.path.join(ro, 'nro', os.path.basename(entry['file'])), entry['base'] if isinstance(entry['base'], int) else int(entry['base'], 16))
    return lifter, env


def words_of(lifter):
    return np.frombuffer(lifter.IMG, '<u4', (lifter.TEXT_SIZE & ~3) // 4, lifter.FILE_OFF).astype('i8')


def compute_starts(lifter, w, main):
    """The lifter's Env.compute_starts: offsets."""
    img, size, at, out = lifter.IMG[lifter.FILE_OFF:], lifter.TEXT_SIZE, np.arange(len(w)), []
    bl = (w & 0xFC000000) == 0x94000000
    out.append(at[bl] * 4 + (((w[bl] & 0x3FFFFFF) ^ 0x2000000) - 0x2000000) * 4)
    rela = np.frombuffer(img[lifter.RELA:lifter.RELA + lifter.RELASZ // 24 * 24], '<i8').reshape(-1, 3)
    out.append(rela[rela[:, 1] == 0x403, 2])

    def imm(i):
        return (((w[i] >> 5 & 0x7FFFF) << 2 | (w[i] >> 29 & 3)) ^ 0x100000) - 0x100000
    adrp, add = (w & 0x9F000000) == 0x90000000, np.nonzero((w & 0xFFC00000) == 0x91000000)[0]
    found = np.full(len(add), -1)
    for k in range(8, 0, -1):                              # (the nearest one before it wins)
        i = add - k
        j = np.maximum(i, 0)
        hit = (i >= 0) & adrp[j] & ((w[j] & 31) == (w[add] >> 5 & 31))
        found[hit] = i[hit]
    add, found = add[found >= 0], found[found >= 0]
    out.append((found * 4 & ~0xFFF) + (imm(found) << 12) + (w[add] >> 10 & 0xFFF))
    adr = np.nonzero((w & 0x9F000000) == 0x10000000)[0]
    if hasattr(lifter, 'is_jump_table_adr'):
        text = img[:size]
        adr = np.array([i for i in adr.tolist() if not lifter.is_jump_table_adr(text, i)], 'i8')
    out.append(adr * 4 + imm(adr))
    n = (lifter.STRTAB - lifter.SYMTAB) // 24 if main else lifter.NSYM
    out.append(np.array([v for info, sh, v in (struct.unpack_from('<4xBxHQ', img, lifter.SYMTAB + i * 24) for i in range(n)) if sh and info & 15 == 2], 'i8'))
    first = 0
    if not main:
        first = 0x80
        out.append(np.array(lifter.DYN_ENTRIES, 'i8'))
        extra = os.path.join(os.path.dirname(os.path.abspath(lifter.__file__)), 'nro_entries.json')
        if os.path.exists(extra):
            out.append(np.array([int(x, 16) for x in json.load(open(extra)).get(lifter.MODULE, [])], 'i8'))
    a = np.unique(np.concatenate(out))
    return a[(a >= first) & (a < size) & (a % 4 == 0)]


def branches(w):
    """(places of the branches and calls that name their target, the targets): word numbers."""
    at = np.arange(len(w))
    out = []
    for mask, value, shift, bits in ((0x7C000000, 0x14000000, 0, 26), (0xFF000000, 0x54000000, 5, 19), (0x7E000000, 0x34000000, 5, 19), (0x7E000000, 0x36000000, 5, 14)):
        i = at[(w & mask) == value]
        out.append((i, i + (((w[i] >> shift & (1 << bits) - 1) ^ 1 << bits - 1) - (1 << bits - 1))))
    i, t = (np.concatenate(x) for x in zip(*out))
    o = np.argsort(i, kind='stable')
    return i[o], t[o]


class Module:
    """The functions of one module, as offsets from its base:
      starts      where the lift begins a function (they also end the one before)
      functions   every f_ of the module, sorted: the starts and the branch targets the lift finds outside a function
      stubs       {function: (symbol, None) of an import or (None, the function it goes to)}
      code        [(function, its length, occ.PLAIN / TWO / CATCH)] of all the others
      pads        [(function, landing pad)]"""

    def __init__(self, name, lifter, env, eh):
        """eh: (landing pads, functions that catch, function starts), guest addresses (nro_eh.py, recomp_eh.py)."""
        self.name, self.lifter, self.env, self.main, self.base = name, lifter, env, name == 'main', lifter.BASE
        base, w = self.base, words_of(lifter)
        size = len(w) * 4
        s = np.union1d(compute_starts(lifter, w, self.main), np.array([a - base for a in eh[2]], 'i8'))
        self.starts = s.tolist()
        env.starts = [base + a for a in self.starts]
        self.stubs = {}
        maybe = s[s + 16 <= lifter.TEXT_SIZE]
        maybe = maybe[((w[maybe // 4] & 0x9F00001F) == 0x90000010) & (w[maybe // 4 + 3] == 0xD61F0220)]
        known, new = set(self.starts), set()

        def stub(a):
            p = env.plt_entry(base + a)
            if p:
                self.stubs[a] = (None, p[2]) if p[1] else (p[0], None)
                if p[1]:
                    new.add(p[2])
            return bool(p)
        lifted = np.zeros(len(s), bool)                    # (a function whose words are lifted: not a stub's)
        lifted[:] = True
        lifted[np.searchsorted(s, [a for a in maybe.tolist() if stub(a)]).astype('i8')] = False
        i, t = branches(w)
        f = np.searchsorted(s, i * 4, 'right') - 1
        ends = np.append(s[1:], lifter.TEXT_SIZE)
        ok = f >= 0
        i, t, f = i[ok], t[ok], f[ok]
        out = lifted[f] & ((t * 4 < s[f]) | (t * 4 >= ends[f]))
        new.update(np.unique(t[out] * 4).tolist())
        every, extra = list(self.starts), []
        while True:
            new = {a for a in new if a not in known and 0 <= a < lifter.TEXT_SIZE}
            if not new:
                break
            known |= new
            todo, new = sorted(new), set()
            extra += todo
            for a in todo:
                if stub(a):
                    continue
                end = self.end(a)
                lo, hi = np.searchsorted(i, [a // 4, end // 4])
                x = t[lo:hi] * 4
                new.update(x[(x < a) | (x >= end)].tolist())
        self.functions = sorted(every + extra)
        pads, catchers = [p - base for p in eh[0]], {c - base for c in eh[1]}
        self.code, self.pads = [], []
        for a in self.functions:
            if a in self.stubs:
                continue
            end = self.end(a)
            some = pads[bisect.bisect_left(pads, a):bisect.bisect_left(pads, end)]
            self.code.append((a, end - a, occ.CATCH if a in catchers else occ.TWO if some else occ.PLAIN))
            self.pads += [(a, p) for p in some]
        first = {}
        for a, p in sorted((p, a) for a, p in self.pads):      # (a pad in two functions: the outer one)
            first.setdefault(a, p)
        self.resume = sorted((base + p, base + a) for p, a in first.items())
        self.catchers = catchers

    def end(self, a):
        i = bisect.bisect_right(self.starts, a)
        return self.starts[i] if i < len(self.starts) else self.lifter.TEXT_SIZE

    def write_tables(self, out):
        """funcs.h, table.c and imports.c, as the lifter writes them."""
        os.makedirs(out, exist_ok=True)
        functions = [self.base + a for a in self.functions]
        if not self.main:
            return self.lifter.write_tables(out, functions, self.resume)
        L = self.lifter                                    # (recomp_eh.py, main)
        with open(os.path.join(out, 'funcs.h'), 'w') as f:
            f.write('/* generated by recomp_eh.py -- do not edit */\n')
            f.write('void nro_catch_call(Ctx *c, void (*body)(Ctx *, uint64_t));\n')
            f.writelines('void f_%x(Ctx *c);\n' % a for a in functions)
            f.writelines('void u_%x(Ctx *c, uint64_t rp);\n' % a for a in sorted({e for _p, e in self.resume} | {self.base + a for a in self.catchers} & set(functions)))
        with open(os.path.join(out, 'table.c'), 'w') as f:
            f.write('/* generated by recomp_eh.py -- do not edit */\n#include "runtime.h"\n#include "funcs.h"\n\n')
            f.write('const FnEntry fn_table[] = {\n')
            f.writelines('  { 0x%xULL, f_%x },\n' % (a, a) for a in functions)
            f.write('};\nconst int fn_table_count = %d;\n' % len(functions))
            f.write('\n/* landing pad -> the function to call as fn(c, landing pad); sorted by address */\n')
            f.write('typedef struct { uint64_t lp; void (*fn)(Ctx *, uint64_t); } NroResume;\n')
            f.write('const NroResume resume_table_main[] = {\n')
            f.writelines('  { 0x%xULL, u_%x },\n' % x for x in self.resume)
            f.write('  { 0, 0 }\n};\nconst int resume_count_main = %d;\n' % len(self.resume))
        n = (L.STRTAB - L.SYMTAB) // 24
        with open(os.path.join(out, 'imports.c'), 'w') as f:
            f.write('/* generated by recomp.py -- do not edit */\n#include "runtime.h"\n\nconst DynSym dyn_syms[] = {\n')
            for i in range(n):
                name, _info, _other, shndx, value, _size = struct.unpack_from('<IBBHQQ', L.IMG, L.FILE_OFF + L.SYMTAB + i * 24)
                p = L.FILE_OFF + L.STRTAB + name
                f.write('  { "%s", 0x%xULL, %d },\n' % (L.IMG[p:L.IMG.index(b'\0', p)].decode('latin-1'), value, 1 if shndx else 0))
            f.write('};\nconst int dyn_sym_count = %d;\n' % n)

    def files(self, functions):
        return c_files(self.lifter, self.env, self.main, functions)

    def stubs_s(self):
        """The import stubs as assembly: what clang -O1 makes of the C the lifter writes for them (test_occ_lift.py)."""
        m, t = re.sub(r'\W', '_', self.lifter.MODULE) if not self.main else '', ['.text\n']
        for a, (sym, to) in sorted(self.stubs.items()):
            f = 'f_%x' % (self.base + a)
            t.append('.globl %s\n.p2align 4, 0x90\n%s:\n' % (f, f))
            if sym is None:
                t.append(' jmp f_%x\n' % (self.base + to))
            elif self.main:
                t.append(' movl $%d, %%%s\n jmp host_import\n' % (sym, 'esi' if occ.LINUX else 'edx'))
            else:
                t.append(' leaq nromod_%s(%%rip), %%%s\n movl $%d, %%%s\n jmp nro_import\n' % (m, 'rsi' if occ.LINUX else 'rdx', sym, 'edx' if occ.LINUX else 'r8d'))
        if occ.LINUX:                                              # (the library's own, as with -fvisibility=hidden)
            names = {'f_%x' % (self.base + x) for a, (sym, to) in self.stubs.items() for x in ((a,) if to is None else (a, to))}
            t += ['.hidden %s\n' % n for n in sorted(names)] + ['.section .note.GNU-stack, "", @progbits\n']
        return ''.join(t)


def c_files(lifter, env, main, functions):
    """{file name: text}: the C of these functions, each in the file and with the text the whole lift gives it (env.starts set)."""
    base, buckets, out = lifter.BASE, {}, {}
    for a in sorted(functions):
        buckets.setdefault(a // lifter.BUCKET, []).append(base + a)
    if main:
        import genflags
        import recomp_eh
        for b, entries in buckets.items():
            text = '/* generated by recomp_eh.py -- do not edit */\n#include "runtime.h"\n#include "funcs.h"\n\n' + '\n\n'.join(recomp_eh.lift_function(env, a)[0] for a in entries) + '\n'
            out['c_%04x.c' % b] = genflags.process(text, dict(all=0, full=0, masked=0, dead=0))
    elif buckets:
        every = [a for e in buckets.values() for a in e]
        out = dict(lifter.bucket_files(every, dict(zip(every, lifter._lift_part(env, every)[0])), base))
    return out
