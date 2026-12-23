#!/usr/bin/env python3
"""Planted faults in Arena's own compiler: does its check refuse the function, and does the sweep see it without the check?

    test_occ.py --images DIR --work DIR [--functions 60] [--rounds 3] [--faults a,b,...] [--modules main,lua2cpp_mario]

Each fault is a change of occ_opt.c. With the check at the encoder as it is, functions with the fault in them must be left to
clang (`by the check`); with the check taken out they are compiled, and occsweep.py must see them differ (`by the sweep`: page
marks, memory, registers, flags). CHECKED: the marks' own faults, which the check must find by itself; the others at least one."""
import os
import struct
import sys
import time

import numpy as np

import occsweep
from occsweep import Sweep, arg, load

M, S = 'main', 'script'
# name, [(text, instead)], modules it is in, the check must find it
FAULTS = [
    ('a mark left out: some marked stores written as plain ones', [('    if (!marks(j, n)) {\n        if (!vec) { if', '    if (!marks(j, n) || n->imm == 8) {\n        if (!vec) { if')], (M, S), 1),
    ('main\'s store through x29 taken for one through SP', [('return j->in->spmark || n->rn != 31 || n->op == I_STLR;', 'return j->in->spmark || (n->rn != 31 && n->rn != 29) || n->op == I_STLR;')], (M,), 1),
    ('a script\'s store through SP not marked', [('return j->in->spmark || n->rn != 31', 'return n->rn != 31')], (S,), 1),
    ('the pair\'s second store left out', [('st_out(j, n, m, 0); st_out(j, n, m, 1);', 'st_out(j, n, m, 0);')], (M, S), 1),
    ('the pair\'s second store (and mark) at the first\'s address', [('    if (q) m.d += 1 << sz;\n    if (!marks', '    if (!marks')], (M, S), 1),
    ('a store and its mark a page further on', [('    lea(j, R11, m, 1);\n    char', '    if (n->imm == 16) m.d += 4096;\n    lea(j, R11, m, 1);\n    char')], (M, S), 1),
    ('a store and its mark half as wide', [('n->op == I_STLR ? \'l\' : \'w\', 8 << sz)', 'n->op == I_STLR ? \'l\' : \'w\', 8 << (sz == 3 ? 2 : sz))')], (M, S), 1),
    ('the index not extended', [('ext(j, t, x, n->sk); x = t;', 'mov_rr(j, t, x, 1); x = t;')], (M, S), 0),
    ('an ordered store that compares first', [('n->op == I_STLR ? \'l\' : \'w\'', '\'w\'')], (M,), 1),
    ('another register\'s value stored', [('int g = q ? n->ra : n->rd, sz = n->sz, vec', 'int g = q ? n->rd : n->rd == 3 ? 4 : n->rd, sz = n->sz, vec')], (M, S), 1),
    ('the value a mark routine has just used taken to be there still', [('    loses(j, R10); loses(j, R11); if (wide) wrote_x(j, 5);\n', ''), ('        else mov_rr(j, R10, use(j, g), 1);\n', '        else { mov_rr(j, R10, use(j, g), 1); j->s.k[0] = 0; }\n')], (), 0),
    ('flags lost at a mark', [('        return;\n    }\n    clob(j);\n    if (!vec) {\n', '        return;\n    }\n    if (!vec) {\n')], (M, S), 1),
    ('flags lost at a tail call', [('    pend(j, FLAGS); j->s.fl = FL_SLOT; flags_ok(j, FLAGS);\n', '    j->s.fl = FL_SLOT; flags_ok(j, FLAGS);\n')], (M, S), 1),
    ('a register not written back before a call', [('    vflush(j); clob(j); flush(j, ~0u);\n', '    vflush(j); clob(j); flush(j, ~2u);\n')], (M, S), 1),
    ('a vector register not written back before a call', [('    vflush(j); clob(j); flush(j, ~0u);\n', '    clob(j); flush(j, ~0u);\n')], (M,), 1),
    ('c->fn of the function before', [('mov_ri(j, RAX, in->base + f.start); store(', 'mov_ri(j, RAX, in->base + f.start - 4); store(')], (M, S), 0),
    ('the first landing pad left out', [('        u32 k = pad_from(in, f.start);\n        test_rr', '        u32 k = pad_from(in, f.start) + 1;\n        test_rr')], (M, S), 0),
    ('x86\'s NaN left as it is', [('static void fnan(J *j, int d, int sz) {\n', 'static void fnan(J *j, int d, int sz) {\n    if (j) return;\n')], (M,), 0),
    ('greater taken for greater or equal', [('static const u8 sub[7] = {E_, AE_, S_, O_, A_, GE_, G_};', 'static const u8 sub[7] = {E_, AE_, S_, O_, A_, GE_, GE_};')], (M, S), 0),
    ('an indirect call\'s address in the wrong place', [('    call_sym(j, symbol(j, "occ_target")); loses(j, RAX);\n', '    lea(j, RDX, M(RDX, 4), 1); call_sym(j, symbol(j, "occ_target")); loses(j, RAX);\n')], (M,), 0),
]
FAULTS = [f for f in FAULTS if f[2]]
CHECK = '#define WRONG(why) do { if'


def choose(d, n):
    """Functions with something of everything the faults are in, small ones first."""
    w = np.frombuffer(d['img'][:d['text']], '<u4').astype('i8')
    rn, some = w >> 5 & 31, []
    store = ((w & 0x3B000000) == 0x39000000) & (w >> 22 & 3 == 0) | ((w & 0x3A400000) == 0x28000000) | ((w & 0x3B200C00) == 0x38000000) & (w >> 22 & 3 == 0)
    pair = (w & 0x3A400000) == 0x28000000
    kinds = [store & (rn == 29), store & (rn == 31), store & (rn < 29), pair & (rn < 29), (w & 0x3F808000) == 0x08808000, ((w & 0x3B200C00) == 0x38200800) & (w >> 22 & 3 == 0) & (w >> 13 & 7 != 3),
             (w & 0xFFFFFC1F) == 0xD63F0000, (w & 0xFF20FC00) == 0x1E202800, (w & 0xFF20FC00) == 0x1E200800, (w & 0xFF00001E) == 0x5400000C, store & (w >> 26 & 1 > 0) & (rn < 29)]
    sums = [np.concatenate([[0], np.cumsum(k)]) for k in kinds] + [None]
    of = {f for f, _lp in d['pads']}
    has = [[bool(s[(a + z) // 4] - s[a // 4]) if s is not None else a in of for a, z, _k in d['funcs']] for s in sums]
    size = np.array([z for _a, z, _k in d['funcs']])
    order = [i for i in np.argsort(size, kind='stable').tolist() if 64 <= size[i] <= 1200]
    each = -(-n // len(has))
    for h in has:
        mine = [i for i in order if h[i] and i not in some]
        some += [mine[int(k)] for k in np.linspace(0, len(mine) - 1, min(each, len(mine)))]
    return [d['funcs'][i] for i in sorted(set(some))]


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
        bad += len(kept)
        s.module.enter = b''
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
            s.module.source = path
            done, left, stats = s.module.compile(good, os.path.join(work, 'fault.obj'))
            s.module.source, s.done = loose, good
            _g, counts, kept = s.run(rounds, rounds - 1, 8, 1)
            marks = sum(len({x.split('/')[0].split()[-1] for x in k['line'].split(' marks ')[1:]}) > 1 or len({x.split()[0] for x in k['line'].split(' marks ')[1:]}) > 1 for k in kept)
            ok = left and kept if checked else left or kept
            bad += not ok
            print('%s %2d %-70s by the check: %3d functions%-46s by the sweep: %3d functions, %d runs (%d in the marks)' % (
                'found    ' if ok else 'NOT FOUND', n, what, len(left), ' (%s)' % stats['why'] if left else '', len({k['line'].split()[3] for k in kept}), len(kept), marks), flush=True)
            for p in (path, loose):
                occsweep.occ._dll.pop(p, None)
        s.module.source = None
    print('ok' if not bad else '%d WRONG' % bad)
    return int(bool(bad))


if __name__ == '__main__':
    sys.exit(main())
