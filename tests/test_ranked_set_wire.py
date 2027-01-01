"""Ranked's sets on the wire: the game's own runtime/net_relay.c with net_set.c and ranked_sets.c, without a game, against a small lobby in
here on 127.0.0.1. Without the switch nothing of them is sent, also where the lobby offers them. About 20 seconds.
  python -B -m unittest tests/test_ranked_set_wire.py        (compiler: test_ranked_set.py)"""
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE  # noqa: E402
from test_ranked_set import build  # noqa: E402
from test_set_steps import HELLO, MARKS, PLAY, SID, my_strike, state  # noqa: E402

JOIN, WELCOME, REJECT, PING, PONG, DATA, LEAVE = range(1, 8)
SET_ACTION, SET_STATE, BOARD, BOARD_ROWS = 28, 29, 32, 33
RESULT, VERDICT = 22, 23
COOKIE = 0x1122334455667788
SAYS_SETS = b'ST\0\1'
SOURCES = ('net_relay.c', 'net_set.c', 'net_board.c', 'ranked_sets.c')

SOURCE = r'''#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "gfx_options.h"
#include "net_relay.h"
#include "net_set.h"
#include "net_board.h"
static DWORD WINAPI looks(void *u) { for (;; Sleep(16)) { NetBoard b; net_board_get(&b); } }
int g_game_build = -1;
int game_xver(void) { return 1; }
const char *game_build_name(void) { return "test"; }
const char *game_code(void) { return ""; }
const GfxOptions *gfx_options(void) { static GfxOptions o; return &o; }
int gfx_ini_set(const char *k, const char *v) { return 0; }
int gfx_ranked_sets(void) { const char *e = getenv("TEST_INI_RANKED_SETS"); return e && *e == '1'; }
void menu_popup(const char *t, const char *x) { }
void input_mark(const char *w) { }
void online_elo_verdict(uint64_t g, int v, int w, int r, const char *t, const uint8_t *e, int n) { }
void online_mastery_verdict(uint64_t g, const uint8_t *b, int n) { }
void online_mastery_ratings(const uint8_t *p, int n) { }
uint64_t online_search_fighter(void) { return 0; }
uint32_t online_rb_peer(void) { return 0; }
int rbn_started(void) { return 0; }
int rbn_delay(void) { return 0; }
int rbn_rtt_ms(void) { return -1; }
int rbn_local_player(void) { return 0; }
void rbn_stats(int *d, int *l, int *m) { *d = *l = *m = 0; }
void rbn_rx(const uint8_t *p, int n) { }
void nnldn_deliver(uint32_t src, uint16_t sp, uint32_t dst, uint16_t dp, const void *d, uint32_t n) { }
void nnldn_listing(uint32_t s, uint32_t o, const uint8_t *i) { }
void nnldn_list_end(uint32_t s) { }
int nnldn_players(void) { return 0; }
int nnldn_has_node(uint32_t ip) { return 0; }
uint32_t nnldn_other_ip(void) { return 0; }
int nnldn_node_ips(uint32_t *ips, int max) { return 0; }
int os_log(const char *f, ...) { va_list a; va_start(a, f); int n = vprintf(f, a); va_end(a); fflush(stdout); return n; }
int main(void) {
    char line[64];
    unsigned id;
    int step, marks;
    if (getenv("TEST_HOOKS")) net_sets_wait();
    net_start();
    while (fgets(line, sizeof line, stdin)) {
        if (sscanf(line, "mark %u %d %d", &id, &step, &marks) == 3) net_set_mark(id, step, (unsigned)marks);
        else if (sscanf(line, "result %u", &id) == 1) { uint8_t b[61] = {1}; b[60] = (uint8_t)id; void net_ranked_result(const uint8_t *, int, uint64_t); net_ranked_result(b, 61, id); }
        else if (sscanf(line, "board %d %u", &step, &id) == 2) { net_board_page(step, id); CloseHandle(CreateThread(NULL, 0, looks, NULL, 0, NULL)); }
        else if (sscanf(line, "hooks %d", &step) == 1) net_sets_rollback(step);
        else if (!strncmp(line, "close", 5)) { net_closing(); Sleep(1500); ExitProcess(0); }
    }
    return 0;
}
'''


class Lobby(threading.Thread):
    """A place for one, and PONGs; tail: what its WELCOME has after the 24 bytes."""
    def __init__(self, tail=b''):
        super().__init__(daemon=True)
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.settimeout(0.05)
        self.s.bind(('127.0.0.1', 0))
        self.port, self.tail, self.got, self.end, self.player = self.s.getsockname()[1], tail, [], False, None

    def run(self):
        while not self.end:
            try:
                p, at = self.s.recvfrom(65536)
            except (socket.timeout, OSError):
                continue
            self.got.append((time.monotonic(), p))
            if p[3] == JOIN:
                self.player = at
                self.s.sendto(b'SU\1' + bytes([WELCOME]) + p[4:12] + bytes([10, 13, 0, 2]) + struct.pack('>Q', COOKIE) + self.tail, at)
            elif p[3] == PING:
                self.s.sendto(b'SU\1' + bytes([PONG]) + p[12:20], at)

    def send(self, body):
        self.s.sendto(b'SU\1' + bytes([SET_STATE]) + body, self.player)

    def of(self, kind):
        return [p for _, p in self.got if p[3] == kind]

    def wait(self, kind, n=1, secs=5.0):
        end = time.monotonic() + secs
        while len(self.of(kind)) < n and time.monotonic() < end:
            time.sleep(0.02)
        return self.of(kind)


@unittest.skipUnless(HAVE, 'no clang')
class Wire(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.exe = build(cls.tmp.name, 'wire', SOURCE, *SOURCES, libs=('ws2_32', 'advapi32', 'user32', 'shell32', 'ole32'))

    def test_leaderboard(self):
        """BOARD as the lobby reads it, nothing of it without sets, and its answer taken: not asked again within 2 s."""
        p, lobby = self.play(SAYS_SETS, SSBU_RANKED_SETS='1')
        self.say(p, 'board 3 8')
        got = lobby.wait(BOARD)
        self.assertEqual(got[0], b'SU\1' + bytes([BOARD]) + struct.pack('>QBI', COOKIE, 3, 8))
        lobby.s.sendto(b'SU\1' + bytes([BOARD_ROWS]) + struct.pack('>BBIIBB', 3, 1, 8, 9, 1, 0) + struct.pack('>IIIIBQ32s', 9, 1501, 1, 1, 0, 0, b'Nine'), lobby.player)
        time.sleep(3.5)
        self.assertEqual(len(lobby.of(BOARD)), 1)
        for tail, env in ((SAYS_SETS, {}), (b'', {'SSBU_RANKED_SETS': '1'})):
            p, lobby = self.play(tail, **env)
            self.say(p, 'board 3 8')
            time.sleep(1.5)
            self.assertEqual(lobby.of(BOARD), [])

    def play(self, tail=b'', joins=True, **env):
        lobby = Lobby(tail)
        lobby.start()
        base = {k: v for k, v in os.environ.items() if not k.startswith('SSBU_')}
        p = subprocess.Popen([self.exe], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, text=True, cwd=self.tmp.name,
                             env={**base, 'SSBU_ONLINE': 'lobby', 'SSBU_ONLINE_SERVER': f'127.0.0.1:{lobby.port}', 'SSBU_ONLINE_CODE': 'SETS', 'SSBU_ONLINE_NAME': 'Alpha',
                                  'SSBU_ONLINE_DIRECT': '0', 'LOCALAPPDATA': self.tmp.name, 'APPDATA': self.tmp.name, **env})
        self.addCleanup(self.close, p, lobby)
        if joins:
            self.assertTrue(lobby.wait(JOIN), 'no JOIN')
        return p, lobby

    @staticmethod
    def close(p, lobby):
        p.kill()
        p.wait(10)
        p.stdin.close()
        lobby.end = True
        lobby.join()
        lobby.s.close()

    @staticmethod
    def say(p, line):
        p.stdin.write(line + '\n')
        p.stdin.flush()

    @staticmethod
    def fixed(lobby):
        """Its first JOIN without what each start has of its own: the random number, and the port of its socket."""
        join, mine = lobby.of(JOIN)[0], socket.inet_aton('127.0.0.1') + struct.pack('>H', lobby.player[1])
        assert join.count(mine) == 1
        return join[:4] + join[12:].replace(mine, b'(at)')

    def test_off(self):
        """The same JOIN with and without a lobby that has sets, no SET_ACTION, PINGs as ever, and nothing more as the game closes."""
        joins = []
        for tail in (b'', SAYS_SETS):
            p, lobby = self.play(tail)
            lobby.wait(PING)
            lobby.send(my_strike())
            time.sleep(2.2)
            self.say(p, f'mark {SID} 1 1')
            time.sleep(0.4)
            self.assertLessEqual(len(lobby.of(PING)), 4)
            self.say(p, 'close')
            time.sleep(0.5)
            self.assertEqual({q[3] for _, q in lobby.got} - {JOIN, PING}, set())
            joins.append(self.fixed(lobby))
        self.assertEqual(*joins)
        self.assertNotEqual(joins[0][-4:], SAYS_SETS)
        for env in (dict(SSBU_RANKED_SETS='1'), dict(TEST_INI_RANKED_SETS='1')):       # (on: the same and four bytes more)
            self.assertEqual(self.fixed(self.play(**env)[1]), joins[0] + SAYS_SETS)
        off = self.play(SSBU_RANKED_SETS='0', TEST_INI_RANKED_SETS='1')[1]              # (the variable is read first)
        self.assertEqual(self.fixed(off), joins[0])

    def test_on_and_a_lobby_without_sets(self):
        p, lobby = self.play(SSBU_RANKED_SETS='1')
        lobby.wait(PING)
        lobby.send(my_strike())
        self.say(p, f'mark {SID} 1 1')
        time.sleep(2)
        self.assertEqual(lobby.of(SET_ACTION), [])

    def test_joined_once_the_hooks_are_known(self):
        """JOIN waits until the hooks are in (sets) or have failed (none, as with the switch off); without the switch it waits for nothing."""
        plain = self.fixed(self.play()[1])
        for on in (1, 0):
            p, lobby = self.play(SAYS_SETS, joins=False, SSBU_RANKED_SETS='1', TEST_HOOKS='1')
            time.sleep(1.5)
            self.assertEqual(lobby.got, [])
            self.say(p, f'hooks {on}')
            self.assertTrue(lobby.wait(JOIN))
            self.assertEqual(self.fixed(lobby), plain + SAYS_SETS * on)
            time.sleep(1)
            self.assertEqual(len(lobby.of(SET_ACTION)) > 0, on == 1)
        self.assertEqual(self.fixed(self.play(TEST_HOOKS='1')[1]), plain)

    def test_results_wait_for_their_verdict(self):
        """A set's next result leaves the one before in its place until that one has its verdict; without the switch it takes it, as ever."""
        for on in ('1', '0'):
            p, lobby = self.play(SAYS_SETS, SSBU_RANKED_SETS=on)
            lobby.wait(PING)
            self.say(p, 'result 1')
            lobby.wait(RESULT)
            self.say(p, 'result 2')
            time.sleep(2.5)
            sent = [q[-1] for q in lobby.of(RESULT)]
            self.assertGreaterEqual(sent.count(2), 2)
            (self.assertGreaterEqual if on == '1' else self.assertLessEqual)(sent.count(1), 3 if on == '1' else 1)
            lobby.s.sendto(b'SU\1' + bytes([VERDICT]) + struct.pack('>QBBBB', 1, 1, 1, 0, 0) + bytes(64), lobby.player)
            time.sleep(0.3)
            n = len(lobby.of(RESULT))
            time.sleep(1.5)
            self.assertEqual({q[-1] for q in lobby.of(RESULT)[n:]}, {2})

    def test_a_set(self):
        p, lobby = self.play(SAYS_SETS, SSBU_RANKED_SETS='1')
        def actions(n):
            got = lobby.wait(SET_ACTION, n)
            self.assertTrue(all(len(q) == 30 and q[4:12] == struct.pack('>Q', COOKIE) for q in got))
            return [struct.unpack('>IHBHQB', q[12:]) for q in got]
        self.assertEqual(actions(1), [(0, 0, HELLO, 1, 0, 0)])
        lobby.send(my_strike(step=7))
        time.sleep(0.3)
        self.say(p, f'mark {SID} 7 2')
        self.assertEqual(actions(3)[1:3], [(SID, 7, MARKS, 2, 0, 0)] * 2)
        lobby.send(state(PLAY, 8, stage=1))
        time.sleep(0.3)
        n = len(lobby.of(PING))
        time.sleep(2)
        self.assertGreaterEqual(len(lobby.of(PING)) - n, 5)          # (four a second in a set)
        self.say(p, 'close')
        self.assertEqual(len(lobby.wait(LEAVE, 3)), 3)
        n = len(lobby.got)
        time.sleep(1)
        self.assertEqual(len(lobby.got), n)                          # (nothing after it)


if __name__ == '__main__':
    unittest.main()
