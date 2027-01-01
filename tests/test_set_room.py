"""The quiet stage a Ranked search waits in (runtime/hle_set_room.c), with a made-up game: no items, one CPU of three, which doesn't
think, and the room's plates taken out of its layout (hle_set_layout.c). Any other mode, a fight, and no sets are left as they are.
  python -B -m unittest tests/test_set_room.py        (compiler: test_ranked_set.py)"""
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, ROOT  # noqa: E402
from test_ranked_set import build  # noqa: E402

SOURCE = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t u64; typedef uint32_t u32; typedef uint16_t u16; typedef uint8_t u8; typedef int32_t i32;
typedef struct { u64 x[32]; } Cpu;
#define CPU_SP(c) ((c)->x[31])
#define GA(a) (a)
#define os_log(...) fprintf(stderr, __VA_ARGS__)
#define HLE_WRAP(a) void f_##a##_orig(Cpu *c); void hle_wrap_##a(Cpu *c)
#define CP_UTF8 65001
/* the match's block at its own place, everything else (the layout, its file) at this program's */
#define BLOCK 0x71052c4000ull
static u8 mem[0x4000];
#define BLACK 0x710532e7c8ull   /* the black between two scenes: what is there, and the two after it */
static u64 fades, fade[2]; static u8 fader[0x70];
static void *place(u64 a) { if (a - BLOCK < sizeof mem - 8) return mem + (a - BLOCK); if (a == BLACK) return &fades; if (a >> 32 == 0x71) abort(); return (void *)(uintptr_t)a; }
#define P(T, a) ((T *)place(a))
#define H2G(p) ((u64)(uintptr_t)(p))
static u64 ld64(u64 a) { u64 v; memcpy(&v, place(a), 8); return v; }
static u32 ld32(u64 a) { u32 v; memcpy(&v, place(a), 4); return v; }
static u8 ld8(u64 a) { return *(u8 *)place(a); }
static void st64(u64 a, u64 v) { memcpy(place(a), &v, 8); }
static void st32(u64 a, u32 v) { memcpy(place(a), &v, 4); }
static void st16(u64 a, u16 v) { memcpy(place(a), &v, 2); }
static void st8(u64 a, u8 v) { *(u8 *)place(a) = v; }
static int MultiByteToWideChar(int a, int b, const char *c, int d, wchar_t *e, int f) { (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; return 0; }
enum { RS_STARTERS = 5, RS_STAGES = 8, SET_LAYOUT_TILES = 8, SET_TILE_AS_IT_IS = 0, SET_TILE_OPEN, SET_TILE_MARKED, SET_TILE_CLOSED };
static int on_, ranked = 1;
int net_sets_on(void) { return on_; }
static int ends;
void set_search_on(int on) { if (!on) ends++; }
int os_sets_hooked(void) { return on_; }
int set_quickplay(Cpu *c) { (void)c; return ranked; }
static u64 set_bottom_file(u64 f) { (void)f; return 0; }
static void set_bottom_built(u64 l, u64 f) { (void)l; (void)f; }
static int kept;   /* (hle_set_keep.c hears of Ranked's waiting stage alone) */
void set_keep_take(int first) { if (!first || !on_ || !ranked) abort(); kept++; }
static float ldf(u64 a) { u32 v = ld32(a); float f; memcpy(&f, &v, 4); return f; }
static void stf(u64 a, float f) { u32 v; memcpy(&v, &f, 4); st32(a, v); }
static int set_page_second(void) { return 0; }
static int set_board_state(void) { return 0; }
int set_room_quiet(void);
int set_room_black(void);
static void rt_call(Cpu *c, u64 a);
%s
static u8 file[0x10000];
static u8 menu[0x450];   /* the room's, and what leads to it */
static u64 made[0x11], stage[0x27], scene[0xb];
static int said, no_menu;
static void rt_call(Cpu *c, u64 a) {
    if (a == 0x7103779b70ull) { said = c->x[0] == H2G(menu + 0x270) && !strcmp((const char *)(uintptr_t)c->x[1], "mel_mockbattle_cp_stop"); return; }
    abort();
}
void f_7101b2a1f0_orig(Cpu *c) { (void)c; }
void f_7100049ee0_orig(Cpu *c) {   /* the layout's build: each pane it is given: its name, whether it is shown, its scale */
    const u8 *f = P(u8, c->x[3]);
    printf("%%s", f == file ? "own" : "ours");
    for (u32 i = 0, o = f[6]; i < f[0x10]; i++) {
        float s; u32 size; memcpy(&size, f + o + 4, 4); memcpy(&s, f + o + 0x44, 4);
        if (!memcmp(f + o, "pan1", 4)) printf(" %%s:%%d:%%g", (const char *)f + o + 0xc, f[o + 8] & 1, s);
        o += size;
    }
    printf("\n");
}
static int mode = 13, thought;
void f_7101790100_orig(Cpu *c) {   /* as the game does it: this player, and three CPUs */
    (void)c;
    memset(mem, 0, sizeof mem);
    st8(MELEE, (u8)mode); st32(ITEMS, 2);
    for (int i = 0; i < 8; i++) { st64(RECORD(i), NO_FIGHTER); st16(RECORD(i) + 8, 0xff); st8(RECORD(i) + 0xa, 2); st8(RECORD(i) + 0xb, 0x77); }
    st64(RECORD(0), 0xC1002B0EF9D43E1Bull); st16(RECORD(0) + 8, 5); st8(RECORD(0) + 0xa, 0);
    for (int i = 4; i < 7; i++) { st64(RECORD(i), 0xC1002B0EF9D43E1Bull); st16(RECORD(i) + 8, 5); st8(RECORD(i) + 0xa, 1); }
}
void f_71006b7ae0_orig(Cpu *c) { (void)c; thought++; }
void f_71013cdd00_orig(Cpu *c) {
    (void)c; said = 0; st32(H2G(menu + 0x428), 7);
    made[0x80 / 8] = H2G(menu); stage[0x130 / 8] = no_menu ? 0 : H2G(made);
    c->x[0] = 0;   /* (it is not kept) */
}
static u64 asked[2];
void f_71037a3ea0_orig(Cpu *c) { asked[0] = c->x[0]; asked[1] = c->x[1]; c->x[0] = 0x7e47; }
static int text_of(const char *label) {   /* how many searches end; -1: the game's own answer isn't given */
    Cpu c = {{5, H2G(label)}};
    int was = ends;
    asked[0] = asked[1] = 0;
    hle_wrap_71037a3ea0(&c);
    if (c.x[0] == 0x7e47) return asked[0] == 5 && asked[1] == H2G(label) ? ends - was : -1;
    static const u16 ranked_[] = {'R', 'a', 'n', 'k', 'e', 'd', 0};
    return !asked[1] && !memcmp(P(const u16, c.x[0]), ranked_, sizeof ranked_) ? 10 + ends - was : -1;   /* (10 more: it says "Ranked") */
}
static int chosen;
void f_7101bc83a0_orig(Cpu *c) { (void)c; chosen++; }
int main(int argc, char **argv) {
    /* sets, then: s a search's waiting stage is set up, t a CPU's thinking (says 1 when it did), r the records, l the layout is
     * built, n and m a choice of the CPUs' number and movement (says 1 when it is taken), f a fight is set up, b says whether the game is black, B it goes to black, w it comes back, p the menu is made (says how the CPUs behave, and whether that is said), P without one, a and z a choice of "attack" and "stop", c texts are asked for: the title of Quickplay's fighter select, its panel's, another, none (says how many searches each ends), u no Quickplay, k Quickplay, o the stage page is on, and x off; then the layout's file */
    on_ = atoi(argv[1]);
    if (argc > 3) { FILE *f = fopen(argv[3], "rb"); if (!f || !fread(file, 1, sizeof file, f)) abort(); fclose(f); }
    for (const char *p = argv[2]; *p; p++) {
        Cpu c; memset(&c, 0, sizeof c);
        if (*p == 's') hle_wrap_7101790100(&c);
        else if (*p == 't') { int was = thought; hle_wrap_71006b7ae0(&c); printf("%%d\n", thought - was); }
        else if (*p == 'n' || *p == 'm') { u32 which = *p == 'm', value = 3; int was = chosen; c.x[1] = H2G(&which); c.x[2] = H2G(&value); hle_wrap_7101bc83a0(&c); printf("%%d\n", chosen - was); }
        else if (*p == 'p' || *p == 'P') { no_menu = *p == 'P'; scene[0x50 / 8] = H2G(stage); c.x[0] = H2G(scene); hle_wrap_71013cdd00(&c); printf("%%u %%d\n", ld32(H2G(menu + 0x428)), said); }
        else if (*p == 'a' || *p == 'z') { u32 which = 1, value = *p == 'z'; c.x[1] = H2G(&which); c.x[2] = H2G(&value); hle_wrap_7101bc83a0(&c); }
        else if (*p == 'r') { printf("items %%u", ld32(ITEMS)); for (int i = 0; i < 8; i++) printf(" %%u%%s", ld8(RECORD(i) + 0xa), ld64(RECORD(i)) == NO_FIGHTER && ld32(RECORD(i) + 8) == 0x770200ff ? "-" : ""); printf("\n"); }
        else if (*p == 'l') { c.x[0] = H2G(mem); c.x[3] = H2G(file); hle_wrap_7100049ee0(&c); }
        else if (*p == 'f') st8(MELEE, 14);
        else if (*p == 'b') printf("%%d\n", set_room_black());
        else if (*p == 'B' || *p == 'w') { fades = H2G(fade); fade[1] = H2G(fader); fader[0x69] = *p == 'B'; }
        else if (*p == 'c') printf("%%d %%d %%d %%d %%d\n", text_of("mel_chara_select_anyone_single"), text_of("mnu_anyone_title"), text_of("mel_chara_select_online_room"), text_of(""), text_of(NULL));
        else if (*p == 'u') ranked = 0;
        else if (*p == 'k') ranked = 1;
        else if (*p == 'o') set_layout_on(1);
        else if (*p == 'x') set_layout_on(0);
        else abort();
    }
    return 0;
}
'''

PANES = ('RootPane', 'players', 'trans_players', 'info_progress', 'info_timer', 'info_shoot', 'option_menu')


def layout(name):
    """A made-up layout's file: its name, and the room's panes, all shown, at scale 1."""
    body = name.encode() + b'\0'
    parts = [struct.pack('<4sI', b'lyt1', 0x1c + len(body) + -len(body) % 4) + bytes(0x14) + body + bytes(-len(body) % 4)]
    for pane in PANES:
        parts.append(struct.pack('<4sI4B', b'pan1', 0x54, 1, 0, 255, 0) + pane.encode().ljust(0x20, b'\0') + struct.pack('<3f3f2f2f', 0, 0, 0, 0, 0, 0, 1, 1, 30, 40))
    data = b''.join(parts)
    return struct.pack('<4sHHIIHH', b'FLYT', 0xFEFF, 0x14, 0x08000000, 0x14 + len(data), len(parts), 0) + data


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Room(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        code = ''.join((ROOT / 'runtime' / name).read_text(encoding='utf-8') for name in ('hle_set_layout.c', 'hle_set_room.c'))
        cls.exe = build(cls.tmp.name, 'room', SOURCE % re.sub(r'^#include .*$', '', code, flags=re.M))
        for name in ('info_waiting', 'info_melee'):
            Path(cls.tmp.name, name).write_bytes(layout(name))

    def says(self, steps, on=1, name='info_waiting'):
        r = subprocess.run([self.exe, str(on), steps, str(Path(self.tmp.name, name))], capture_output=True, text=True, check=True)
        return r.stdout.splitlines()

    ALL = ['items 2 0 2- 2- 2- 1 1 1 2-']

    def test_no_items_and_one_cpu(self):
        self.assertEqual(self.says('sr'), ['items 0 0 2- 2- 2- 1 2- 2- 2-'])

    def test_no_sets_and_another_mode_are_the_games_own(self):
        self.assertEqual(self.says('sr', on=0), self.ALL)
        self.assertEqual(self.says('usr'), self.ALL)
        self.assertEqual(self.says('susr'), self.ALL)         # (a search, then another mode's)

    def test_the_cpu_stands_still_there_alone(self):
        self.assertEqual(self.says('tst'), ['1', '0'])
        self.assertEqual(self.says('sft'), ['1'])             # (a fight)
        self.assertEqual(self.says('sust'), ['1'])
        self.assertEqual(self.says('st', on=0), ['1'])

    def test_no_more_cpus_from_the_menu(self):
        self.assertEqual(self.says('nmsnm'), ['1', '1', '0', '1'])
        for steps, on in (('usn', 1), ('susn', 1), ('sfn', 1), ('sn', 0)):
            with self.subTest(steps=steps, on=on):
                self.assertEqual(self.says(steps, on), ['1'])

    def test_the_black(self):
        self.assertEqual(self.says('bwbBbwb'), ['0', '0', '1', '0'])
        self.assertEqual(self.says('Bb', on=0), ['0'])

    def test_a_search_given_up_ends_at_the_fighter_select(self):
        self.assertEqual(self.says('sc'), ['11 11 0 0 0'])  # (both say "Ranked")
        self.assertEqual(self.says('sc', on=0), ['0 0 0 0 0'])  # (no sets: the game's text, and nothing more)

    def test_the_menu_says_that_it_stands_still(self):
        self.assertEqual(self.says('sp'), ['1 1'])
        self.assertEqual(self.says('sP'), ['7 0'])             # (no menu where it is looked for)
        for steps, on in (('sp', 0), ('usp', 1), ('susp', 1), ('sfp', 1)):
            with self.subTest(steps=steps, on=on):
                self.assertEqual(self.says(steps, on), ['7 0'])

    def test_the_player_may_have_it_attack(self):
        self.assertEqual(self.says('sptatztat'), ['1 1', '0', '1', '0', '1'])
        self.assertEqual(self.says('satst'), ['1', '0'])       # (the next search begins as the first did)

    def test_the_plates(self):
        shown = ' '.join(f'{p}:1:1' for p in PANES)
        gone = ' '.join(f'{p}:{0 if p in ("players", "info_progress", "info_timer", "info_shoot") else 1}:'
                        f'{0 if p in ("players", "info_progress", "info_timer", "info_shoot") else 1}' for p in PANES)
        self.assertEqual(self.says('sl'), ['ours ' + gone])
        self.assertEqual(self.says('sl', name='info_melee'), ['own ' + shown])
        for steps, on in (('sl', 0), ('usl', 1), ('susl', 1), ('sfl', 1), ('ol', 1), ('sfol', 1)):
            with self.subTest(steps=steps, on=on):
                self.assertEqual(self.says(steps, on), ['own ' + shown])
        self.assertEqual(self.says('soxl'), ['ours ' + gone])  # (the stage page came and went)


if __name__ == '__main__':
    unittest.main()
