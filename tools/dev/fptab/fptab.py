"""The floating point and vector instructions of the game, one at a time, alike on every system? (fptab.c)

  fptab.py words <build folder> <words.txt>     the instructions main and the modules use, each form once (registers put in order)
  fptab.py win <words.txt> <folder>             this Windows PC: our compiler and clang, main's way and the modules'; the expected files
  fptab.py kits <words.txt> <folder>            after win: fptab-linux.zip and fptab-mac.zip there (each: one command, nothing of the game)
"""
import glob
import hashlib
import json
import os
import struct
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..', '..'))
RUNTIME = os.path.join(ROOT, 'runtime')
sys.path[:0] = [os.path.join(ROOT, 'tools', 'occ'), os.path.join(ROOT, 'tools', 'lifter')]
BASE = {'main': 0x7100000000, 'nro': 0x7190000000}
HEADERS = ('runtime.h', 'fpexact.h', 'neon.h', 'neon_fast.h', 'neon_vec.h')         # what runtime.h reads


def bits(w, a, b):
    return w >> b & ((1 << (a - b + 1)) - 1)


def fields(w):
    """the register fields of a word: [(place, width)] read, and whether bits 0-4 are a destination"""
    rn, rm, ra, rd = True, False, False, True
    if w & 0x5F000000 == 0x1F000000:
        rm = ra = True
    elif w & 0x5F200000 == 0x1E200000 and not w >> 28 & 0 and w & 0x1F000000 == 0x1E000000 and not w >> 30 & 1:
        lo = w >> 10 & 3
        if lo == 1:
            rm, rd = True, False
        elif lo in (2, 3):
            rm = True
        elif w >> 10 & 15 == 8:
            rm, rd = not w >> 3 & 1, False
        elif w >> 10 & 7 == 4:
            rn = False
        elif w >> 10 & 63 == 0:
            rn, rd = (w >> 5 & 31) != 31, (w & 31) != 31
    elif w & 0x5F200000 == 0x1E000000 and not w >> 30 & 1:
        rn, rd = (w >> 5 & 31) != 31, (w & 31) != 31
    elif w & 0x1F000000 in (0x0F000000,) or w & 0x5F000000 == 0x5F000000:
        if w >> 10 & 1:
            rn = w >> 19 & 15 != 0
        else:
            rm = 'element'
    elif w >> 21 & 1:
        rm = bool(w >> 10 & 1) or w >> 10 & 3 == 0
    else:
        rm = not w >> 15 & 1 and not (w >> 10 & 1 and not w & 0x20000000) or bool(w >> 15 & 1)
        if w >> 10 & 1 and not w >> 15 & 1 and not (w >> 29 & 1 and w >> 10 & 1 == 0):
            rm = False                                         # dup, ins, umov: the place
            rn, rd = (w >> 5 & 31) != 31, (w & 31) != 31
    return rn, rm, ra, rd


def shape(w):
    """the word with its registers put in order: n 1, m 6, a 7, d 0, those that are the same register kept so"""
    rn, rm, ra, rd = fields(w)
    new = {}
    if rn:
        new[w >> 5 & 31] = 1
        w0 = w & ~(31 << 5) | 1 << 5
    else:
        w0 = w
    if rm == 'element':
        half = w >> 22 & 3 == 1
        m = w >> 16 & 15 | (0 if half else (w >> 16 & 16))
        new.setdefault(m, 6)
        w0 = w0 & ~(15 << 16) & (0xFFFFFFFF if half else ~(1 << 20)) | new[m] << 16
    elif rm:
        new.setdefault(w >> 16 & 31, 6)
        w0 = w0 & ~(31 << 16) | new[w >> 16 & 31] << 16
    if ra:
        new.setdefault(w >> 10 & 31, 7)
        w0 = w0 & ~(31 << 10) | new[w >> 10 & 31] << 10
    if rd:
        w0 = w0 & ~31 | new.get(w & 31, 0)
    return w0


def lifter(folder=None):
    if folder:
        os.environ['RECOMP_BIN'] = folder
    import recomp
    return recomp


def words(build, out):
    import numpy as np
    R = lifter(glob.glob(os.path.join(build, 'binaries', '*', 'main.elf'))[0].rsplit(os.sep, 1)[0])
    texts = [R.IMG[R.FILE_OFF:R.FILE_OFF + (R.TEXT_SIZE & ~3)]]
    for p in sorted(glob.glob(os.path.join(build, 'work', 'ro_study', 'nro', '*.nro'))):
        with open(p, 'rb') as f:
            b = f.read()
        texts.append(b[0x80:struct.unpack_from('<I', b, 0x24)[0] & ~3])
    seen, n = set(), 0
    for i, t in enumerate(texts):
        w = np.unique(np.frombuffer(t, '<u4'))
        w = w[(w >> 25 & 7) == 7]
        seen |= {shape(int(x)) for x in w.tolist()}
    import occ
    good = []
    for w in sorted(seen):
        t = occ.statement(R, w)
        if t and occ.describe(t)[0] == 0 and 'c->x[31]' not in t:
            good.append(w)
    with open(out, 'w') as f:
        f.write('\n'.join('%08x' % w for w in good) + '\n')
    print('%d modules; %d forms, %d known to the lifter' % (len(texts), len(seen), len(good)))


def bodies(R, ws):
    """each form as a function: its words, without the return. The flags are not in the context when a function starts or ends, so
    they are made (cmp x2, x1) and read (x0 = N Z C V, by way of x3-x6) in it"""
    import occ
    out = []
    for w in ws:
        _kind, _r, _w, reads, writes = occ.describe(occ.statement(R, w))
        b = ([0xEB01005F] if reads else []) + [w]
        if writes:
            b += [0x9A9F07E0 | (cond ^ 1) << 12 | 3 + i for i, cond in enumerate((4, 0, 2, 6))]            # cset x3, mi ...
            b += [0xAA000000 | (4 + i) << 16 | (1 + i) << 10 | (0 if i else 3) << 5 for i in range(3)]     # orr x0, x3, x4, lsl 1 ...
        out.append(b)
    return out


def places(bs):
    out, at = [], 0
    for b in bs:
        out.append((at, 4 * len(b) + 4))
        at += 4 * len(b) + 4
    return out


def table_c(ws, at, base):
    f = ['f_%x' % (base + a) for a, _z in at]
    return '#include "runtime.h"\n' + ''.join('void %s(Ctx *);\n' % n for n in f) + \
        'extern const uint32_t tab_word[]; const uint32_t tab_word[] = {%s};\n' % ','.join('0x%08x' % w for w in ws) + \
        'extern void (*const tab_fn[])(Ctx *); void (*const tab_fn[])(Ctx *) = {%s};\n' % ','.join(f) + \
        'extern const int tab_n; const int tab_n = %d;\nextern const char tab_name[]; const char tab_name[] = TAB_NAME;\n' % len(ws)


def code_c(R, bs, at, base):
    import occ
    return '#include "runtime.h"\n' + ''.join('void f_%x(Ctx *c) { %s }\n' % (base + a, ' '.join('{ %s }' % occ.statement(R, w) for w in b))
                                              for b, (a, _z) in zip(bs, at))


def image(bs):
    return b''.join(struct.pack('<%dI' % (len(b) + 1), *b, 0xD65F03C0) for b in bs)


def run(cmd, **k):
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', **k)
    if r.returncode:
        raise SystemExit('%s\n%s' % (' '.join(cmd)[:300], (r.stdout + r.stderr)[-3000:]))
    return r.stdout


def put(path, text):
    with open(path, 'w', newline='\n') as f:
        f.write(text)
    return path


def win(wordfile, folder):
    import occ
    R = lifter()
    ws = [int(x, 16) for x in open(wordfile).read().split()]
    os.makedirs(folder, exist_ok=True)
    at = lambda n: os.path.join(folder, n)  # noqa: E731
    bs, done = bodies(R, ws), []
    at_, img = places(bs), image(bs)
    print('%d instructions, %d of them with their flags' % (len(ws), sum(len(b) > 1 for b in bs)))
    for kind in ('main', 'nro'):
        base, main = BASE[kind], kind == 'main'
        flags = occ.cflags(main)
        funcs = [(a, z, occ.PLAIN) for a, z in at_]
        m = occ.Module(img, base, funcs, [f[0] for f in funcs], [], R, main, kind, tables=[])
        ok, left, stats = m.compile(funcs, at('occ_%s.o' % kind))
        print('%s: our compiler: %d done, %d left; %s' % (kind, len(ok), len(left), stats))
        if left:
            raise SystemExit('left: %s' % list(left)[:10])
        put(at('help_%s.c' % kind), m.helpers_c())
        run([occ.CLANG, '-c', occ.HELPER_OPT, *flags, '-I', RUNTIME, at('help_%s.c' % kind), '-o', at('help_%s.o' % kind)])
        put(at('code_%s.c' % kind), code_c(R, bs, at_, base))
        put(at('tab_%s.c' % kind), table_c(ws, at_, base))
        ways = {'occ': [at('occ_%s.o' % kind), at('help_%s.o' % kind)]}
        for o in ('-O0', '-O1', '-O2'):
            run([occ.CLANG, '-c', o, *flags, '-I', RUNTIME, at('code_%s.c' % kind), '-o', at('code_%s%s.o' % (kind, o))])
            ways['clang' + o] = [at('code_%s%s.o' % (kind, o))]
        for way, objs in ways.items():
            name = 'windows-%s-%s' % (kind, way)
            exe = at(name + '.exe')
            run([occ.CLANG, '-O1', *flags, '-DTAB_NAME="%s"' % name, '-I', RUNTIME, at('tab_%s.c' % kind), os.path.join(HERE, 'fptab.c'), *objs, '-o', exe])
            done.append((kind, way, exe))
    for kind, way, exe in done:
        ref = at('expected-%s.bin' % kind)
        if way == 'occ':
            print(run([exe, 'run', ref]).strip())
        for old in ([], ['oldcpu']):
            r = subprocess.run([exe, 'cmp', exe[:-4] + '.bin' + ''.join(old), ref, exe[:-4] + '.diff' + ''.join(old), *old], capture_output=True, text=True)
            print(''.join(old), r.stdout.strip())
            if r.returncode not in (0, 1):
                print('exit', r.returncode, r.stderr[-500:])
    looks(folder)


OUT = 6                                 # fptab.c's Out, in 64-bit words


def read_diff(p):
    """a .diff file (fptab.c's cmp): {instruction: (groups of 64 inputs that differ, the inputs' numbers, their results)}"""
    import numpy as np
    raw, at, r = np.fromfile(p, '<u8'), 0, {}
    while at < len(raw):
        w, m, n = int(raw[at]) >> 32, int(raw[at + 1]) & 0xFFFFFFFF, int(raw[at + 1]) >> 32
        b = raw[at + 2:at + 2 + m * (1 + 64 * OUT)].reshape(m, -1)
        r[w] = n, (b[:, :1] * 64 + np.arange(64, dtype='<u8')).ravel(), b[:, 1:].reshape(-1, OUT)
        at += 2 + m * (1 + 64 * OUT)
    return r


def look(a, b):
    """two .diff files of the same table, one compared with the other's hashes: what differs, NaNs or numbers"""
    import numpy as np
    A, B, out = read_diff(a), read_diff(b), []
    for w in sorted(set(A) | set(B)):
        if w not in A or w not in B:
            out.append('%08x only in one' % w)
            continue
        (n, at, x), (_n, at2, y) = A[w], B[w]
        assert (at == at2).all()
        d = x != y
        nan64 = lambda v: (v & 0x7FFFFFFFFFFFFFFF) > 0x7FF0000000000000  # noqa: E731
        x4, y4 = x[:, :4].copy().view('<u4'), y[:, :4].copy().view('<u4')
        d4, nan = x4 != y4, lambda v: (v & 0x7FFFFFFF) > 0x7F800000  # noqa: E731
        ok4 = ~d4 | nan(x4) & nan(y4)
        ok8 = ~d[:, :4] | nan64(x[:, :4]) & nan64(y[:, :4])
        fine = (ok4.all(axis=1) | ok8.all(axis=1)) & ~d[:, 4:].any(axis=1)
        some, bad = int(d.any(axis=1).sum()), int((d.any(axis=1) & ~fine).sum())
        t = ''
        if bad:
            i = int(np.flatnonzero(d.any(axis=1) & ~fine)[0])
            t = '; input %d: %s / %s' % (at[i], ' '.join('%016x' % v for v in x[i]), ' '.join('%016x' % v for v in y[i]))
        out.append('%08x %d of 512 groups differ; of %d inputs looked at %d differ, %d of them not only in which NaN%s' % (w, n, len(x), some, bad, t))
    return out


def looks(folder):
    at = lambda n: os.path.join(folder, n)  # noqa: E731
    for kind in ('main', 'nro'):
        occ_ = at('windows-%s-occ' % kind)
        for way, old in [('clang' + o, x) for o in ('-O0', '-O1', '-O2') for x in ('', 'oldcpu')] + [('occ', 'oldcpu')]:
            exe = at('windows-%s-%s' % (kind, way))
            if not os.path.getsize(exe + '.diff' + old):
                continue
            subprocess.run([occ_ + '.exe', 'cmp', at('x.bin'), exe + '.bin' + old, at('x.diff')], capture_output=True)
            t = look(exe + '.diff' + old, at('x.diff'))
            print('%s %s %s against our compiler: %d instructions\n  %s' % (kind, way, old, len(t), '\n  '.join(t)))


LINUX = """#!/bin/sh
# sh run.sh [clang]     every instruction against Windows' results: ~1 minute, one core at a time; send back result-linux.zip
cd "$(dirname "$0")" || exit 1
CC=${1:-clang}; P="-w -ffp-contract=off -fno-strict-aliasing -DR1_MARK -fPIC -include runtime/plat/plat_pre.h -Iruntime"
VEC="-DR1_GAMEDLL -DRECOMP_NEON_VEC -DRECOMP_NEON_EST"
mkdir -p out; { uname -srm; grep -m1 'model name' /proc/cpuinfo; $CC --version | head -1; } > out/log.txt
way() {   # name, main or nro, what is compiled how
    n=$1; k=$2; shift 2
    $CC $P "$@" -c code_$k.c -o out/$n.o && $CC $P "$@" -O1 -DTAB_NAME="\\"linux-$n\\"" tab_$k.c fptab.c out/$n.o -lm -o out/$n || { echo "$n: did not compile" >> out/log.txt; return; }
    out/$n cmp out/$n.bin expected-$k.bin out/$n.diff >> out/log.txt 2>&1; echo "$n: exit $?" >> out/log.txt
    out/$n cmp out/$n.binoldcpu expected-$k.bin out/$n.diffoldcpu oldcpu >> out/log.txt 2>&1; echo "$n, no FMA3: exit $?" >> out/log.txt
}
for o in O0 O1 O2; do way main-vec-$o main $VEC -$o; way nro-$o nro -$o; done
way main-old-O1 main -DR1_GAMEDLL -O1
python3 -c "import shutil,glob,zipfile; z=zipfile.ZipFile('result-linux.zip','w',zipfile.ZIP_DEFLATED); [z.write(f) for f in glob.glob('out/*.txt')+glob.glob('out/*.bin*')+glob.glob('out/*.diff*')]" 
grep -v '^  ' out/log.txt
"""

MAC = '''"""python3 run.py     every instruction against Windows' results: ~1 minute; send back result-mac.zip"""
import json, os, platform, subprocess, sys, zipfile
HERE = os.path.dirname(os.path.abspath(__file__))
os.chdir(HERE)
sys.path.insert(0, os.path.join(HERE, 'mac'))
import occ_arena
CC = os.environ.get('RECOMP_CLANG', 'clang')
PLAT = ['-fPIC', '-fvisibility=hidden', '-include', 'runtime/plat/plat_pre.h', '-mmacosx-version-min=14.4']
FLAGS = ['-w', '-fno-strict-aliasing', '-ffp-contract=off', '-Iruntime'] + PLAT
os.makedirs('out', exist_ok=True)
log = open('out/log.txt', 'w')


def say(*a):
    print(*a, flush=True)
    print(*a, file=log, flush=True)


def run(cmd, ok=(0,)):
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace')
    if r.returncode not in ok:
        say(' '.join(cmd)[:300], 'exit', r.returncode, (r.stdout + r.stderr)[-3000:])
    return r


say(platform.platform(), run(['sysctl', '-n', 'machdep.cpu.brand_string']).stdout.strip(), run([CC, '--version']).stdout.split('\\n')[0])
places = json.load(open('places.json'))
img = open('image.bin', 'rb').read()
with open('out/pool.s', 'w') as f:
    f.write('.globl _occ_hook_pool\\n.text\\n.p2align 14\\n_occ_hook_pool: .space 0x80000\\n.subsections_via_symbols\\n')
run([CC, '-c', '-mmacosx-version-min=14.4', 'out/pool.s', '-o', 'out/pool.o'])


def way(name, kind, objs):
    exe = 'out/' + name
    if run([CC, *FLAGS, '-O1', '-DTAB_NAME="mac-%s"' % name, 'tab_%s.c' % kind, 'fptab.c', *objs, '-o', exe]).returncode:
        return
    r = run([exe, 'cmp', exe + '.bin', 'expected-%s.bin' % kind, exe + '.diff'], ok=(0, 1))
    print(r.stdout, file=log)
    say(name, 'exit', r.returncode, (r.stdout.strip().split('\\n') or [''])[-1])


for kind, base in (('main', 0x7100000000), ('nro', 0x7190000000)):
    for vec in ((1, 0) if kind == 'main' else (0,)):
        name = '%s-occ%s' % (kind, '-vecnan' * vec)
        m = occ_arena.Module(img, base, [tuple(p) for p in places], [], [], [], [], lambda w: True, folder='out')
        m.vecnan = vec
        done, left, stats = m.compile(m.every, 'out/%s.o' % name)
        say(name, len(done), 'done', len(left), 'left', stats)
        if left:
            say({hex(a): w for a, w in left.items()})
            continue
        way(name, kind, ['out/%s.o' % name, 'out/pool.o'])
    for o in ('O1', 'O2'):
        name = '%s-clang-%s' % (kind, o)
        if not run([CC, *FLAGS, '-' + o, '-c', 'code_%s.c' % kind, '-o', 'out/%s.o' % name]).returncode:
            way(name, kind, ['out/%s.o' % name])
log.close()
with zipfile.ZipFile('result-mac.zip', 'w', zipfile.ZIP_DEFLATED) as z:
    for f in sorted(os.listdir('out')):
        if f.endswith(('.txt', '.bin', '.diff')):
            z.write('out/' + f)
'''


def kits(wordfile, folder):
    if os.environ.get('RECOMP_TARGET') != 'macos':             # (the lifter's C for macOS is another in places: a run of its own)
        subprocess.run([sys.executable, '-B', os.path.abspath(__file__), 'kits', wordfile, folder], check=True, env=dict(os.environ, RECOMP_TARGET='macos'))
    mac = os.environ.get('RECOMP_TARGET') == 'macos'
    R = lifter()
    ws = [int(x, 16) for x in open(wordfile).read().split()]
    bs = bodies(R, ws)
    at_ = places(bs)
    files = {'fptab.c': open(os.path.join(HERE, 'fptab.c'), 'rb').read()}
    for n in HEADERS + ('plat/plat_pre.h',):
        files['runtime/' + n] = open(os.path.join(RUNTIME, n), 'rb').read()
    for kind, base in BASE.items():
        files['code_%s.c' % kind] = code_c(R, bs, at_, base).encode()
        files['tab_%s.c' % kind] = table_c(ws, at_, base).encode()
        files['expected-%s.bin' % kind] = open(os.path.join(folder, 'expected-%s.bin' % kind), 'rb').read()
    if mac:
        files.update({'run.py': MAC.encode(), 'image.bin': image(bs), 'places.json': json.dumps(at_).encode()})
        for n in ('occ_arena.py', 'occ_arm.c', 'occ_macho.h', 'jump_tables.py'):
            files['mac/' + n] = open(os.path.join(ROOT, 'tools', 'mac', n), 'rb').read()
    else:
        files['run.sh'] = LINUX.encode()
    out = os.path.join(folder, 'fptab-%s.zip' % ('mac' if mac else 'linux'))
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        for n, b in sorted(files.items()):
            z.writestr('fptab/' + n, b.replace(b'\r\n', b'\n') if n.endswith(('.c', '.h', '.py', '.sh', '.inc')) else b)
    print(out, len(files), 'files', os.path.getsize(out), hashlib.sha256(open(out, 'rb').read()).hexdigest())


if __name__ == '__main__':
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    {'words': words, 'win': win, 'kits': kits}[sys.argv[1]](sys.argv[2], sys.argv[3])
