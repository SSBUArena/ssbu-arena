"""occ_lift.py against a finished build's own lift: the lists of functions and landing pads, funcs.h, table.c, imports.c byte for
byte, the C of some functions in each module text for text, the import stubs against clang -O1's code.

    test_occ_lift.py --build DIR [--jobs 3] [--sample 40] [--modules main,...]        DIR: holds binaries/ and work/ of a build"""
import glob
import json
import os
import random
import re
import subprocess
import sys
import time
from concurrent.futures import ProcessPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..', '..')
sys.path[:0] = [HERE, os.path.join(ROOT, 'tools', 'lifter'), os.path.join(ROOT, 'tools', 'nro')]


def arg(name, default=None):
    return sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default


def text_of(obj):
    """{symbol: its bytes and relocations} of an object's functions."""
    import occ
    out = subprocess.run([os.path.join(os.path.dirname(occ.CLANG), 'llvm-objdump.exe'), '-d', '-r', '-no-leading-addr', obj], capture_output=True, text=True).stdout
    r, now = {}, None
    for l in out.splitlines():
        m = re.match(r'^(?:[0-9a-f]+ )?<?(\w+)>?:$', l)
        if m:
            now = r.setdefault(m.group(1), [])
        elif now is not None and l.strip() and 'Disassembly' not in l and not re.search(r'\bnop|int3', l):
            now.append(re.sub(r'^\s*[0-9a-f]+:\s*', '', re.sub(r'<.*?>', '', l)).strip())
    return r


def one(a):
    name, build, work, sample = a
    import occ
    import occ_lift
    t0, bad = time.time(), []
    entry = None
    if name == 'main':
        os.environ['RECOMP_BIN'] = os.path.dirname(glob.glob(os.path.join(build, 'binaries', '*', 'main.elf'))[0])
        gen = os.path.join(build, 'work', 'gen_eh_o2')
    else:
        entry = next(m for m in json.load(open(os.path.join(build, 'work', 'ro_study', 'nro_map.json'))) if m['name'] == name)
        gen = os.path.join(build, 'work', 'gen_nro_eh_o2', name)
    L, env = occ_lift.lifter_of(name, entry, os.path.join(build, 'work', 'ro_study'))
    if name == 'main':
        import recomp_eh
        eh = recomp_eh.parse_main_eh()
        if json.loads(json.dumps(eh)) != json.load(open(os.path.join(build, 'work', 'eh_main_tables.json'))):
            bad.append('exception tables')
        recomp_eh._eh = eh = (eh['pads'], set(eh['catchers']), eh['starts'])
    else:
        eh = L.eh_info()
    m = occ_lift.Module(name, L, env, eh)
    t1 = time.time()
    out = os.path.join(work, name)
    m.write_tables(out)
    for f in ('funcs.h', 'table.c', 'imports.c'):
        if open(os.path.join(out, f), 'rb').read() != open(os.path.join(gen, f), 'rb').read():
            bad.append(f)
        os.remove(os.path.join(out, f))
    rng = random.Random(name)
    some = sorted(rng.sample([c[0] for c in m.code], min(sample, len(m.code))) + rng.sample(sorted(m.stubs), min(6, len(m.stubs))))
    split = lambda t: {x.split('(', 1)[0].split()[-1]: x for x in re.split(r'\n\n(?=void )', t.rstrip('\n'))[1:]}
    n = 0
    for f, text in m.files(some).items():
        want = split(open(os.path.join(gen, f)).read())
        for k, v in split(text).items():
            n += 1
            if want.get(k) != v:
                bad.append('C of ' + k)
    # the stubs: clang's code for the lifter's C
    stubs, c, s = sorted(m.stubs), os.path.join(out, 'stubs.c'), os.path.join(out, 'stubs.S')
    if stubs:
        texts = {k: v for v in m.files(stubs).values() for k, v in split(v).items()}
        open(c, 'w').write('#include "runtime.h"\n#include "funcs.h"\n' + '\n'.join(texts.values()) + '\n')
        open(s, 'w').write(m.stubs_s())
        for src, o in ((c, 'c.obj'), (s, 's.obj')):
            subprocess.run([occ.CLANG, '-c', '-O1', *occ.cflags(name == 'main'), '-I', os.path.join(ROOT, 'runtime'), '-I', gen, src, '-o', os.path.join(out, o)], check=True)
        x, y = text_of(os.path.join(out, 'c.obj')), text_of(os.path.join(out, 's.obj'))
        if len(x) != len(stubs) or x != y:
            bad.append('stubs: %d of %d, %d differ, first %s' % (len(y), len(x), sum(x.get(k) != y.get(k) for k in x), next(((k, x[k], y.get(k)) for k in x if x[k] != y.get(k)), None)))
    for f in os.listdir(out):
        os.remove(os.path.join(out, f))
    os.rmdir(out)
    return name, len(m.functions), len(m.functions) - len(m.starts), len(m.resume), len(stubs), n, t1 - t0, bad


def main():
    build, work = os.path.abspath(arg('--build')), os.path.abspath(arg('--work'))
    names = ['main'] + [m['name'] for m in json.load(open(os.path.join(build, 'work', 'ro_study', 'nro_map.json')))]
    if arg('--modules'):
        names = arg('--modules').split(',')
    t0 = time.time()
    with ProcessPoolExecutor(int(arg('--jobs', '3'))) as pool:
        rows = list(pool.map(one, [(n, build, work, int(arg('--sample', '40'))) for n in names]))
    for r in rows:
        if r[-1]:
            print('WRONG %s: %s' % (r[0], r[-1][:6]))
    print('%d modules: %d functions, %d of them branch targets, %d landing pads, %d import stubs, C of %d functions; %d modules wrong; main found in %.1f s; %.0f s' % (
        len(rows), *(sum(r[i] for r in rows) for i in range(1, 6)), sum(bool(r[-1]) for r in rows), rows[0][6], time.time() - t0))
    return int(any(r[-1] for r in rows))


if __name__ == '__main__':
    sys.exit(main())
