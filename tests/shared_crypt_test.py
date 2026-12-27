"""OpenSmash's "Save disk space": its game data stays in the player's own encrypted file and dump\\modules\\romfs.crypt lists the
encrypted bytes. Arena reads through it: scripts/shared_gamedata.py (RomImage), tools/nro/arc_file.py (data.arcl, magic SSBUARCK)
and runtime/arclink.c. Made-up files and a made-up key only, in a new folder of %TEMP%; no game runs.

    python tests/shared_crypt_test.py [clang.exe]        (with clang: runtime/arclink.c is built alone and read against Python)
"""
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [os.path.join(REPO, 'scripts'), os.path.join(REPO, 'tools', 'nro')]
import arc_file  # noqa: E402
import shared_gamedata as sg  # noqa: E402
from Crypto.Cipher import AES  # noqa: E402

KEY, CTR = bytes(range(16)), bytes(range(0x80, 0x88))
MAIN = r'''
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int ends_with_i(const char *s, const char *t) { size_t a = strlen(s), b = strlen(t); return a >= b && !_stricmp(s + a - b, t); }
void r1_wrote(uint64_t a, uint64_t n) { (void)a; (void)n; }
void r1_read_retry_note(void) {}
#include "arclink.c"
/* what the calls before left on the stack: the key, its text or a round key there would go out with a crash report */
#define DEEP 200000
__attribute__((noinline)) static void paint(void) { volatile char b[DEEP]; for (int i = 0; i < DEEP; i++) b[i] = 0x5a; }
__attribute__((noinline)) static int found(const char *what) {
    volatile char b[DEEP]; static const char hex[] = "0123456789abcdef"; int hits = 0;
    for (int k = 0; k < 23; k++) {                                       /* 11 round keys, their halves (a register pushed), the text's halves */
        uint8_t w[16]; int len = 8;
        if (k < 22) memcpy(w, g_arcl.crypt[0].rk[k / 2] + 8 * (k & 1), 8);
        else for (int i = 0; i < 4; i++) { w[2 * i] = hex[g_arcl.crypt[0].rk[0][i] >> 4]; w[2 * i + 1] = hex[g_arcl.crypt[0].rk[0][i] & 15]; }
        for (int i = 0; i + len <= DEEP - 512; i++) { int j = 0; while (j < len && (uint8_t)b[i + j] == w[j]) j++; if (j == len) { hits++; break; } }
        SecureZeroMemory(w, sizeof w);
    }
    if (hits) printf("KEY ON THE STACK after %s: %d of its 23 pieces\n", what, hits);
    return hits;
}
int main(int c, char **v) {                 /* DIR LIST OUT: every "<off> <size>" of LIST read and written to OUT */
    int left = 0; static char some[70000];
    paint(); if (arcl_load(v[1]) != 1) return 3; left += found("the load");
    if (g_arcl.ncrypt) for (uint32_t i = 0; i < g_arcl.n; i++) if (g_arcl.r[i].src == g_arcl.crypt[0].src) { paint(); arcl_pread(g_arcl.r[i].off + 5, some, sizeof some); left += found("a read"); break; }
    if (!left) printf("no key on the stack\n");
    FILE *l = fopen(v[2], "r"), *o = fopen(v[3], "wb"); unsigned long long a, n;
    while (fscanf(l, "%llu %llu", &a, &n) == 2) { char *b = malloc((size_t)n + 1); uint64_t g = arcl_pread(a, b, n); fwrite(b, 1, (size_t)g, o); free(b); }
    fclose(o); return 0;
}
'''
fails = 0


def check(what, ok):
    global fails
    print('%s %s' % ('ok  ' if ok else 'FAIL', what))
    fails += not ok


def write(p, b):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'wb') as f:
        f.write(b)


def enc(data, lo, hi, nca):
    """data with [lo, hi) encrypted as in an NCA that starts at nca: block by block, written apart from arc_file.decrypt"""
    out = bytearray(data)
    ecb = AES.new(KEY, AES.MODE_ECB)
    for b in range((lo - nca) // 16, (hi - nca + 15) // 16):
        k = ecb.encrypt(CTR + struct.pack('>Q', b))
        for i in range(16):
            o = nca + b * 16 + i
            if lo <= o < hi:
                out[o] ^= k[i]
    return bytes(out)


def main():
    global fails
    rnd = random.Random(5)
    base = tempfile.mkdtemp(prefix='ssbu_shared_crypt_')
    try:
        mod = os.path.join(base, 'os', 'dump', 'modules')
        write(os.path.join(base, 'os', 'tools', 'install_windowsmash.ps1'), b'# made up\n')
        game = os.path.join(base, 'My games', 'game.xci')
        upd = os.path.join(mod, 'update.nca')
        crypt = os.path.join(mod, 'romfs.crypt')
        A = struct.pack('<10Q', 0x50, 0, 0, 0x50, 0x40, 0, 0, 0x90, 0x40, 0x100) + rnd.randbytes(0x20000)
        plain = rnd.randbytes(0x230) + A                     # the image starts at 0x230 of the file, the NCA at 0x200
        lo, hi, nca = 0x210, 0x15003, 0x200
        write(game, enc(plain, lo, hi, nca))
        U = rnd.randbytes(0x9000)
        write(upd, U)
        line = '%s\t%d\t%d\t%d\t%s\t%s\n' % (game.replace('\\', '/').upper(), lo, hi, nca, KEY.hex(), CTR.hex())
        other = '%s\t0\t999\t0\t%s\t%s\n' % (os.path.join(base, 'gone.nca'), 'ff' * 16, 'ee' * 8)
        write(crypt, (other + line + line).encode())
        size = 0x1D000
        lay = [(0, 0, 0x230), (0x4001, 1, 0x101), (0x6007, 0, 0x230 + 0x6007), (0x1C000, 0xFFFFFFFF, 0)]
        write(os.path.join(mod, 'layers.bin'), sg.LAYER_MAGIC + struct.pack('<QII', size, len(lay), 0) +
              b''.join(struct.pack('<QQII', at, off, src, 0) for at, src, off in lay))
        want = (A[:0x4001] + U[0x101:0x101 + 0x2006] + A[0x6007:0x1C000] + bytes(0x1000))
        cfg = os.path.join(mod, 'romfs.cfg')
        write(cfg, ('layered\n%s\n%s\n%s\n' % (os.path.join(mod, 'layers.bin'), game, upd)).encode())
        before = open(game, 'rb').read()

        img = sg.RomImage(os.path.join(base, 'os'))
        check('layered: the image is the decrypted one', img.read(0, size) == want)
        reads = [(rnd.randrange(size), rnd.choice((1, 15, 16, 17, 127, 128, 129, 5000))) for _ in range(400)] + [(0, size)]
        check('layered: 400 reads at any offset', all(img.read(o, min(n, size - o)) == want[o:o + n] for o, n in reads))
        d = os.path.join(base, 'arena', 'dump_shared', 'romfs')
        os.makedirs(d)
        write(os.path.join(os.path.dirname(d), 'shared_from.json'), b'{"checks": %d}' % sg.CHECKS_VERSION)
        arcl = os.path.join(d, 'data.arcl')
        ranges = [(o, n, so, arc_file.ZEROS if s == sg.LAYER_ZERO else s) for o, n, s, so in img.extents(0, size)]
        arc_file.write_arcl(arcl, size, img.paths, ranges, img.crypt)
        img.close()
        raw = open(arcl, 'rb').read()
        check('data.arcl: magic SSBUARCK, no key inside', raw[:8] == b'SSBUARCK' and KEY not in raw and KEY.hex().encode() not in raw)
        f = arc_file.ArclFile(arcl)
        check('data.arcl read by Python', f.read() == want and all(f.pread(o, n) == want[o:o + n] for o, n in reads))
        f.close()

        exe = None
        if len(sys.argv) > 1:
            src, exe = os.path.join(base, 'main.c'), os.path.join(base, 'main.exe')
            write(src, MAIN.encode())
            subprocess.run([sys.argv[1], '-O2', '-w', '-I', os.path.join(REPO, 'runtime'), src, '-o', exe], check=True)
            write(os.path.join(base, 'list.txt'), ''.join('%d %d\n' % r for r in reads).encode())

        def c_reads(**env):
            out = os.path.join(base, 'out.bin')
            r = subprocess.run([exe, d, os.path.join(base, 'list.txt'), out], capture_output=True, text=True, env=dict(os.environ, **env))
            return (open(out, 'rb').read() if r.returncode == 0 else None), r.stdout.strip()
        if exe:
            got, said = c_reads()
            check('data.arcl read by the runtime: %s' % said, got == b''.join(want[o:o + n] for o, n in reads))

            got, said = c_reads(SSBU_ROM_AES='0')
            check('  the same without the AES instructions: %s' % said[:90], got == b''.join(want[o:o + n] for o, n in reads) and 'without them' in said)
            check('  no key left on the stack, with the instructions and without', all('no key on the stack' in c_reads(**e)[1] for e in ({}, {'SSBU_ROM_AES': '0'})))

        def headed(*lines):
            b = ''.join(lines)
            return ('#romfs.crypt\t%d\t%08x\n' % (b.count('\n'), zlib.crc32(''.join(l.split('\t', 1)[1] + '\n' for l in b.splitlines()).encode()))) + b

        # as an update read in place: thousands of lines with keys and counters of their own, a header, a sample
        cuts = sorted(rnd.sample(range(lo // 16 + 1, hi // 16), 3000))
        cuts = [lo] + [c * 16 for c in cuts] + [hi]
        many, body = [], bytearray(plain)
        for a, b in zip(cuts, cuts[1:]):
            k, t = rnd.randbytes(16), rnd.randbytes(8)
            if rnd.random() < 0.1:
                continue                                  # (a part that is not encrypted)
            body[a:b] = arc_file.decrypt([(a, b, nca, k, t)], a, bytes(body[a:b]))
            many.append('%s\t%d\t%d\t%d\t%s\t%s\n' % (game, a, b, nca, k.hex(), t.hex()))
        first = open(game, 'rb').read()
        write(game, bytes(body))
        sample = '%s\t=\t100\t50\t0badcafe\n' % game
        rnd.shuffle(many)
        write(crypt, headed(sample, *many, other, many[0]).encode())
        arc_file.write_arcl(arcl, size, [game, upd], ranges, crypt)
        f = arc_file.ArclFile(arcl)
        check('%d lines, a header, a sample: read by Python' % len(many), f.read() == want and all(f.pread(o, n) == want[o:o + n] for o, n in reads))
        f.close()
        if exe:
            for env in ({}, {'SSBU_ROM_AES': '0'}):
                got, said = c_reads(**env)
                check('  by the runtime %s' % env, got == b''.join(want[o:o + n] for o, n in reads))
        write(game, first)

        def refused(what, body):
            write(crypt, body)
            arc_file.write_arcl(arcl, size, [game, upd], ranges, crypt)
            try:
                arc_file.ArclFile(arcl).close()
                ok = False
            except (OSError, ValueError):
                ok = True
            said = ''
            if ok and exe:
                got, said = c_reads()
                ok = got is None
            check('%s: refused by every reader. %s' % (what, said), ok)
        refused('romfs.crypt without this game', other.encode())
        refused('two different lines for the same part', (line + line.replace(KEY.hex(), 'ab' * 16)).encode())
        refused('one line lost under its header', headed(line, other).replace(other, '').encode())
        refused('one line changed under its header', headed(line, other).replace(KEY.hex(), 'ab' * 16).encode())
        write(crypt, (line + line.replace(KEY.hex(), 'ab' * 16)).encode())
        try:
            sg.RomImage(os.path.join(base, 'os')).close()
            check('two different lines: the installer refuses', False)
        except sg.NotUsable as e:
            check('two different lines: the installer refuses (%s)' % e, True)
        write(crypt, (line + other).encode())
        arc_file.write_arcl(arcl, size, [game, upd], ranges, crypt)
        write(crypt, (line + other + other).encode())
        check('OpenSmash wrote romfs.crypt again: the link is stale', bool(arc_file.arcl_problems(arcl)))
        if exe:
            got, said = c_reads()
            check('  the runtime too: %s' % said, got is None)

        # the plain form: "<file>" / "<offset>", the player's file outside the OpenSmash folder
        write(crypt, line.encode())
        write(cfg, ('%s\n%d\n' % (game, 0x230)).encode())
        img = sg.RomImage(os.path.join(base, 'os'))
        check('plain form in the encrypted file', img.read(0, len(A)) == A and img.crypt)
        img.close()
        check('the game file is unchanged', open(game, 'rb').read() == before)

        # without encryption: the old form
        arc_file.write_arcl(arcl, size, [upd], [(0, size, 0, arc_file.ZEROS)], None)
        check('no romfs.crypt: magic SSBUARCL as before', open(arcl, 'rb').read(8) == b'SSBUARCL')
    finally:
        shutil.rmtree(base, ignore_errors=True)
    print('%d failure(s)' % fails)
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
