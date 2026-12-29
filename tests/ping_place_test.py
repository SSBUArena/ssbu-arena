"""The place of the pings over the picture (runtime/ping_place.h): it must not change in a match, whatever the presents bring. No game needed.

    python tests/ping_place_test.py          (RECOMP_CLANG: the compiler)"""
import os
import shutil
import subprocess
import sys
import tempfile

R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
C = r'''
#include <stdio.h>
#include "ping_place.h"
static PingPlace p; static uint64_t now; static int bad;
static int step(int match, int compute, int players, int ms) { now += ms; return ping_place(&p, match, compute, players, now); }
/* n presents, ms apart; compute as the pattern says ('1' / '0', repeated): how many of them were NOT at `want` */
static int run(int match, const char *pat, int players, int n, int ms, int want) { int w = 0; const char *c = pat; for (int i = 0; i < n; i++) { w += step(match, *c == '1', players, ms) != want; if (!*++c) c = pat; } return w; }
static void ok(const char *what, int good) { printf("%s: %s\n", good ? "ok" : "FAIL", what); bad += !good; }
int main(void) {
    now = 100000;
    ok("the select: the list", !run(0, "0", 2, 300, 16, PING_LIST));
    ok("a lone picture with compute there: still the list", !run(0, "1000000000000000000000000000000000000000", 2, 400, 16, PING_LIST));
    ok("a match loads: nothing drawn", !run(1, "0", 2, 600, 16, PING_HIDE));
    ok("the fight is seen within its first second", run(1, "10", 2, 100, 10, PING_FIGHT) < 65);
    ok("100 Hz, pictures shown again: never moves", !run(1, "1011010110", 2, 6000, 10, PING_FIGHT));
    ok("one in ten without compute: never moves", !run(1, "1111111110", 2, 6000, 16, PING_FIGHT));
    ok("a hitch of 900 ms: never moves", step(1, 0, 2, 900) == PING_FIGHT && step(1, 1, 2, 16) == PING_FIGHT);
    ok("a pause of 20 s: never moves", !run(1, "0", 2, 1200, 16, PING_FIGHT));
    ok("the players' number lost for a moment: never moves", !run(1, "1", 0, 30, 16, PING_FIGHT));
    ok("the match over, its pictures still there: nothing drawn, never the list", !run(0, "10", 2, 300, 16, PING_HIDE));
    int away = run(0, "0", 2, 400, 16, PING_LIST);
    ok("back in the room: the list, some 3 s later", away > 170 && away < 200);
    run(1, "0", 2, 100, 16, PING_HIDE); run(1, "1", 2, 100, 16, PING_FIGHT);
    ok("the next match: at its place again", !run(1, "110", 2, 600, 16, PING_FIGHT));
    ok("the next one right after it: nothing until its own fight", step(0, 1, 2, 16) == PING_HIDE && step(1, 1, 2, 16) == PING_HIDE);
    run(0, "0", 2, 600, 16, PING_LIST); run(0, "1", 2, 40, 16, PING_LIST);
    ok("a room's fight on the game's own netcode: at the icons, 2 s without compute held", !run(0, "110", 2, 600, 16, PING_FIGHT) && !run(0, "0", 2, 125, 16, PING_FIGHT));
    ok("four players: the list", !run(0, "110", 4, 600, 16, PING_LIST));
    return bad != 0;
}
'''
cc = os.environ.get('RECOMP_CLANG') or shutil.which('clang') or shutil.which('cc') or r'C:\llvm-9.0.0\bin\clang.exe'
with tempfile.TemporaryDirectory() as t:
    src, exe = os.path.join(t, 't.c'), os.path.join(t, 't.exe')
    open(src, 'w').write(C)
    subprocess.check_call([cc, '-O1', '-Wall', '-I', os.path.join(R, 'runtime'), '-o', exe, src])
    x = subprocess.run([exe]).returncode
print('ALL PING PLACE TESTS PASSED' if not x else 'FAILED')
sys.exit(x)
