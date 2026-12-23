#!/usr/bin/env python3
"""A game built with RECOMP_OCC=1 and one built without it refuse each other: runtime/game_code.c and the handshake's own check (hs_check,
cut out of runtime/rb_net.c) with code DLLs made by build.py game_code_object. No game is started.

Usage: test_occ_pair.py --off WORK [--off WORK2 ...] --on WORK3     work folders laid out by scripts/setup.py; the build's environment is set"""
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
HARNESS = r'''
#include <stdint.h>
#include "%(rt)s/game_code.c"
enum { RBH_PROTO = 6 };
typedef struct { uint8_t type, proto; int16_t game_build; } RbhMsg;
static int g_game_build = 7; static char g_hs_peer_code[48];
static int code_check_on(void) { return 1; }
int game_xver_with(int o) { return 0; }
const char *game_build_label(int b) { return "x"; }
%(check)s
int main(int n, char **a) {      /* own DLL, the other game's code */
    if (!LoadLibraryA(a[1])) { printf("not loaded\n"); return 9; }
    RbhMsg m = {0, RBH_PROTO, 7}; char why[200] = "";
    if (n < 3) { printf("CODE %%s %%d\n", game_code(), game_code_dll_ok()); return 0; }
    snprintf(g_hs_peer_code, sizeof g_hs_peer_code, "%%s", a[2]);
    int ok = hs_check(&m, why, sizeof why);
    printf("%%s %%s\n", ok ? "PLAYS" : "REFUSED", why);
    return 0;
}
'''


def main():
    pairs = [(sys.argv[i], sys.argv[i + 1]) for i in range(1, len(sys.argv) - 1, 2)]
    clang, lld = os.environ['RECOMP_CLANG'], os.path.join(os.path.dirname(os.environ['RECOMP_CLANG']), 'lld-link.exe')
    runtime = os.path.normpath(os.path.join(HERE, '..', '..', 'runtime')).replace('\\', '/')
    with open(runtime + '/rb_net.c', encoding='utf-8') as f:
        check = re.search(r'^static int hs_check\(.*?^}\n', f.read(), re.M | re.S).group(0)
    bad = 0
    with tempfile.TemporaryDirectory() as tmp:
        sys.path.insert(0, os.path.join(HERE, '..', 'lifter'))
        import game_code
        src, exe = os.path.join(tmp, 'pair.c'), os.path.join(tmp, 'pair.exe')
        with open(src, 'w', encoding='utf-8') as f:
            f.write(HARNESS % {'rt': runtime, 'check': check})
        subprocess.run([clang, '-O1', '-w', '-DSSBU_EXE_CODE="%s"' % game_code.exe_part(runtime), '-DSSBU_DLL_WANT="%s"' % game_code.dll_part(os.path.abspath(pairs[0][1])), src, '-o', exe], check=True)
        games = []
        for k, (kind, work) in enumerate(pairs):
            d = os.path.join(tmp, str(k))
            os.makedirs(d)
            env = dict(os.environ, RECOMP_OCC='1' if kind == '--on' else '0')
            subprocess.run([sys.executable, '-c', 'import build, sys; sys.exit(build.game_code_object(sys.argv[1]) is None)', d], cwd=work, env=env, check=True)
            dll = os.path.join(d, 'ssbu_game_r1.dll')
            subprocess.run([lld, '-dll', '-noentry', '-nodefaultlib', '-machine:x64', '-out:' + dll, os.path.join(d, 'game_code_dll.obj')], check=True)
            code = subprocess.run([exe, dll], capture_output=True, text=True).stdout.split('CODE ')[1].split()
            games.append((kind, dll, code[0]))
            print('%-5s %s   the exe %s this DLL   %s' % (kind[2:], code[0], 'takes' if code[1] == '1' else 'REFUSES', work))
            bad += code[1] != '1'
        for a in games:
            for b in games:
                out = subprocess.run([exe, a[1], b[2]], capture_output=True, text=True).stdout.splitlines()[-1]
                good = out.startswith('PLAYS' if a[0] == b[0] else 'REFUSED different game files')
                bad += not good
                print('%s %-3s with %-3s: %s' % ('ok   ' if good else 'WRONG', a[0][2:], b[0][2:], out[:140]))
    print('%d wrong' % bad)
    return bad > 0


if __name__ == '__main__':
    sys.exit(main())
