"""The players' names in a Ranked set's fight (runtime/hle_fight_names.c), over made-up layouts: what the panels and the tags over the
fighters say, how long names are cut, and that nothing is touched without a set.
  python -B -m unittest tests/test_fight_names.py        (compiler: test_ranked_set.py)"""
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, ROOT  # noqa: E402
from test_ranked_set import build  # noqa: E402

HARNESS = r'''
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef struct { u64 x[32]; } Cpu;
#define GA(a) (a)
#define os_log(...) fprintf(stderr, __VA_ARGS__)
#define P(t, a) ((t *)(uintptr_t)(a))
#define H2G(p) ((u64)(uintptr_t)(p))
#define ld8(a) (*P(u8, a))
#define ld16(a) (*P(u16, a))
#define ld32(a) (*P(u32, a))
#define ld64(a) (*P(u64, a))
#define st8(a, v) (*P(u8, a) = (v))
#define st32(a, v) (*P(u32, a) = (v))
#define st64(a, v) (*P(u64, a) = (v))
#define ldf(a) (*P(float, a))
#define stf(a, v) (*P(float, a) = (v))
enum { RS_NONE, RS_PLAY = 5, RS_OVER = 6 };
typedef struct { u32 id; int phase; char name[33]; } NetSet;
static NetSet set; static const char *me; static int texts;
static int net_set_get(NetSet *s) { *s = set; return 1; }
static const char *net_player_name(void) { return me; }
static void rt_call(Cpu *c, u64 f);
%s
static void rt_call(Cpu *c, u64 f) {
    u64 p = c->x[0];
    if (f == MATERIAL) c->x[0] = p + 0x400;
    if (f != TEXT_SET) return;
    size_t n = 0; const u16 *t = P(u16, c->x[1]);
    while (t[n]) n++;
    memcpy(P(u8, p + 0x500), t, 2 * n + 2); st64(p + 0xd8, p + 0x500); *P(u16, p + 0x112) = (u16)n; texts++;
    c->x[0] = c->x[1] = 0xdead;
}
static u64 pane(const char *name, u64 parent) {
    u64 p = H2G(calloc(1, 0x800));
    strcpy(P(char, p + 0xb0), name); st8(p + 0x58, 1);
    st64(p + 0x28, p + 0x20); st64(p + 0x20, p + 0x20);
    if (parent) { u64 last = parent + 0x20; while (ld64(last + 8) != parent + 0x20) last = ld64(last + 8); st64(last + 8, p + 8); st64(p + 0x10, parent + 0x20); st64(p + 0x18, parent); }
    return p;
}
static u64 part(const char *name, u64 parent) {   /* its own layout's root */
    u64 p = pane(name, parent), layout = H2G(calloc(1, 0x40)), root = pane("RootPane", 0);
    st64(p + 0xe8, layout); st64(layout + 0x18, root);
    return root;
}
static void words(const char *what, u64 text) {
    char s[200] = "";
    if (ld64(text + 0xd8)) WideCharToMultiByte(CP_UTF8, 0, P(wchar_t, ld64(text + 0xd8)), -1, s, sizeof s, NULL, NULL);
    printf("%%s=%%s\n", what, s);
}
static char *utf8(const char *hex) {   /* (the command line would lose letters) */
    char *s = calloc(1, 200);
    for (int i = 0; hex[2 * i] && hex[2 * i + 1]; i++) { unsigned v; sscanf(hex + 2 * i, "%%2x", &v); s[i] = (char)v; }
    return s;
}
int main(int argc, char **argv) {
    u64 hud = pane("RootPane", 0), tags = pane("RootPane", 0), layer = pane("720p", tags), other = pane("RootPane", 0), text[2], name[2], back[2], line[2], num[2], arrow[2];
    pane("time", hud);
    for (int i = 0; i < 2; i++) {
        char n[20];
        sprintf(n, "p%%d", i + 1);
        u64 r = part(n, hud); text[i] = pane("set_txt_00", r); pane("set_info_alpha", r);
        part(n, other);                                   /* another layout with a p1 and a p2 */
        sprintf(n, "set_cursor_p%%d", i + 1);
        r = pane("player", pane("cursor_onoff", part(n, layer)));
        num[i] = pane("set_txt_num", r); back[i] = pane("name_bg", r); name[i] = pane("set_txt_name", r); line[i] = pane("set_pic_fp", r);
        arrow[i] = pane("cursor", ld64(r + 0x18));
        st64(back[i] + 0xe8, 0x0008000800080008ull);
        st32(arrow[i] + 0x40c, i ? 0xFFFF4106u : 0xFF0808FCu);
    }
    (void)argc;
    me = utf8(argv[1]); set.id = (u32)atoi(argv[2]); set.phase = atoi(argv[3]); strncpy(set.name, utf8(argv[4]), 32);
    Cpu c = {0}; c.x[0] = hud; c.x[3] = 7;
    for (int f = 0; f < 3; f++) { fight_names_frame(&c, hud); fight_names_frame(&c, tags); fight_names_frame(&c, other); }
    words("panel1", text[0]); words("panel2", text[1]); words("tag1", name[0]); words("tag2", name[1]);
    printf("texts=%%d kept=%%d\n", texts, c.x[0] == hud && c.x[3] == 7);
    printf("back=%%g %%g alpha=%%d frame=%%d num=%%d\n", *P(float, back[1] + 0x50), *P(float, back[1] + 0x54), ld8(back[1] + 0x59), ld64(back[1] + 0xe8) != 0, ld8(num[1] + 0x58) & 1);
    printf("squeezed=%%g %%g\n", *P(float, name[1] + 0x48), *P(float, name[1] + 0x50));
    printf("letters=%%x %%x arrow=%%x line=%%d\n", ld32(name[0] + 0x40c), ld32(name[1] + 0x40c), ld32(arrow[1] + 0x40c), ld8(line[1] + 0x59));
    set.phase = RS_OVER; strcpy(set.name, ""); texts = 0;       /* the other left: this fight keeps its names */
    st64(name[1] + 0xd8, 0); fight_names_frame(&c, tags);
    words("over", name[1]);
    set.id = 0; st64(name[1] + 0xd8, 0); fight_names_frame(&c, tags);
    words("none", name[1]);
    return 0;
}
'''


@unittest.skipUnless(HAVE, 'Windows, with clang')
class FightNames(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.tmp.cleanup)
        code = re.sub(r'^#include .*$', '', (ROOT / 'runtime/hle_fight_names.c').read_text(encoding='utf-8'), flags=re.M)
        cls.exe = build(cls.tmp.name, 'names', HARNESS % code)

    def run_it(self, me='Alpha', them='Rival', set_id=3, phase=5):
        r = subprocess.run([self.exe, me.encode().hex(), str(set_id), str(phase), them.encode().hex()], capture_output=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        lines = r.stdout.decode('utf-8').splitlines()
        return dict(line.split('=', 1) for line in lines), r.stderr.decode('utf-8', 'replace')

    def test_both_names(self):
        got, log = self.run_it()
        self.assertEqual([got[k] for k in ('panel1', 'panel2', 'tag1', 'tag2')], ['Alpha', 'Rival', 'Alpha', 'Rival'])
        self.assertEqual(got['texts'], '4 kept=1')            # each set once, the caller's registers kept
        self.assertEqual(log.splitlines(), ['[names] Alpha and Rival', '[names] on the panels', '[names] over the fighters'])

    def test_the_tag(self):
        """The game's see-through box as wide as the name, its own number away, white letters; the arrow and the rest untouched."""
        got, _ = self.run_it()
        wide, rest = got['back'].split(' ', 1)
        self.assertEqual(int(wide), 2 * round(27 * (.734 + .320 + .570 + .609 + .320) / 2) + 30)
        self.assertEqual(rest, '38 alpha=160 frame=1 num=0')
        self.assertEqual(got['letters'], 'ffffffff ffffffff arrow=ffff4106 line=0')

    def test_ten_characters(self):
        """As the game's own names: ten stay whole, of more the tenth is the dots; the same on the panel and over the head."""
        for name, seen in (('Bowser Mai', 'Bowser Mai'), ('Bowser Main', 'Bowser Ma…'), ('The Legendary Blue Blur 99', 'The Legen…'),
                           ('Mega Man 3 Fan', 'Mega Man…'), ('漢字漢字漢字漢字漢字', '漢字漢字漢字漢字漢字'), ('漢字漢字漢字漢字漢字漢', '漢字漢字漢字漢字漢…'),
                           ('\U0001F600' * 8, '\U0001F600' * 8)):
            got, _ = self.run_it(them=name)
            self.assertEqual((got['panel2'], got['tag2']), (seen, seen))

    def test_wide_names_are_squeezed(self):
        """The box is never wider than 200, near the game's own 180."""
        self.assertEqual(self.run_it()[0]['squeezed'].split()[0], '1')
        for name in ('The Legendary Blue Blur 99', 'WWWWWWWWWW', '漢字漢字漢字漢字漢字'):
            got, _ = self.run_it(them=name)
            box, (squeezed, room) = float(got['back'].split()[0]), map(float, got['squeezed'].split())
            self.assertEqual(box, 200)
            self.assertTrue(.6 < squeezed < 1, squeezed)
            self.assertAlmostEqual(squeezed * room, box, places=1)

    def test_no_name(self):
        got, _ = self.run_it('', '')
        self.assertEqual((got['tag1'], got['tag2']), ('You', 'Opponent'))

    def test_over_and_none(self):
        got, _ = self.run_it()
        self.assertEqual((got['over'], got['none']), ('Rival', ''))

    def test_no_set(self):
        for kw in ({'set_id': 0}, {'phase': 2}):
            got, log = self.run_it(**kw)
            self.assertEqual((got['panel1'], got['tag2'], got['texts'], log), ('', '', '0 kept=1', ''))


if __name__ == '__main__':
    unittest.main()
