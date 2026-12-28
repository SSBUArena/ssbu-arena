"""tools/lifter/tu_prepare_neon_test.py (test 0.2.94-test2): the NEON generator's rules reach the game's units only.

    python tu_prepare_neon_test.py

No compiler needed. A generated file with one hot function holding a vector bit op (a statement neongen.py rewrites) and one
cold function (so tu_prepare writes an optimised part) is prepared twice with the rules on:
  - neon=True (the game's units): the hot function is rewritten (neon_vec.h helpers: NVK_*);
  - neon=False (the script modules: build_opt.compile_unity / run_clang_nro): the optimised part holds the hot function exactly
    as generated, as in 0.2.92. Before test2 the modules got the rewrite without -DRECOMP_NEON_VEC: a clean build failed
    (`nv_u4` undefined; with the define added by hand, rt_rsqrte_tab / rt_recpe_tab unresolved in lua2cpp_common.dll).
Also: game_code.neon_parts for Linux is Windows', for macOS 'vec' alone.
Exit code 0 = passed.
"""
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import game_code   # noqa: E402
import tu_prepare  # noqa: E402

HOT = ['void f_7100000010(Ctx *c) {',
       'L_1: { V128 t; t.d[1] = 0; { uint64_t a = c->v[1].d[0], b = c->v[2].d[0]; t.d[0] = a ^ b; } '
       '{ uint64_t a = c->v[1].d[1], b = c->v[2].d[1]; t.d[1] = a ^ b; }  c->v[3] = t; }',
       '}']
COLD = ['void f_7100000020(Ctx *c) {', '  c->x[0] = 1;', '}']


def opt_part(src, out, neon):
    parts = tu_prepare.prepare(src, out, 0, lambda n: n == 'f_7100000020', False, {}, neon=neon)
    kinds = dict((k, p) for p, k in parts)
    assert 'big' in kinds and kinds['opt'] != src, parts
    with open(kinds['opt'], encoding='utf-8') as f:
        return f.read()


def main():
    bad = 0
    saved = tu_prepare.neongen.ON_CONST, tu_prepare.neongen.ON_BITS
    tu_prepare.neongen.ON_CONST = tu_prepare.neongen.ON_BITS = True
    try:
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, 'c_0000.c')
            with open(src, 'w', newline='\n') as f:
                f.write('\n'.join(['#include "runtime.h"', tu_prepare.INCLUDE] + HOT + COLD) + '\n')
            game = opt_part(src, os.path.join(d, 'game_tu'), True)
            nro = opt_part(src, os.path.join(d, 'nro_tu'), False)
            if 'NVK_' not in game:
                print('FAIL: neon=True did not rewrite the hot function (test case no longer a rewrite?)')
                bad += 1
            if 'NVK_' in nro or '\n'.join(HOT) not in nro:
                print('FAIL: neon=False changed the hot function (the script modules would need neon_vec.h)')
                bad += 1
            if 'f_7100000020' in nro.split('\n', 2)[2] and 'c->x[0] = 1;' in nro:
                print('FAIL: the cold function stayed in the optimised part')
                bad += 1
    finally:
        tu_prepare.neongen.ON_CONST, tu_prepare.neongen.ON_BITS = saved
    for t, want in (('linux', game_code.neon_parts({})), ('macos', ['vec'])):
        if game_code.neon_parts({'RECOMP_TARGET': t}) != want or game_code.neon_parts({'RECOMP_TARGET': t, 'RECOMP_NEON_VEC': '0'}):
            print('FAIL: neon_parts for %s' % t)
            bad += 1
    if 'vec' not in game_code.neon_parts({}):
        print('FAIL: neon_parts off by default on Windows')
        bad += 1
    print('tu_prepare_neon_test: %s' % ('passed' if not bad else '%d failure(s)' % bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
