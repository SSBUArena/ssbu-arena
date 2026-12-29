#!/usr/bin/env python3
"""Planted faults in Arena's own compiler: which of the three checks finds each?

    test_occ.py --images DIR --work DIR [--functions 60] [--rounds 3] [--faults a,b,...] [--modules main,lua2cpp_mario]

Each fault is a change of occ_opt.c. With the check at the encoder as it is, functions with the fault in them must be left to
clang (`compiler`); with that check taken out they are compiled, and then check_stores.py must see it in the code without a run
(`code`) and occsweep.py in the runs (`runs`: page marks, memory, registers, flags). Each line of FAULTS says who has to find it."""
import os
import re
import struct
import sys
import time

import numpy as np

import occsweep
from occsweep import Sweep, arg, load

M, S = 'main', 'script'
# name, [(text, instead)], modules it is in, who must find it: C the compiler's own check, S check_stores.py, R the runs
FAULTS = [
    ('a mark left out: some marked stores written as plain ones', [('    if (!marks(j, n)) {\n        if (!vec) { if', '    if (!marks(j, n) || n->imm == 8) {\n        if (!vec) { if')], (M, S), 'CSR'),
    ('main\'s store through x29 taken for one through SP', [('return j->in->spmark || n->rn != 31 || n->op == I_STLR;', 'return j->in->spmark || (n->rn != 31 && n->rn != 29) || n->op == I_STLR;')], (M,), 'CSR'),
    ('a script\'s store through SP not marked', [('return j->in->spmark || n->rn != 31', 'return n->rn != 31')], (S,), 'CSR'),
    ('the pair\'s second store left out', [('st_out(j, n, m, 0); st_out(j, n, m, 1);', 'st_out(j, n, m, 0);')], (M, S), 'CSR'),
    ('the pair\'s second store (and mark) at the first\'s address', [('    if (q) m.d += 1 << sz;\n    if (!marks', '    if (!marks')], (M, S), 'CSR'),
    ('a store and its mark a page further on', [('    lea(j, R11, m, 1);\n    char', '    if (n->imm == 16) m.d += 4096;\n    lea(j, R11, m, 1);\n    char')], (M, S), 'CR'),
    ('a store and its mark half as wide', [('n->op == I_STLR ? \'l\' : \'w\', 8 << sz)', 'n->op == I_STLR ? \'l\' : \'w\', 8 << (sz == 3 ? 2 : sz))')], (M, S), 'CSR'),
    ('the index not extended', [('ext(j, t, x, n->sk); x = t;', 'mov_rr(j, t, x, 1); x = t;')], (M, S), 'R'),
    ('an ordered store that compares first', [('n->op == I_STLR ? \'l\' : \'w\'', '\'w\'')], (M,), 'CSR'),
    ('another register\'s value stored', [('int g = q ? n->ra : n->rd, sz = n->sz, vec', 'int g = q ? n->rd : n->rd == 3 ? 4 : n->rd, sz = n->sz, vec')], (M, S), 'CR'),
    ('flags lost at a mark', [('        return;\n    }\n    clob(j);\n    int here', '        return;\n    }\n    int here')], (M, S), 'CR'),
    ('flags lost at a tail call', [('    pend(j, FLAGS); j->s.fl = FL_SLOT; flags_ok(j, FLAGS);\n', '    j->s.fl = FL_SLOT; flags_ok(j, FLAGS);\n')], (M, S), 'CR'),
    ('a register not written back before a call', [('    vflush(j); clob(j); flush(j, ~0u);\n', '    vflush(j); clob(j); flush(j, ~2u);\n')], (M, S), 'CR'),
    ('a vector register not written back before a call', [('    vflush(j); clob(j); flush(j, ~0u);\n', '    clob(j); flush(j, ~0u);\n')], (M,), 'CR'),
    ('c->fn of the function before', [('mov_ri(j, RAX, in->base + f.start); store(', 'mov_ri(j, RAX, in->base + f.start - 4); store(')], (M, S), 'R'),
    ('the first landing pad left out', [('        u32 k = pad_from(in, f.start);\n        test_rr', '        u32 k = pad_from(in, f.start) + 1;\n        test_rr')], (M, S), 'R'),
    ('x86\'s NaN left as it is', [('static void fnan(J *j, int d, int sz) {\n', 'static void fnan(J *j, int d, int sz) {\n    if (j) return;\n')], (M,), 'R'),
    ('greater taken for greater or equal', [('static const u8 sub[7] = {E_, AE_, S_, O_, A_, GE_, G_};', 'static const u8 sub[7] = {E_, AE_, S_, O_, A_, GE_, GE_};')], (M, S), 'R'),
    ('the registers taken for 16-byte aligned', [('? op - 0x18 : op);', '? op : op);')], (M, S), 'SR'),
    ('a vector\'s NaN operand 0xffc00000 comes out as 0x7fc00000', [('        if (nans) {\n', '        if (nans && !j) {\n')], (M,), 'R'),
    ('an indirect call\'s address in the wrong place', [('    call_sym(j, symbol(j, "occ_target")); loses(j, RAX);\n', '    lea(j, RDX, M(RDX, 4), 1); call_sym(j, symbol(j, "occ_target")); loses(j, RAX);\n')], (M,), 'R'),
    ('a read into xzr left out', [('if (rd == ZR) { load(j, alloc(j, 0), m, n->sz, n->sgn, n->to64); writeback', 'if (rd == ZR) { writeback')], (M,), 'C'),
    ('some reads 8 bytes further on', [('        load(j, d, m, n->sz, n->sgn, n->to64); def(', '        if (n->imm == 16) m.d += 8;\n        load(j, d, m, n->sz, n->sgn, n->to64); def(')], (M, S), 'CR'),
    # the marks made in the functions themselves (RECOMP_OCC_INL=2; without it: no effect)
    ('in line: the mark of the block before', [('b4(j, R1_BT); b1(j, 1);', 'b4(j, R1_BT - 1); b1(j, 1);')], (M,), 'SR'),
    ('in line: bits 9 to 36', [('sh_ri(j, SHR, R11, 35, 1);', 'sh_ri(j, SHR, R11, 36, 1);')], (M,), 'SR'),
    ('in line: a changed value stored without its mark', [('b1(j, 0x74); b1(j, 0); u32 at', 'b1(j, 0x75); b1(j, 0); u32 at')], (M,), 'SR'),
    ('in line: only four bytes of eight compared', [('else rm_m(j, sz == 1 ? 0x66 : 0, sz == 3, 0x39, s, m, 0);', 'else rm_m(j, sz == 1 ? 0x66 : 0, 0, 0x39, s, m, 0);')], (M,), 'SR'),
    ('in line: the mark of 256 bytes further on', [('else store(j, m, s, sz);\n    lea(j', 'else store(j, m, s, sz);\n    if (n->imm == 16) m.d += 256;\n    lea(j')], (M,), 'CSR'),
    ('in line: another register\'s value', [('else if (here && j->s.h[g] >= 0) s_ = use(j, g);', 'else if (here && j->s.h[g] >= 0) s_ = use(j, n->rn);')], (M,), 'CR'),
    ('in line: 16 bytes taken for the same when they are not', [('b1(j, 1);        /* (all sixteen', 'b1(j, 2);        /* (all sixteen')], (M,), 'SR'),
]
CHECK = '#define WRONG(why) do { if'


def choose(d, n):
    """Functions with something of everything the faults are in, small ones first."""
    w = np.frombuffer(d['img'][:d['text']], '<u4').astype('i8')
    rn, some = w >> 5 & 31, []
    store = ((w & 0x3B000000) == 0x39000000) & (w >> 22 & 3 == 0) | ((w & 0x3A400000) == 0x28000000) | ((w & 0x3B200C00) == 0x38000000) & (w >> 22 & 3 == 0)
    pair = (w & 0x3A400000) == 0x28000000
    kinds = [store & (rn == 29), store & (rn == 31), store & (rn < 29), pair & (rn < 29), (w & 0x3FFFFC00) == 0x089FFC00, ((w & 0x3B200C00) == 0x38200800) & (w >> 22 & 3 == 0) & (w >> 13 & 7 != 3),
             (w & 0xFFFFFC1F) == 0xD63F0000, (w & 0xFF20FC00) == 0x1E202800, (w & 0xFF20FC00) == 0x1E200800, (w & 0xFF00001E) == 0x5400000C, store & (w >> 26 & 1 > 0) & (rn < 29),
             ((w & 0x3BC0001F) == 0x3940001F) & (w >> 30 != 3) | ((w & 0xFFC0001F) == 0xF940001F), (w & 0x9F60FC00 == 0x0E20D400) | (w & 0xBFE0FC00 == 0x2E20DC00) | (w & 0xBFC0F400 == 0x0F809000)]
    sums = [np.concatenate([[0], np.cumsum(k)]) for k in kinds] + [None]
    of = {f for f, _lp in d['pads']}
    has = [[bool(s[(a + z) // 4] - s[a // 4]) if s is not None else a in of for a, z, _k in d['funcs']] for s in sums]
    size = np.array([z for _a, z, _k in d['funcs']])
    order = [i for i in np.argsort(size, kind='stable').tolist() if 64 <= size[i] <= 1200]
    each = -(-n // len(has))
    for h in has:
        mine = [i for i in order if h[i] and i not in some]
        some += [mine[int(k)] for k in np.linspace(0, len(mine) - 1, min(each, len(mine)))] + (mine[:6] if h is has[4] else [])   # (ordered stores: more, few runs show them)
    return [d['funcs'][i] for i in sorted(set(some))]


def alone(module, funcs, path):
    """[each function's object, compiled on its own]: to count the functions whose code a fault changes at all."""
    out = []
    for f in funcs:
        module.compile([f], path)
        b = open(path, 'rb').read()
        out.append(b[:4] + b[8:])                              # (without the time)
    return out


def main():
    images, work = os.path.abspath(arg('--images')), os.path.abspath(arg('--work'))
    os.makedirs(work, exist_ok=True)
    os.environ.setdefault('RECOMP_OCC_DIR', work)
    occsweep.ctypes.windll.kernel32.SetPriorityClass(occsweep.ctypes.c_void_p(-1), occsweep.IDLE)
    text, bad = open(occsweep.occ.SOURCE).read(), 0
    pick = {int(x) for x in arg('--faults', '').split(',') if x}
    for name in arg('--modules', 'main,lua2cpp_mario').split(','):
        t0, kind = time.time(), M if name == 'main' else S
        d, lifter = load(images, os.path.join(images, 'work'), name)
        s = Sweep(d, lifter, choose(d, int(arg('--functions', '60'))), work, int(arg('--jobs', '1')))
        s.prepare()
        s.quiet = True
        rounds = int(arg('--rounds', '3'))
        _g, counts, kept = s.run(rounds + 3, rounds, 8, 1)
        good = s.done
        print('%s: %d functions, %d left to clang, %d runs, %d differ, %d of the functions seen whole, %.0f s' % (name, len(s.funcs), len(s.left), counts[0], len(kept), s.clear.sum(), time.time() - t0), flush=True)
        for k in kept[:3]:
            print('   ' + k['line'][:300])
        for k in s.stores[0][:3]:
            print('   %s' % (k,))
        bad += len(kept) + len(s.stores[0])
        s.module.enter = b''
        occsweep.ctypes.memmove(s.module.img, s.words.tobytes(), len(s.words) * 4)
        right = alone(s.module, good, os.path.join(work, 'fault.obj'))
        for n, (what, changes, where, checked) in enumerate(FAULTS):
            if kind not in where or (pick and n not in pick):
                continue
            t = text
            for a, b in changes:
                if t.count(a) != 1:
                    sys.exit('fault %d: "%s" is %d times in occ_opt.c' % (n, a, t.count(a)))
                t = t.replace(a, b)
            path, loose = os.path.join(work, 'fault%d.c' % n), os.path.join(work, 'fault%d_loose.c' % n)
            open(path, 'w').write(t)
            open(loose, 'w').write(t.replace(CHECK, '#define WRONG(why) do { if ((why) != W_DIE) break; if'))
            occsweep.ctypes.memmove(s.module.img, s.words.tobytes(), len(s.words) * 4)
            s.module.source, s.module.enter = path, b''
            done, left, stats = s.module.compile(good, os.path.join(work, 'fault.obj'))
            s.module.source, s.done = loose, good
            changed = [f for f, a, b in zip(good, right, alone(s.module, good, os.path.join(work, 'fault.obj'))) if a != b]
            wrong = s.check_stores(good)[0]
            _g, counts, kept = s.run(rounds, rounds - 1, 8, 1)
            count = {'C': len(left), 'S': len({x[0] for x in wrong}), 'R': len({k['line'].split()[3] for k in kept})}
            ok = all(count[x] for x in checked)
            bad += bool(changed) and not ok
            print('%s %2d %-72s changes %3d: compiler %3d%s  code %3d%s  runs %3d%s   %s' % ('found    ' if ok else 'NOT FOUND' if changed else 'no effect', n, what, len(changed), *(x for c in 'CSR' for x in (count[c], '*' if c in checked else ' ')), stats.get('why', '') if ok else ' '.join('%x' % (s.base + f[0]) for f in changed[:4])), flush=True)
            for p in (path, loose):
                occsweep.occ._dll.pop(p, None)
        s.module.source = None
    print('(functions of the sample whose code the fault changes, and that each check finds; * it has to; no effect: this sample cannot show it)')
    print('ok' if not bad else '%d WRONG' % bad)
    return int(bool(bad))


if __name__ == '__main__':
    sys.exit(main())
