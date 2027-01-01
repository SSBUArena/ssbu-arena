"""The set menu's sounds (runtime/hle_set_menu_sound.c) from a made-up sound bank: which are found, how they are decoded and how they are
laid over what plays; and their place in the output (runtime/nnaudio.c as it is, without a device): with Ranked sets off its samples are
the game's own. How they sound in the game only the game shows. Compiler: test_ranked_set.py."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE  # noqa: E402
from test_ranked_set import build  # noqa: E402

NAMES = ['se_system_pause', 'se_system_cursor', 'se_system_fixed', 'se_system_cancel', 'se_system_beep', 'se_system_drop']
HARNESS = r'''
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include "os_types.h"
#include "set_menu_sound.h"
static int sets = 1, phase;
int ranked_sets_on(void) { return sets; }
int r1_ra_phase(void) { return phase; }
int os_log(const char *f, ...) { va_list a; va_start(a, f); int n = vfprintf(stderr, f, a); va_end(a); return n; }
static u8 *all(const char *name, u64 *n) {
    FILE *f = fopen(name, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = (u64)ftell(f); fseek(f, 0, SEEK_SET);
    u8 *b = malloc((size_t)*n + 1);
    fread(b, 1, (size_t)*n, f); fclose(f);
    return b;
}
static volatile LONG stop;
static DWORD WINAPI asks(LPVOID a) { for (int i = 0; !stop; i++) { set_menu_sound(i % MENU_SOUND_THEIRS); set_theirs_sound(); } return 0; }
#ifdef OUTPUT
#include "nnaudio.c"
static int held, song; int hook_install(uint64_t a, void (*r)(Ctx *, void *), void *u, ImportFn *o) { return 0; }
int set_between_held(void) { return held; }
int set_song_heard(void) { return song; }
void os_init_event(uint64_t k, int c) {}
void os_signal_event(uint64_t k) {}
int gfx_volume(void) { return -1; }
int g_game_build; const int dyn_sym_count = 0;
const DynSym dyn_syms[1];
void register_imports(const ImportDef *t, int n) {}
void trace_printf(const char *f, ...) {}
uint64_t hostfn_address(const char *n, ImportFn f) { return 0; }
const char *hostfn_current_name(void) { return ""; }
void guest_trap(const char *w, uint64_t a) {}
void call_guest(Ctx *c, uint64_t a) {}
void r1_nosim(uint64_t a, uint64_t n) {}
/* what the device would get of a buffer of the game's; and is the game's own buffer as it was */
static void append(int frames, int level) {
    i16 *pcm = malloc((size_t)frames * 4);
    u64 buf[5] = {0, (u64)(uintptr_t)pcm, (u64)frames * 4, (u64)frames * 4, 0};
    Ctx c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < frames * 2; i++) pcm[i] = (i16)(level + i);
    c.x[1] = (u64)(uintptr_t)buf;
    unsigned at = g_tail;
    audio_AppendAudioOutBuffer(&c);
    int same = 1;
    for (int i = 0; i < frames * 2; i++) same &= pcm[i] == (i16)(level + i);
    printf("%d %d ", (int)c.x[0], same);
    for (int i = 0; i < frames * 2; i++) printf("%d ", g_slots[at % SLOTS].pcm[i]);
    printf("\n");
}
#endif
/* audio bank, then: "play i", "theirs", "mix frames level volume" (prints the left samples), "off", "phase p", "race", "append frames level" */
int main(int argc, char **argv) {
    u64 n = 0, m = 0;
    u8 *a = all(argv[1], &n), *b = all(argv[2], &m);
#ifdef OUTPUT
    InitializeCriticalSection(&g_lock); QueryPerformanceFrequency(&g_freq); g_open = 1;
#endif
    printf("%d\n", set_menu_sounds_read(a, n, b, m));
    free(a); free(b);
    for (int i = 3; i < argc; i++) {
        int x, y; float v;
        if (sscanf(argv[i], "play %d", &x) == 1) set_menu_sound(x);
        else if (!strcmp(argv[i], "theirs")) printf("%d\n", set_theirs_sound());
        else if (!strcmp(argv[i], "wanted")) printf("%d\n", set_mixed_sounds_on());
        else if (!strcmp(argv[i], "off")) sets = 0;
        else if (sscanf(argv[i], "phase %d", &x) == 1) phase = x;
        else if (sscanf(argv[i], "end %d", &x) == 1) set_end_sound(x);
        else if (!strcmp(argv[i], "race")) {   /* asked for from another thread all the while: no sample out of its sounds, and an end once it stops */
            static i16 o[512 * 2];
            HANDLE h = CreateThread(NULL, 0, asks, NULL, 0, NULL);
            int heard = 0, last = 0;
            for (ULONGLONG t = GetTickCount64(); GetTickCount64() - t < (heard ? 100 : 10000);) { memset(o, 0, sizeof o); set_menu_sound_mix(o, 512, 1); heard |= o[0]; }
            stop = 1; WaitForSingleObject(h, INFINITE); CloseHandle(h);
            for (int j = 0; j < 2; j++) { memset(o, 0, sizeof o); set_menu_sound_mix(o, 512, 1); }
            for (int j = 0; j < 1024; j++) last |= o[j];
            printf("%d %d\n", heard != 0, last);
        }
#ifdef OUTPUT
        else if (sscanf(argv[i], "append %d %d", &x, &y) == 2) append(x, y);
        else if (!strcmp(argv[i], "held")) held = 1;
#endif
        else if (sscanf(argv[i], "mix %d %d %f", &x, &y, &v) == 3) {
            i16 *o = malloc((size_t)x * 4);
            for (int j = 0; j < x * 2; j++) o[j] = (i16)y;
            set_menu_sound_mix(o, (unsigned)x, v);
            for (int j = 0; j < x; j++) printf(o[j * 2] == o[j * 2 + 1] ? "%d " : "%d/%d ", o[j * 2], o[j * 2 + 1]);
            printf("\n");
            free(o);
        }
    }
    return 0;
}
'''


def idsp(steps, channels=1, scale=8, rate=48000):   # its coefficients 0: each sample is its step times the scale
    data = b''
    for i in range(0, len(steps), 14):
        part = [s & 15 for s in steps[i:i + 14]] + [0] * 14
        data += bytes([scale]) + bytes(part[j] << 4 | part[j + 1] for j in range(0, 14, 2))
    return struct.pack('>4s4I', b'IDSP', 0, channels, rate, len(steps)).ljust(0x28, b'\0') + struct.pack('>I', 0xA0).ljust(0x78, b'\0') + data


def stereo(left, right, turn=16):   # two channels, taking turns as the game's own files do
    a, b = (idsp(v)[0xA0:] for v in (left, right))
    a, b = (v + bytes(-len(v) % turn) for v in (a, b))
    head = struct.pack('>4s5I', b'IDSP', 0, 2, 48000, len(left), 0).ljust(0x1C, b'\0') + struct.pack('>5I', turn, 0x40, 0x60, 0x100, len(a))
    return head.ljust(0x100, b'\0') + b''.join(v[k:k + turn] for k in range(0, len(a), turn) for v in (a, b))


def bank(sounds):
    names, where, data = b'', [], b''
    at = 12 + 3 * 8 + 12 * len(sounds)
    offsets = []
    for name, _ in sounds:
        offsets.append(at + len(names)); names += name.encode() + b'\0'
    for _, s in sounds:
        where.append((at + len(names) + len(data), len(s))); data += s
    chunk = lambda k, b: k + struct.pack('<I', len(b)) + b
    return (b'NUS3' + bytes(8) + chunk(b'ADOF', b''.join(struct.pack('<2I', *w) for w in where)) + chunk(b'NMOF', struct.pack(f'<{len(sounds)}I', *offsets))
            + chunk(b'PACK', names + data))


def levels(db):
    out = bytes(5)
    for name, v in db.items():
        out += name.encode() + b'\0'
        out += bytes(-len(out) % 4) + bytes(16) + struct.pack('<f', v)
    return out + bytes(32)


@unittest.skipUnless(HAVE, 'Windows, with clang')
class MenuSound(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.dir.cleanup)
        cls.exe = build(cls.dir.name, 'sound', HARNESS, 'hle_set_menu_sound.c')

    def run_it(self, audio, db, *script):
        a, b = Path(self.dir.name, 'a'), Path(self.dir.name, 'b')
        a.write_bytes(audio); b.write_bytes(db)
        return [s.split() for s in subprocess.run([self.exe, str(a), str(b), *script], check=True, capture_output=True, text=True).stdout.splitlines()]

    ALL = [('se_other', idsp([1] * 20))] + [(n, idsp([i + 1, -i - 1, 7, -8] * 5)) for i, n in enumerate(NAMES)]

    def test_plays(self):
        """level: the bank's and the game's own; from its start, once, then as it was; the volume; the sums stop at the ends"""
        db = levels({n: 18.3 - 11 - 12 if n == NAMES[1] else 0 for n in NAMES})   # (the second: -12 dB with the game's -18.3 and the menu's own 11)
        got = self.run_it(bank(self.ALL), db, 'mix 4 5 1', 'play 1', 'mix 22 100 1', 'mix 4 0 1', 'play 1', 'mix 4 0 0.5', 'play 1', 'mix 2 32700 1')
        k = 10 ** (-12 / 20) * 256
        self.assertEqual(got[0], ['6'])
        self.assertEqual(got[1], ['5'] * 4)
        for a, b in zip(map(int, got[2]), [100 + v * k for v in [2, -2, 7, -8] * 5] + [100, 100]):
            self.assertAlmostEqual(a, b, delta=1.1)
        self.assertEqual(got[3], ['0'] * 4)
        for a, b in zip(map(int, got[4]), [v * k / 2 for v in (2, -2, 7, -8)]):
            self.assertAlmostEqual(a, b, delta=1.1)
        self.assertEqual(got[5][0], '32767')

    def test_the_sets_end(self):
        """gpu_set_end.h's: found by name, each with its own gain; the menu can't ask for them"""
        names = ['se_system_allbattle_countup', 'se_system_allbattle_reach', 'se_system_money_plus_loop', 'se_system_money_plus_stop', 'se_system_favorite_off', 'se_matchup_mark_fast', 'se_matchup_display']
        for i, more in enumerate((3, 0, 2, 4, 8, 3, 3)):
            got = self.run_it(bank([(names[i], idsp([7, -8] * 10))]), levels({names[i]: 18.3 - more - 12}), 'play 6', 'mix 1 9 1', f'end {6 + i}', 'mix 2 0 1')
            self.assertEqual(got[:2], [['1'], ['9']])
            self.assertAlmostEqual(int(got[2][0]), 7 * 10 ** (-12 / 20) * 256, delta=1.1)

    def test_rate(self):
        """the count's tick is a little off 48 kHz in the game's own file (the run g2 of 2026-12-31: left out, so silent); another rate is not played"""
        name = 'se_system_money_plus_loop'
        for rate, there in ((47820, '1'), (48480, '1'), (44100, '0'), (32000, '0')):
            got = self.run_it(bank([(name, idsp([7, -8] * 10, rate=rate))]), levels({name: 0}), 'end 8', 'mix 1 0 1')
            self.assertEqual(got[0], [there], rate)
            self.assertEqual(got[1] != ['0'], there == '1', rate)

    def test_stereo(self):
        """the versus screen's: each side its own, over blocks and turns; one cut short is left out"""
        name, k = 'se_matchup_mark_fast', 10 ** (-12 / 20) * 256
        left, right = [1 + i % 7 for i in range(100)], [-(1 + i % 5) for i in range(100)]
        for turn in (8, 16, 24):
            sound = stereo(left, right, turn)
            got = self.run_it(bank([(name, sound)]), levels({name: 18.3 - 3 - 12}), 'end 11', 'mix 101 0 1')
            self.assertEqual((got[0], got[1][100]), (['1'], '0'))
            for i in range(100):
                for a, b in zip(map(int, got[1][i].split('/')), (left[i] * k, right[i] * k)):
                    self.assertAlmostEqual(a, b, delta=1.1)
            for cut in (0x9F, 0xFF, 0x100, len(sound) - turn):
                self.assertEqual(self.run_it(bank([(name, sound[:cut])]), b'', 'end 11', 'mix 2 9 1'), [['0'], ['9', '9']])

    def test_long(self):
        """longer than the menu's own: whole; no more than 6 s"""
        for seconds, there in ((5, '1'), (7, '0')):
            got = self.run_it(bank([('se_matchup_display', idsp([7, -8] * 24000 * seconds))]), levels({}), 'end 12', f'mix {48000 * 5} 0 1')
            self.assertEqual(got[0], [there])
            self.assertEqual(got[1][-2] != '0', there == '1')

    def test_off(self):
        self.assertEqual(self.run_it(bank(self.ALL), levels({}), 'off', 'play 1', 'mix 3 9 1')[1], ['9'] * 3)

    def test_their_strike(self):
        """heard at its level; off or not in the file: 0, so the game plays its own; the menu can't ask for it"""
        db = levels({n: 18.3 - 8.2 - 12 for n in NAMES})
        self.assertEqual(self.run_it(bank(self.ALL), db, 'off', 'wanted', 'theirs', 'mix 2 9 1')[1:], [['0'], ['0'], ['9', '9']])
        got = self.run_it(bank(self.ALL), db, 'play 5', 'mix 2 9 1', 'wanted', 'theirs', 'mix 4 0 1')
        self.assertEqual(got[1:4], [['9', '9'], ['1'], ['1']])
        for a, b in zip(map(int, got[4]), [v * 10 ** (-12 / 20) * 256 for v in (6, -6, 7, -8)]):
            self.assertAlmostEqual(a, b, delta=1.1)
        self.assertEqual(self.run_it(bank(self.ALL[:-1]), db, 'theirs')[1:], [['0']])

    def test_run_again(self):
        """a pass the rollback runs again, or ahead: nothing new is heard, nor does the game play its own; what plays goes on"""
        for phase in (1, 2):
            got = self.run_it(bank(self.ALL), levels({}), f'phase {phase}', 'play 1', 'theirs', 'mix 3 9 1', 'phase 0', 'play 1', f'phase {phase}', 'mix 1 0 1')
            self.assertEqual(got[1:3], [['1'], ['9'] * 3])
            self.assertNotEqual(got[3], ['0'])

    def test_two_threads(self):
        self.assertEqual(self.run_it(bank(self.ALL), levels({}), 'race')[1], ['1', '0'])

    def test_broken(self):
        """a file cut short, stereo, one that says it is longer than it is: left out, no crash"""
        whole = bank(self.ALL)
        for n in (0, 3, 11, 12, 19, 40, 90, 130, 300, len(whole) - 1):
            self.assertIn(int(self.run_it(whole[:n], b'', 'play 0', 'play 4', 'mix 3 9 1')[0][0]), range(6), n)
        long = bytearray(idsp([1] * 20)); long[16:20] = struct.pack('>I', 48000)
        self.assertEqual(self.run_it(bank([(NAMES[0], idsp([1] * 20, 2)), (NAMES[1], bytes(long)), (NAMES[2], idsp([1] * 20))]), b'', 'play 0', 'mix 3 9 1'), [['1'], ['9'] * 3])


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Output(unittest.TestCase):
    """nnaudio.c's audio_AppendAudioOutBuffer"""
    run_it = MenuSound.run_it

    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.dir.cleanup)
        cls.exe = build(cls.dir.name, 'output', '#define OUTPUT\n' + HARNESS, 'hle_set_menu_sound.c', libs=('winmm', 'ole32'))

    def appended(self, *script):
        """of each buffer: taken, the game's own is untouched, and the device's samples"""
        out = [list(map(int, g)) for g in self.run_it(bank(MenuSound.ALL), levels({}), *script) if len(g) > 2 and g[0].isdigit()]
        self.assertTrue(all(g[:2] == [1, 1] for g in out))
        return [g[2:] for g in out]

    def test_off(self):
        """without Ranked sets the samples are the game's, whatever was asked for"""
        self.assertEqual(self.appended('play 1', 'theirs', 'off', 'play 2', 'append 40 100', 'append 40 -300'), [[v + i for i in range(80)] for v in (100, -300)])

    def test_on(self):
        """nothing asked for: the game's; a sound: over it, on both sides alike, across two buffers, then the game's again"""
        self.assertEqual(self.appended('append 40 100')[0], [100 + i for i in range(80)])
        got = self.appended('play 1', 'append 12 0', 'append 12 0', 'append 12 0')
        added = [x - i for g in got[:2] for i, x in enumerate(g)]
        self.assertEqual(added[::2], added[1::2])
        self.assertTrue(all(added[:40]))
        self.assertEqual((added[40:], got[2]), ([0] * 8, list(range(24))))

    def test_over_the_held_picture(self):
        """the game's sound is faded out there; the set's own is laid over it after that, not faded with it"""
        script = ['held', *['append 480 1000'] * 7]
        self.assertEqual(self.appended(*script)[-1], [0] * 960)
        got = self.appended(*script, 'play 1', 'append 480 1000')[-1]
        self.assertEqual(got[:40], [v for v in self.appended_alone() for _ in (0, 1)])
        self.assertEqual(got[40:], [0] * 920)

    def appended_alone(self):
        return list(map(int, self.run_it(bank(MenuSound.ALL), levels({}), 'play 1', 'mix 20 0 1')[1]))


if __name__ == '__main__':
    unittest.main()
