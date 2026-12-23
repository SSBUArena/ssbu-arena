"""Writes hot/<game version>.txt: the functions that stay with clang -O1, each module tied to the file they were found in.

    make_hot.py --build DIR --list list.txt [--list more.txt ...] [--left list.txt] --out hot/13.0.4.txt

--build: a finished build (binaries/, work/); --list: lines "<module> - <offset> <offset> ..." (hex), added up. To them come the
functions of the game's jemalloc that today's coverage list has: spromo.py's work on them (its default) needs their C.
--left: functions our compiler shall leave, compiled as without the switch (a line <module> left <offsets>). --list takes an earlier result too.
A line of the result: <module> <sha256 of main's code, or of the .nro> <offsets>. No game content: addresses only."""
import collections
import glob
import hashlib
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, '..', 'lifter'), os.path.join(HERE, '..', 'nro')]
JEMALLOC = (0x7103915000, 0x7103940000)


def main():
    arg = lambda k: [sys.argv[i + 1] for i, x in enumerate(sys.argv) if x == k]
    build, out = arg('--build')[0], arg('--out')[0]
    hot = collections.defaultdict(set)
    for f in arg('--list'):
        for line in open(f):
            p = line.split()
            if p and p[0] != '#' and p[1] != 'left':
                hot[p[0]].update(int(x, 16) for x in p[2:])
    left = collections.defaultdict(set)
    for f in arg('--left'):
        for line in open(f):
            p = line.split()
            if p:
                left[p[0]].update(int(x, 16) for x in p[2:])
    version = os.path.splitext(os.path.basename(out))[0]
    cov = [int(x, 16) for x in open(os.path.join(HERE, '..', 'lifter', 'coverage', version + '.txt')) if x.strip() and x[0] != '#']
    os.environ['RECOMP_BIN'] = os.path.dirname(glob.glob(os.path.join(build, 'binaries', version, 'main.elf'))[0])
    import recomp as L
    hot['main'].update(a - L.BASE for a in cov if JEMALLOC[0] <= a < JEMALLOC[1])
    hashes = {'main': hashlib.sha256(L.IMG[L.FILE_OFF:L.FILE_OFF + L.TEXT_SIZE]).hexdigest()}
    work, bases = os.path.join(build, 'work'), {'main': (L.BASE, os.path.join(build, 'work', 'gen_eh_o2'))}
    for m in json.load(open(os.path.join(work, 'ro_study', 'nro_map.json'))):
        hashes[m['name']] = m['sha256']
        bases[m['name']] = int(m['base'], 16), os.path.join(work, 'gen_nro_eh_o2', m['name'])
    for name in sorted(set(hot) - set(hashes)):
        print('no module of the build: %s (%d functions left out)' % (name, len(hot.pop(name))))
    lines, total = ['# written by tools/occ/make_hot.py: functions of SSBU %s that clang compiles; ours (occ_opt.c) does the others' % version], 0
    for name in sorted(hashes, key=lambda n: (n != 'main', n)):
        base, gen = bases[name]
        have = {int(x, 16) - base for x in re.findall(r'^void f_([0-9a-f]+)\(', open(os.path.join(gen, 'funcs.h')).read(), re.M)}
        gone = (hot[name] | left[name]) - have
        if gone:
            sys.exit('%s: not functions: %s' % (name, ' '.join('%x' % a for a in sorted(gone)[:8])))
        lines.append(' '.join([name, hashes[name]] + ['%x' % a for a in sorted(hot[name])]))
        total += len(hot[name])
        if left[name] - hot[name]:
            lines.append(' '.join([name, 'left'] + ['%x' % a for a in sorted(left[name] - hot[name])]))
    with open(out, 'w', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    print('%s: %d modules, %d functions, main %d; left as without the switch %d' % (out, len(hashes), total, len(hot['main']), sum(len(left[n] - hot[n]) for n in hashes)))


if __name__ == '__main__':
    main()
