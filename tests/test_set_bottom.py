"""The Ranked fighter select's bottom: the card's layout and its pictures (runtime/hle_set_bottom.c, built with a made-up game), and how a
picture is packed for the game's memory (runtime/bc7_tile.h: every block is decoded again here). Every other mode, a lobby without sets, a
fight, and files that are not as they are known: the game's own, byte for byte. What is drawn is in tests/set_page_test.py (bottom_*).
SSBU_TEST_SELECT_LAYOUT=<the select's own layout.arc, out of the player's data.arc> turns on the test with the player's own file.
  python -B -m unittest tests/test_set_bottom.py        (compiler: test_ranked_set.py)"""
import os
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

TILE, WIDE, HIGH = 294912, 568, 376
NAME = 'chara_select_base_lct_panel_window_color_m_%s^u'
PLAYERS = ('1p', '2p', '3p', '4p', 'cp', 'fp')
CARD, TAG, BASE = 'chara_select_base_lct_panel', 'chara_select_base_btn0_12', 'chara_select_base'

HOST = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t u64; typedef uint32_t u32; typedef uint16_t u16; typedef uint8_t u8;
typedef struct { u64 x[32]; } Cpu;
typedef unsigned long long ULONGLONG; typedef size_t SIZE_T;
#define GA(a) (a)
#define HLE_WRAP(a) void f_##a##_orig(Cpu *c); void hle_wrap_##a(Cpu *c)
#define os_log(...) fprintf(stderr, __VA_ARGS__)
static u32 select_mode = 0x07010101u;
static void *place(u64 a) { if (a == 0x71053040f0ull) return &select_mode; if (a >> 32 == 0x71) abort(); return (void *)(uintptr_t)a; }
#define P(T, a) ((T *)place(a))
#define H2G(p) ((u64)(uintptr_t)(p))
static u64 ld64(u64 a) { u64 v; memcpy(&v, place(a), 8); return v; }
static u32 ld32(u64 a) { u32 v; memcpy(&v, place(a), 4); return v; }
static u8 ld8(u64 a) { return *(u8 *)place(a); }
static void st8(u64 a, u8 v) { *(u8 *)place(a) = v; }
static ULONGLONG ms = 1000;
static ULONGLONG GetTickCount64(void) { return ms; }
static void *GetCurrentProcess(void) { return NULL; }
static u8 *low;   /* nothing may be read below it */
static u8 *gone_from, *gone_to;   /* given back: whoever touches it is ended */
static int ReadProcessMemory(void *p, const void *at, void *to, SIZE_T n, SIZE_T *got) {
    const u8 *a = at;
    (void)p;
    if (a < low || (a + n > gone_from && a < gone_to)) return 0;
    memcpy(to, at, n); *got = n; return 1;
}
#ifdef _WIN32
__declspec(dllimport) void *__stdcall VirtualAlloc(void *, size_t, unsigned long, unsigned long);
__declspec(dllimport) int __stdcall VirtualFree(void *, size_t, unsigned long);
static u8 *pages(u8 *at, size_t n) { return VirtualAlloc(at, n, at ? 0x1000 : 0x3000, 4); }
static void no_pages(u8 *at, size_t n) { if (!VirtualFree(at, n, 0x4000)) abort(); }
#else
#include <sys/mman.h>
static u8 *pages(u8 *at, size_t n) {
    if (at) { if (mprotect(at, n, PROT_READ | PROT_WRITE)) abort(); return at; }
    at = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return at == MAP_FAILED ? NULL : at;
}
static void no_pages(u8 *at, size_t n) { if (mprotect(at, n, PROT_NONE)) abort(); }
#endif
void set_bottom_over(void);
%(gpu)s
static int sets = 1, fight, drawn = 1, late, asked;
static u64 marked_at, marked_n; static int marks;   /* (rollback's marks: before each write) */
static void os_wrote(u64 a, u64 n) { marked_at = a; marked_n = n; marks++; if (n != SET_BOTTOM_TILE) abort(); }
static unsigned version = 1;
static SetBottom shown;
static void Sleep(u32 n) { ms += n; if (late && !--late) drawn = 1; }
int net_sets_on(void) { return sets; }
int game_fight_on(void) { return fight; }
void set_bottom_show(const SetBottom *n) { shown = *n; asked++; }
int set_bottom_there(void) { return drawn; }
int set_bottom_take(void *const to[SET_BOTTOM_TILES], unsigned have[SET_BOTTOM_TILES]) {
    int n = 0;
    for (int i = 0; drawn == 1 && i < SET_BOTTOM_TILES; i++) if (have[i] != version) { memset(to[i], (int)(0x40 + i + 16 * version), SET_BOTTOM_TILE); have[i] = version; n++; }
    return n;
}
static u8 light[0x60], place_of[0x60], around_it[0x60];
u64 set_layout_pane(u64 layout, const char *const *names, int n) { (void)layout; (void)names; return H2G(n == 3 ? light : place_of); }   /* (the card: in a pane half a screen down) */
static int gc;
int nnhid_native_gc0(void) { return gc; }
int set_fighter_number_of(u64 chara) { return chara == 0xC100000000000005ull ? 39 : -1; }
%(code)s
void f_7101833020_orig(Cpu *c) { if (c->x[0] != 7 || combined) abort(); }
static u8 *read(const char *name, size_t *n) {   /* (with room before it that must not be read) */
    FILE *f = fopen(name, "rb");
    if (!f) abort();
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); rewind(f);
    u8 *b = pages(NULL, *n + 0x20000);
    if (!b) abort();
    b += 0x10000;
    if (fread(b, 1, *n, f) != *n) abort();
    fclose(f);
    low = b;
    return b;
}
static u64 file_in(const u8 *a, const char *layout) {
    u32 count = a[0x1a] | a[0x1b] << 8, data;
    memcpy(&data, a + 12, 4);
    for (u32 i = 0; i < count; i++) {
        u32 at; memcpy(&at, a + 0x28 + 16 * i, 4);
        const u8 *f = a + data + at;
        if (!memcmp(f, "FLYT", 4) && !strcmp((const char *)f + f[6] + 0x1c, layout)) return H2G(f);
    }
    abort();
}
static void save(const char *folder, const char *name, const void *b, size_t n) {
    char path[600]; snprintf(path, sizeof path, "%%s/%%s", folder, name);
    FILE *f = fopen(path, "wb"); if (!f || fwrite(b, 1, n, f) != n) abort(); fclose(f);
}
/* ARCHIVE FOLDER STEPS: a the archive's pointers are made addresses, c the card is built, t the tag's button, f a frame,
 * F one with another costume, r one with Random, h the hand is on the tag, and off it, w the archive's memory as it is now, u no sets in the lobby,
 * e the select's end, G the archive's memory is given back, R it is there again with something else in it, B with the file read anew,
 * O it is given back and the file read to another place,
 * T with another file whose head is the same, M its memory is as it is now from here on (to be the same at the end),
 * s another mode's select, k Ranked again, z a fight, and over, n not drawn yet (never), l drawn after a while, x it can't be drawn, d the next drawing, p 3 seconds pass */
int main(int argc, char **argv) {
    static u64 view[0x260 / 8], list[4], panel[0x218 / 8];
    size_t n;
    if (argc < 4) return 2;
    if (getenv("NO_SETS")) sets = 0;
    u8 *a = read(argv[1], &n), *file = malloc(n), *was = NULL;
    size_t whole = (n + 0xffff) & ~(size_t)0xffff;
    memcpy(file, a, n);
    view[0x250 / 8] = H2G(list); view[0x258 / 8] = H2G(list + 2); list[1] = H2G(panel);
    panel[0x200 / 8] = 0xC100000000000005ull;
    { u64 up = H2G(around_it); float at[3] = {-469, 194, -540}; memcpy(place_of + 0x18, &up, 8); memcpy(place_of + 0x30, at, 8); memcpy(around_it + 0x34, at + 2, 4); }
    { static u8 other[0x40] = "FLYT"; set_bottom_file(H2G(other)); }   /* (any layout) the first picture is asked for */
    printf("asked %%d\n", asked);
    for (const char *p = argv[3]; *p; p++) {
        if (*p == 'a') {
            for (u8 *b = a; b < a + n - 0x40; b += 16) if (!memcmp(b, "BNTX", 4) && !memcmp(b + 0x20, "NX  ", 4)) {
                #define FIX(x) do { u64 v_; memcpy(&v_, (x), 8); v_ += H2G(b); memcpy((x), &v_, 8); } while (0)
                u32 count = ld32(H2G(b + 0x24)); FIX(b + 0x28);
                for (u32 i = 0; i < count; i++) {
                    u8 *t = P(u8, ld64(H2G(b + 0x28)) + 8 * i); FIX(t);
                    u8 *q = P(u8, ld64(H2G(t))); FIX(q + 0x60); FIX(q + 0x70); FIX(P(u8, ld64(H2G(q + 0x70))));
                }
                break;
            }
        } else if (*p == 'c' || *p == 't') {   /* (the card, within the select's own layout) */
            u64 base = file_in(a, "chara_select_base"), b = *p == 'c' ? set_bottom_file(base) : 0;
            u64 own = file_in(a, *p == 'c' ? "chara_select_base_lct_panel" : "chara_select_base_btn0_12"), f = set_bottom_file(own);
            if (*p == 'c') { if (!b != !f) abort(); if (b) save(argv[2], "base", P(u8, b), ld32(b + 12)); set_bottom_built(H2G(a), base); }
            printf("%%c %%s\n", *p, f ? "ours" : "own");
            if (f) save(argv[2], *p == 'c' ? "card" : "tag", P(u8, f), ld32(f + 12));
        } else if (*p == 'f' || *p == 'F' || *p == 'r') {
            if (*p == 'F') panel[0x210 / 8]++;
            panel[0x200 / 8] = *p == 'r' ? 0xC100000fd5f7fa78ull : 0xC100000000000005ull;
            ms += 17; set_bottom_frame(H2G(view));
            printf("%%d %%d lit %%d pick %%d%%s\n", shown.number, shown.colour, shown.lit, shown.pick, shown.gc ? " gc" : "");
        } else if (*p == 'h') light[0x59] ^= 255;
        else if (*p == 'g') gc ^= 1;
        else if (*p == 'e') { Cpu c = {{7}}; hle_wrap_7101833020(&c); }
        else if (*p == 'G') { no_pages(a, whole); gone_from = a; gone_to = a + whole; }
        else if (*p == 'R' || *p == 'B' || *p == 'T') {
            if (gone_to) { pages(a, whole); gone_from = gone_to = NULL; }
            memcpy(a, file, n);
            if (*p == 'R') memset(a, 0xEE, n);
            if (*p == 'T') for (size_t i = 0; i < n; i++) if (i %% 4096 > 256 && file[i] == file[i - 1]) a[i] = 0xEE;
        } else if (*p == 'O') {
            no_pages(a, whole); gone_from = a; gone_to = a + whole;
            a = low = pages(NULL, whole + 0x20000) + 0x10000;
            memcpy(a, file, n);
        } else if (*p == 'M') { if (!was) was = malloc(n); memcpy(was, a, n); }
        else if (*p == 'w') save(argv[2], "memory", a, n);
        else if (*p == 'u') sets = 0;
        else if (*p == 'z') fight ^= 1;
        else if (*p == 'k') { sets = 1; select_mode = 0x07010101u; }
        else if (*p == 's') select_mode = 0x07070000u;
        else if (*p == 'n') { drawn = 0; late = 0; }
        else if (*p == 'l') { drawn = 0; late = 9; }
        else if (*p == 'x') drawn = -1;
        else if (*p == 'd') version++;
        else if (*p == 'p') ms += 3000;
        else return 2;
    }
    if (marks) printf("marked\n");
    if (was && memcmp(was, a, n)) { fprintf(stderr, "written to\n"); return 3; }
    return 0;
}
'''

# what each layout has that the code is to find; + children, - the end of them
CARD_PANES = ['RootPane', '+', 'panel', '+', 'btn_entry_onoff_l', '+', 'window_color_entry', '+', 'some_entry', '-', 'window_color', '+', 'window_l_color_m', '-',
              'mark_m', 'mask_root', '+', 'art', '-', 'set_btn_chara_hit', 'dash_pos', '-', 'controller', '+', 'set_lct_controller', '-', 'local_entry',
              'window_l_color_l', 'set_btn_panel', 'btn_onoff', '+', 'btn_onoff_fp', '+', 'set_btn_name', 'set_rep_mark_l', 'set_txt_chara_name', '-', '-',
              'window_l_line_l', 'window_l_line_m', 'amiibo_bg', 'gekitui', 'team', 'option_hd', '+', 'set_lct_hd', '-', 'pic_clear', 'subwindow', '+', 'wnd_bg',
              'set_lct_name_select', '-', 'set_window', 'set_part_amiibo_status', 'set_parts_load', '-', '-',
              'group controller_onoff window_color btn_onoff btn_onoff_fp chara_change', 'group other btn_onoff_fp']
TAG_PANES = ['RootPane', '+', 'hit', 'btn_select_grp', '+', 'btn_color_onoff', '+', 'btn_select', '-', 'cp_level', 'disable', 'name', '+', 'set_txt_00', '-', '-', '-']
BASE_PANES = ['RootPane', '+', 'set_panel_1p', 'set_parts_inout_00', '+', 'set_parts_score_0', 'set_parts_score_1', 'set_parts_score_2', '-', 'set_hand_00', '-']
GONE = {'window_color_entry', 'window_color', 'mark_m', 'mask_root', 'dash_pos', 'controller', 'local_entry', 'window_l_color_l', 'set_btn_panel', 'set_rep_mark_l',
        'set_txt_chara_name', 'window_l_line_l', 'window_l_line_m', 'amiibo_bg', 'gekitui', 'team', 'option_hd', 'pic_clear', 'set_part_amiibo_status',
        'set_parts_load'}


def section(kind, body):
    body += bytes(-len(body) % 4)
    return struct.pack('<4sI', kind, 8 + len(body)) + body


def layout(name, panes, textures=(), materials=()):
    out = [section(b'lyt1', bytes(0x14) + name.encode() + b'\0')]
    if textures:
        at, table, text = 4 * len(textures), b'', b''
        for t in textures:
            table += struct.pack('<I', at + len(text))
            text += t.encode() + b'\0'
        out.append(section(b'txl1', struct.pack('<HH', len(textures), 0) + table + text))
        data = [m.encode().ljust(28, b'\0') + struct.pack('<II4s4sHBB', 0x15, 0x800, b'\1\2\3\4', b'\5\6\7\x08', i, 4, 4) + bytes(84 - 48) for i, m in enumerate(materials)]
        first = 12 + 4 * len(data)
        out.append(section(b'mat1', struct.pack('<HH', len(data), 0) + b''.join(struct.pack('<I', first + 84 * i) for i in range(len(data))) + b''.join(data)))
    for p in panes:
        if p.startswith('group '):
            _, own, *inside = p.split()
            out.append(section(b'grp1', own.encode().ljust(34, b'\0') + struct.pack('<H', len(inside)) + b''.join(i.encode().ljust(24, b'\0') for i in inside)))
            continue
        if p in '+-':
            out.append(section(b'pas1' if p == '+' else b'pae1', b''))
            continue
        out.append(section(b'pan1', struct.pack('<4B', 1, 0, 255, 0) + p.encode().ljust(32, b'\0') + struct.pack('<3f3f2f2f', 7, 8, 0, 0, 0, 0, 1, 1, 30, 40)))
        if p == 'mask_root':
            out.append(section(b'usd1', b'note'))
    data = b''.join(out)
    return struct.pack('<4sHHIIHH', b'FLYT', 0xFEFF, 0x14, 0x08000000, 0x14 + len(data), len(out), 0) + data


def textures(names, wide=WIDE):
    head = bytearray(0x40 + 8 * len(names))
    b, at = bytearray(head), []
    for n in names:
        b += bytes(-len(b) % 16)
        at.append(len(b))
        name, levels = len(b) + 0xA0, len(b) + 0xA0 + 64
        info = bytearray(0xA0)
        struct.pack_into('<4s', info, 0, b'BRTI')
        struct.pack_into('<I4xII', info, 0x1C, 0x2006, wide, HIGH)
        struct.pack_into('<I', info, 0x34, 4)
        struct.pack_into('<I', info, 0x50, TILE)
        struct.pack_into('<Q8xQ', info, 0x60, name, levels)
        b += info + (struct.pack('<H', len(n)) + n.encode()).ljust(64, b'\0') + struct.pack('<Q', 0)
    b += bytes(-len(b) % 4096)
    for i, a in enumerate(at):
        struct.pack_into('<Q', b, a + 0xA0 + 64, len(b))
        struct.pack_into('<Q', b, 0x40 + 8 * i, a)
        b += bytes([i + 1]) * TILE
    struct.pack_into('<4s', b, 0, b'BNTX')
    struct.pack_into('<4sIQ', b, 0x20, b'NX  ', len(names), 0x40)
    return bytes(b)


def sarc(files):
    nodes, data = b'', b''
    for i, f in enumerate(files):
        data += bytes(-len(data) % 256)
        nodes += struct.pack('<IIII', i, 0, len(data), len(data) + len(f))
        data += f
    head = 0x20 + len(nodes)
    start = head + -head % 256
    return struct.pack('<4sHHIII', b'SARC', 0x14, 0xFEFF, start + len(data), start, 0x100) + struct.pack('<4sHHI', b'SFAT', 0xC, len(files), 0x65) + nodes + bytes(start - head) + data


def archive(names=None, wide=WIDE, card=CARD_PANES, material='window_l_color_m'):
    names = names or [NAME % p for p in PLAYERS] + ['another^t']
    ground = ['a^u', 'b^s', 'c^s', 'd^s', 'e^u', NAME % '1p', 'f^s']
    return sarc([textures(names, wide), layout(CARD, card, ground, ['one', 'two', 'three', 'four', 'window_l_color_l', material, 'last']),
                 layout(TAG, TAG_PANES), layout(BASE, BASE_PANES)])


def text(b, at):
    return b[at:b.index(b'\0', at)].decode()


def tree(f):
    """A layout's panes, by the names on the way to each: its kind and its section; and its textures and materials."""
    assert f[:4] == b'FLYT' and struct.unpack_from('<I', f, 12)[0] == len(f)
    at, count = struct.unpack_from('<H', f, 6)[0], struct.unpack_from('<H', f, 16)[0]
    panes, order, way, last, names, mats = {}, [], [], '', [], []
    for _ in range(count):
        kind, size = struct.unpack_from('<4sI', f, at)
        s = f[at:at + size]
        assert len(s) == size >= 8 and size % 4 == 0
        if kind == b'pas1':
            way.append(last)
        elif kind == b'pae1':
            way.pop()
        elif kind == b'txl1':
            n = struct.unpack_from('<H', s, 8)[0]
            names = [text(s, 12 + o) for o in struct.unpack_from('<%dI' % n, s, 12)]
        elif kind == b'mat1':
            n = struct.unpack_from('<H', s, 8)[0]
            mats = [s[o:o + 84] for o in struct.unpack_from('<%dI' % n, s, 12)]
        elif kind in (b'pan1', b'pic1', b'txt1', b'wnd1', b'bnd1', b'prt1'):
            last = text(s[:0x24] + b'\0', 0xC)
            panes['/'.join(way + [last])] = s
            order.append('/'.join(way + [last]))
        at += size
    assert at == len(f) and not way
    return panes, order, names, mats


def floats(s, at, n):
    return struct.unpack_from('<%df' % n, s, at)


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Card(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.tmp.cleanup)
        code = (ROOT / 'runtime/hle_set_bottom.c').read_text(encoding='utf-8')
        code = re.sub(r'^#include .*$', '', code, flags=re.M)
        gpu = (ROOT / 'runtime/gpu_set.h').read_text(encoding='utf-8')
        gpu = 'enum { SET_NO_FIGHTER = -1, SET_HIDDEN_FIGHTER = -2, SET_RANDOM_FIGHTER = -3 };\n' + re.search(r'^enum \{ SET_BOTTOM_TILES.*?^\} SetBottom;', gpu, re.M | re.S).group()
        cls.exe = build(cls.tmp.name, 'bottom', HOST % dict(gpu=gpu, code=code))
        cls.plain = archive()

    def run_it(self, steps, data=None, **env):
        """What it says a step, its log, and the files it left (the card, the tag's button, the archive's memory)."""
        folder = Path(tempfile.mkdtemp(dir=self.tmp.name))
        (folder / 'archive').write_bytes(data or self.plain)
        r = subprocess.run([self.exe, str(folder / 'archive'), str(folder), steps], capture_output=True, text=True, env={**os.environ, **env}, timeout=60)
        self.assertEqual(r.returncode, 0, r.stderr)
        files = {n: (folder / n).read_bytes() for n in ('base', 'card', 'tag', 'memory') if (folder / n).exists()}
        says = r.stdout.splitlines()
        self.marked = says[-1:] == ['marked']
        return says[:-1] if self.marked else says, r.stderr, files

    def test_the_card(self):
        for steps in ('ct', 'act'):      # (the textures' places as in the file, and as addresses)
            with self.subTest(steps=steps):
                says, log, files = self.run_it(steps)
                self.assertEqual(says, ['asked 1', 'c ours', 't ours'], log)
                was, _, names, mats = tree(layout(CARD, CARD_PANES, ['a^u', 'b^s', 'c^s', 'd^s', 'e^u', NAME % '1p', 'f^s'],
                                                  ['one', 'two', 'three', 'four', 'window_l_color_l', 'window_l_color_m', 'last']))
                now, order, new_names, new_mats = tree(files['card'])
                self.assertEqual(new_names, names + [NAME % p for p in PLAYERS[1:]])
                self.assertEqual(new_mats[:len(mats)], mats)
                self.assertEqual([text(m, 0) for m in new_mats[len(mats):]], [f'ranked_bottom_{i}' for i in range(6)])
                self.assertEqual([new_names[struct.unpack_from('<H', m, 0x2C)[0]] for m in new_mats[len(mats):]], [NAME % p for p in PLAYERS])
                # six pictures, the first on the card, side by side over the whole width, down to the screen's edge
                self.assertEqual(order[2:8], [f'RootPane/panel/ranked_bottom_{i}' for i in range(6)])
                for i in range(6):
                    s = now[order[2 + i]]
                    x, y, w, h = *floats(s, 0x2C, 2), *floats(s, 0x4C, 2)
                    self.assertEqual((x + 491 - w / 2, 886 - y - h / 2, w, h), (320 * i, 676, 320, 404))
                    self.assertEqual(struct.unpack_from('<HB', s, 0x64), (len(mats) + i, 1))
                    u, v = (8 / 568, 412 / 568), (8 / 376, 328 / 376)
                    for got, want in zip(floats(s, 0x68, 8), (u[0], v[0], u[0], v[1], u[1], v[0], u[1], v[1])):
                        self.assertAlmostEqual(got, want, 6)
                # every pane is still there, in its order, what is hidden under one of scale 0
                plain = [re.sub(r'ranked_(none|less)_\d+/', '', p) for p in order if not re.search(r'ranked_(none|less|bottom)_\d+$', p)]
                shown = lambda path: path.replace('ranked_shown', 'btn_onoff')
                self.assertEqual([shown(p) for p in plain], list(was))
                # the tag's button is under a name of its own, on the card and in its group: no animation hides it
                self.assertIn('RootPane/panel/ranked_shown/btn_onoff_fp/set_btn_name', order)
                f = files['card']
                self.assertEqual([f.count(n.ljust(24, b'\0')) for n in (b'btn_onoff', b'ranked_shown', b'btn_onoff_fp')], [0, 2, 3])
                # a hand counts as on the card (the pane's own size and scale) over the whole of the button and its list
                s = now['RootPane/panel/set_window']
                x, sx, w = floats(s, 0x2C, 1)[0], floats(s, 0x44, 1)[0], 906
                self.assertAlmostEqual(491 + x - w * sx / 2, 38, 2)
                self.assertAlmostEqual(491 + x + w * sx / 2, 1165, 2)
                for path in order:
                    own = shown(re.sub(r'ranked_(none|less)_\d+/', '', path))
                    name = own.split('/')[-1]
                    if own not in was:
                        continue
                    self.assertEqual(path.split('/')[-2].startswith('ranked_none_') if '/' in path else False, name in GONE, path)
                    moved = {'btn_onoff_fp': (228, -48, 30, 40), 'subwindow': (432, -4, 30, 40), 'set_window': (110.5, 0, 30, 40)}.get(name, (7, 8, 30, 40))
                    self.assertEqual((*floats(now[path], 0x2C, 2), *floats(now[path], 0x4C, 2)), moved, path)
                for path in order:
                    if re.search(r'ranked_none_\d+$', path):
                        self.assertEqual(floats(now[path], 0x44, 2), (0, 0))
                    if path.endswith('/wnd_bg'):
                        self.assertAlmostEqual(floats(now[path.rsplit('/', 1)[0]], 0x44, 1)[0], 0.525, 5)
                # the game's rows of numbers are all there, under their names, smaller and on the card's slate part
                was, _, _, _ = tree(layout(BASE, BASE_PANES))
                base, order, _, _ = tree(files['base'])
                self.assertEqual([re.sub(r'ranked_less_\d+/', '', p) for p in order if not re.search(r'ranked_less_\d+$', p)], list(was))
                self.assertNotIn('ranked_none', ''.join(order))
                for i, (own, y) in enumerate(((-208, 790), (-331, 890), (-449, 990))):
                    path = next(p for p in order if p.endswith(f'/set_parts_score_{i}'))
                    self.assertEqual(base[path], was[re.sub(r'ranked_less_\d+/', '', path)])
                    around = base[path.rsplit('/', 1)[0]]
                    (px, py), (sx, sy) = floats(around, 0x2C, 2), floats(around, 0x44, 2)
                    x, w, h = 960 + px + sx * 472, 784 * sx, 112 * sy
                    self.assertAlmostEqual(sx, sy)
                    self.assertAlmostEqual(540 - (py + sy * own), y, 2)
                    self.assertGreater(x - w / 2, 1262 - 95 / 376 * (y - h / 2 - 704) + 12)     # (right of the slanted line at its upper end)
                    self.assertLess(x + w / 2, 1822 - 4)
                    self.assertLess(y + h / 2, 1080)
                tag, order, _, _ = tree(files['tag'])
                hidden = {p.split('/')[-1] for p in order if len(p.split('/')) > 1 and p.split('/')[-2].startswith('ranked_none_')}
                self.assertEqual(hidden, {'btn_color_onoff', 'cp_level', 'disable'})
                self.assertEqual(floats(tag['RootPane/hit'], 0x4C, 2), (446, 64))
                self.assertEqual(floats(tag['RootPane/btn_select_grp/name'], 0x2C, 2), (42, -1))

    def own_pictures(self, memory):
        return [memory.count(bytes([i + 1]) * TILE) for i in range(7)]

    def test_the_pictures_come_and_go(self):
        self.assertEqual(self.own_pictures(self.plain), [1] * 7)
        _, _, files = self.run_it('ctw')
        self.assertEqual(self.own_pictures(files['memory']), [0] * 6 + [1])   # (one that is not ours to take is left alone)
        for i in range(6):
            self.assertEqual(files['memory'].count(bytes([0x50 + i]) * TILE), 1)
        _, _, files = self.run_it('cfdfw')                                   # what is drawn anew is there after the next frame
        self.assertEqual(files['memory'].count(bytes([0x63]) * TILE), 1)
        for steps in ('cucw', 'cscw', 'cfdfucw', 'cskcucw', 'ccucw'):         # and the game's own before another select is built
            with self.subTest(steps=steps):
                says, _, files = self.run_it(steps)
                self.assertEqual(says[-1], 'c own')
                self.assertEqual(files['memory'], self.plain)

    def test_the_memory_is_gone(self):
        """The select is closed and its memory given back, given to something else, or has the file anew: with its end heard (e) and without."""
        for end in ('e', ''):
            for steps, last in (('Gff', None), ('Guff', None), ('Gsff', None), ('RMfdf', None), ('TMfdf', None), ('RMufdf', None), ('GRMfdfkf', None),
                                ('BMufdfc', 'c own'), ('BMsc', 'c own'), ('GBfc', 'c ours'), ('GufBkcf', None), ('RfBuc', 'c own')):
                with self.subTest(end=end, steps=steps):
                    says, log, _ = self.run_it('ctf' + end + steps)       # (a touch of what is gone ends it, and so does a write after M)
                    if last:
                        self.assertEqual(says[-1], last, log)
        # as it was found: Ranked is closed, then another mode's select (or Ranked's again) is built from the file at another place
        for steps in ('ctfeOuct', 'ctfOuct', 'ctfOufctf', 'ctfOsct'):
            with self.subTest(steps=steps):
                says, log, files = self.run_it(steps + 'w')
                self.assertIn('c own', says, log)
                self.assertEqual(files['memory'], self.plain, log)
        for steps in ('ctfeOcfdf', 'ctfOfcfdf'):
            with self.subTest(steps=steps):
                self.assertEqual(self.run_it(steps + 'w')[2]['memory'].count(bytes([0x63]) * TILE), 1)
        # the pictures are followed again in the next select, and the game's own come back after it
        says, _, files = self.run_it('cfeGBcfdfw')
        self.assertEqual(files['memory'].count(bytes([0x63]) * TILE), 1)
        for steps in ('cfecfdfeucw', 'cfeucw', 'cfeGBcfeucw', 'cfdfecuecw', 'cfencw', 'cfexcw'):   # (the game keeps the archive, with ours in it)
            with self.subTest(steps=steps):
                says, log, files = self.run_it(steps)
                self.assertEqual((says[-1], files['memory'] == self.plain), ('c own', True), log)

    def test_never_in_a_fight(self):
        """Neither built nor written to; and each write is marked for the rollback, before it."""
        for steps in ('zctfw', 'ctfMzdffz', 'zcucw'):
            with self.subTest(steps=steps):
                says, log, files = self.run_it(steps)
                self.assertEqual(files.get('memory', self.plain), self.plain, log)
                self.assertEqual(self.marked, steps[0] == 'c')
        self.assertEqual(self.run_it('cfdf')[0][-1], '39 0 lit 0 pick 0')
        self.assertTrue(self.marked)
        code = (ROOT / 'runtime/hle_set_bottom.c').read_text(encoding='utf-8')
        self.assertEqual(re.findall(r'memcpy\(P\(', code), ['memcpy(P('])
        self.assertIn('os_wrote(texels[i], SET_BOTTOM_TILE); memcpy(P(u8, texels[i]), from, SET_BOTTOM_TILE);', code)

    def test_only_ranked(self):
        for steps, env in (('uctfw', {}), ('sctfw', {}), ('ctfw', dict(NO_SETS='1'))):
            with self.subTest(steps=steps, env=env):
                says, log, files = self.run_it(steps, **env)
                self.assertEqual(says[0], 'asked %d' % (not env))
                self.assertEqual(says[1:3], ['c own', 't own'])
                self.assertEqual(files, {'memory': self.plain})
                self.assertEqual(log, '')

    def test_what_is_shown(self):
        says, log, _ = self.run_it('cfhfhFfpfrFgfk')
        self.assertEqual(says[2:], ['39 0 lit 0 pick 0', '39 0 lit 1 pick 0', '39 1 lit 0 pick 1',
                                    '39 1 lit 0 pick 1', '39 1 lit 0 pick 0', '-3 0 lit 0 pick 0',
                                    '39 2 lit 0 pick 0', '39 2 lit 0 pick 0 gc'], log)

    def test_not_as_known(self):
        """The game's own, untouched, and the log says why."""
        no_panel = ['other' if p == 'panel' else p for p in CARD_PANES]
        for why, data in (('pictures were not found', archive([NAME % p for p in PLAYERS[:5]])), ('pictures were not found', archive(wide=560)),
                          ('layouts are not', archive(card=no_panel)), ('layouts are not', archive(material='window')),
                          ('layouts are not', archive(card=[p for p in CARD_PANES if p != 'team']))):
            with self.subTest(why=why):
                says, log, files = self.run_it('cckcfw', data)
                self.assertEqual(says[1:4], ['c own'] * 3)
                self.assertEqual(log.count(why), 1, log)
                self.assertEqual(files, {'memory': data})

    def test_waits_for_its_picture(self):
        self.assertEqual(self.run_it('lc')[0][1], 'c ours')
        says, log, files = self.run_it('ncw')
        self.assertEqual((says[1], files['memory'] == self.plain), ('c own', True))
        self.assertIn('not drawn in time', log)
        says, log, _ = self.run_it('xcc')
        self.assertEqual(says[1:], ['c own'] * 2)
        self.assertEqual(log.count("can't be drawn"), 1)

    @unittest.skipUnless(os.environ.get('SSBU_TEST_SELECT_LAYOUT'), "SSBU_TEST_SELECT_LAYOUT: the game's own chara_select_base/layout.arc")
    def test_of_the_game(self):
        """The player's own card and textures."""
        data = Path(os.environ['SSBU_TEST_SELECT_LAYOUT']).read_bytes()
        says, log, files = self.run_it('actw', data)
        self.assertEqual(says[1:], ['c ours', 't ours'], log)
        self.assertEqual(sum(a != b for a, b in zip(data[::4096], files['memory'][::4096])) >= 6 * 60, True)
        keep = os.environ.get('SSBU_TEST_KEEP')
        for n in files if keep else ():
            Path(keep, n).write_bytes(files[n])
        self.assertGreater(len(tree(files['card'])[1]), 100)
        says, log, files = self.run_it('cucw', data)
        self.assertEqual(files['memory'], data)


BLOCKS = r'''#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "os_types.h"
#include "bc7_tile.h"
/* FILE OUT: the blocks made from the pictures of 16 dots in it */
int main(int argc, char **argv) {
    u8 dot[64], block[16];
    FILE *in = argc > 2 ? fopen(argv[1], "rb") : NULL, *out = in ? fopen(argv[2], "wb") : NULL;
    if (!out) return 2;
    while (fread(dot, 1, 64, in) == 64) { memset(block, 0xA5, 16); tile_block(dot, block); fwrite(block, 1, 16, out); }
    fclose(out);
    /* and where each block of a tile lies: in its bytes, none twice */
    static u8 had[294912 / 16];
    for (u32 d = 0; d < 94; d++) for (u32 a = 0; a < 142; a++) { u32 at = (u32)tile_place(a, d, 142, 4); if (at % 16 || at / 16 >= sizeof had || had[at / 16]++) return 3; }
    return 0;
}
'''


def block_of(b):
    """A BC7 block of mode 6 decoded: its 16 dots."""
    v, at = int.from_bytes(b, 'little'), 0

    def bits(n):
        nonlocal at
        got = v >> at & (1 << n) - 1
        at += n
        return got
    assert bits(7) == 0x40
    ends = [(bits(7), bits(7)) for _ in range(4)]
    p = bits(1), bits(1)
    ends = [(lo << 1 | p[0], hi << 1 | p[1]) for lo, hi in ends]
    w = (0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64)
    steps = [w[bits(4 if i else 3)] for i in range(16)]
    return [tuple((lo * (64 - s) + hi * s + 32) >> 6 for lo, hi in ends) for s in steps]


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Blocks(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.exe = build(cls.tmp.name, 'blocks', BLOCKS)

    def test_blocks(self):
        """One colour, a slope, two colours with an edge between them, noise: how far off a dot may be."""
        import random
        dice, dots, most = random.Random(5), [], []
        for _ in range(60):
            a, b = ([dice.randrange(256) for _ in range(3)] for _ in range(2))
            dots.append([a] * 16)
            most.append(2)
            dots.append([[(p * (15 - i) + q * i) // 15 for p, q in zip(a, b)] for i in range(16)])
            most.append(9)
            dots.append([a if dice.random() < 0.5 else b for _ in range(16)])
            most.append(2)
            dots.append([[min(255, max(0, p + dice.randrange(-6, 7))) for p in a] for _ in range(16)])
            most.append(13)
        for c in ((0, 0, 0), (255, 255, 255)):
            dots.append([c] * 16)
            most.append(1)
        into, out = Path(self.tmp.name, 'dots'), Path(self.tmp.name, 'blocks')
        into.write_bytes(bytes(v for d in dots for dot in d for v in (*dot, 255)))
        subprocess.run([self.exe, str(into), str(out)], check=True)
        made = out.read_bytes()
        self.assertEqual(len(made), 16 * len(dots))
        for i, d in enumerate(dots):
            got = block_of(made[16 * i:16 * i + 16])
            self.assertTrue(all(g[3] == 255 for g in got))
            self.assertLessEqual(max(abs(x - y) for g, want in zip(got, d) for x, y in zip(g, want)), most[i], (i, d, got))


if __name__ == '__main__':
    unittest.main()
