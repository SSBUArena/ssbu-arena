"""The game's online penalty is off (runtime/online_penalty.c): its three functions are hooked at every supported game update,
SSBU_NET_PENALTY=game hooks nothing. Read from the sources (no game needed); with the game's main.elf files at hand it also
checks the code at both builds' addresses by OpenSmash's 16-word signatures (OpenSmash f2762c4: the ban check 48d077dac9b83857,
the ban's end bceb56e125fe8cf1), which hash the code without storing it.

    python tests/test_online_penalty.py [<13.0.4 main.elf> [<13.0.5 main.elf>]]

Without the files (or with a missing one) those checks are skipped and said so. tests/test_online_penalty.c tests the logic of
runtime/online_penalty.h. Exit 0 = all passed."""
import hashlib
import os
import re
import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ELF4 = ROOT / 'build' / 'binaries' / '13.0.4' / 'main.elf'
ELF5 = ROOT / 'build' / 'binaries' / '13.0.5' / 'main.elf'
# 13.0.4 -> (13.0.5, OpenSmash's signature or None): the record writer, the ban check, the ban's end
FUNCS = {0x1705310: (0x1705170, None), 0x1705d80: (0x1705be0, '48d077dac9b83857'), 0x1705f00: (0x1705d60, 'bceb56e125fe8cf1')}


def src(*p):
    return (ROOT.joinpath(*p)).read_text(encoding='utf-8')


def table(name):
    s = src('runtime', 'hostrt.c')
    t = s[s.index(name + '[][2] = {'):]
    t = t[:t.index('};')]
    return {int(a, 16): int(b, 16) for a, b in re.findall(r'\{0x([0-9a-f]+),\s*0x([0-9a-f]+)\}', t)}


def body(text, head):
    start = text.index(head)
    return text[start:text.index('\n}\n', start) + 3]


def signature(code, off, n=16):
    """OpenSmash's tools/recomp.py signature(): n words, the bits that depend on where code and data lie masked, sha256"""
    out, pages = [], set()
    for i in range(n):
        w, = struct.unpack_from('<I', code, off + 4 * i)
        mask = 0xFFFFFFFF
        if w & 0x7C000000 == 0x14000000:
            mask = 0xFC000000
        elif w & 0xFF000010 == 0x54000000 or w & 0x7E000000 == 0x34000000 or w & 0x3B000000 == 0x18000000:
            mask = 0xFF00001F
        elif w & 0x7E000000 == 0x36000000:
            mask = 0xFFF8001F
        elif w & 0x1F000000 == 0x10000000:
            mask = 0x9F00001F
            if w >> 31:
                pages.add(w & 31)
        elif (w >> 5) & 31 in pages and (w & 0x7F800000 == 0x11000000 or w & 0x3B000000 == 0x39000000):
            mask = 0xFFC003FF
        out.append(''.join('%x' % (w >> s & 15) if mask >> s & 15 == 15 else '.' for s in range(28, -4, -4)))
    return hashlib.sha256(' '.join(out).encode('ascii')).hexdigest()[:16]


def code_of(path):
    d = open(path, 'rb').read()
    phoff, = struct.unpack_from('<Q', d, 0x20)
    phnum, = struct.unpack_from('<H', d, 0x38)
    for i in range(phnum):
        typ, _fl, off, va, _pa, fsz = struct.unpack_from('<IIQQQQ', d, phoff + 56 * i)
        if typ == 1 and va == 0:
            return d[off:off + fsz]
    raise ValueError('no code segment')


class OnlinePenaltyOff(unittest.TestCase):
    def test_tables(self):
        t5, t2 = table('g_code_13_0_5'), table('g_code_13_0_2')
        sigs = src('runtime', 'ga_sig_13_0_4.inc')
        for a, (a5, _) in FUNCS.items():
            self.assertEqual(t5.get(a), a5, '13.0.5 counterpart of 0x71%08x' % a)
            self.assertEqual(t2.get(a), a, '13.0.2 entry of 0x71%08x (delta 0 below 0x17f4ac0; checked at run time)' % a)
            self.assertIn('{0x%07x, ' % a, sigs, 'fingerprint of 0x71%08x (ga_code_check needs it)' % a)

    def test_hooks_through_ga(self):
        c = src('runtime', 'online_penalty.c')
        init = body(c, 'void online_penalty_init(void) {')
        for a in FUNCS:
            self.assertIn('ga_code_check(GA(0x71%08xull))' % a, init)
        self.assertIn('hook_install(GA(0x7101705d80ull), pen_check_hook', init)
        self.assertIn('hook_install(GA(0x7101705f00ull), pen_end_hook', init)
        self.assertIn('hook_install(GA(0x7101705310ull), pen_add_hook', init)
        self.assertIn('GA(0x71052c3c58ull)', c, 'the online manager (data: one page later on 13.0.5)')
        self.assertNotRegex(re.sub(r'/\*.*?\*/', '', c, flags=re.S), r'(?<!GA\()0x71[0-9a-f]{8}ull', 'every game address through GA()')

    def test_off_unless_game(self):
        init = body(src('runtime', 'online_penalty.c'), 'void online_penalty_init(void) {')
        self.assertIn('if (pen_mode_game(mode)) {', init)
        game = init[init.index('if (pen_mode_game(mode)) {'):init.index('} else {')]
        self.assertNotIn('hook_install', game, 'SSBU_NET_PENALTY=game: nothing hooked, the game as it is')
        self.assertIn('return env && !strcmp(env, "game");', src('runtime', 'online_penalty.h'))

    def test_answers(self):
        c = src('runtime', 'online_penalty.c')
        chk = body(c, 'static void pen_check_hook(Ctx *c, void *user) {')
        self.assertTrue(chk.rstrip().endswith('c->x[0] = 0;\n}'), 'the ban check: not banned')
        self.assertIn('pen_drop(p, "the game\'s ban check");', chk)
        self.assertNotIn('g_pen_check_orig(c)', chk, 'the game\'s check is not run')
        self.assertIn('static void pen_end_hook(Ctx *c, void *user) { (void)user; c->x[0] = 0; }', c)
        add = body(c, 'static void pen_add_hook(Ctx *c, void *user) {')
        self.assertLess(add.index('g_pen_add_orig(c);'), add.index('pen_drop(p, "a new record");'), 'the writer runs, then the list is emptied')
        self.assertIn('uint64_t p = c->x[0];', add)
        self.assertIn('the online ban is off, no ban', c)

    def test_wired(self):
        self.assertIn('{ void online_penalty_init(void); online_penalty_init(); }', src('runtime', 'boot.c'))
        self.assertIn("'online_penalty.c'", src('tools', 'lifter', 'build.py'))
        self.assertIn('SSBU_NET_PENALTY', src('docs', 'ONLINE.md'))

    def test_code_on_dumps(self):
        elf4 = Path(os.environ.get('PEN_ELF4') or ELF4)
        elf5 = Path(os.environ.get('PEN_ELF5') or ELF5)
        done = 0
        for path, build in ((elf4, '13.0.4'), (elf5, '13.0.5')):
            if not path.is_file():
                print('skipped: no %s main.elf at %s' % (build, path))
                continue
            code = code_of(path)
            self.assertEqual(len(code), 0x39c7e90 if build == '13.0.4' else 0x39c8440, '%s is not %s' % (path, build))
            for a, (a5, sig) in FUNCS.items():
                at = a if build == '13.0.4' else a5
                if sig:
                    self.assertEqual(signature(code, at), sig, '%s main+0x%x' % (build, at))
            done += 1
        if done == 2:
            c4, c5 = code_of(elf4), code_of(elf5)
            for a, (a5, _) in FUNCS.items():
                self.assertEqual(signature(c4, a, 32), signature(c5, a5, 32), 'the writer and both checks: the same code at both')


if __name__ == '__main__':
    if len(sys.argv) > 1:
        os.environ['PEN_ELF4'] = sys.argv[1]
    if len(sys.argv) > 2:
        os.environ['PEN_ELF5'] = sys.argv[2]
    unittest.main(argv=sys.argv[:1])
