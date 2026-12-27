"""The hot list of one game version carried over to another one whose main holds the same functions in the same order (13.0.4 -> 13.0.5, -> 13.0.2).

    port_hot.py --from-elf <13.0.4 main.elf> --to-elf <13.0.5 main.elf> --list hot/13.0.4.txt --out hot/13.0.5.txt [--to-funcs <13.0.5 lift>/funcs.h]

The two unwind tables pair 1:1, but for a few functions in one spot (pair; tools/competitive/coverage_port.py: the same pairing and the same compare). A function of the list goes to
the new address of the same place. A function whose code differs between the versions stays with clang, just as without the switch (the line
"main left"): the sweep of the old version says nothing about it. --to-funcs: every lifted function inside a changed one too, and each address
must be a function of the new lift. The script modules are the same files in both versions (setup.py's check of their sha256 decides at the
build): their lines are copied. Addresses only, no game content."""
import argparse
import bisect
import hashlib
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, '..', 'competitive'), os.path.join(HERE, '..', 'port')]


def code_sha(elf):
    """make_hot.py's name of main: the sha256 of its first executable segment"""
    d = open(elf, 'rb').read()
    off, = struct.unpack_from('<Q', d, 0x20)
    size, n = struct.unpack_from('<HH', d, 0x36)
    for i in range(n):
        t, flags, at, va, _, length, _, _ = struct.unpack_from('<IIQQQQQQ', d, off + i * size)
        if t == 1 and flags & 1:
            return hashlib.sha256(d[at:at + length]).hexdigest()
    sys.exit('no code in ' + elf)


def pair(old, new, same):
    """(old, new, the functions only the old one has, only the new one) with those of the same place side by side. One version may have a few more in one
    spot (13.0.4 has one more than 13.0.2): that spot is where the most functions are the same before and after it, and those few are left out of the pairs."""
    d = len(new) - len(old)
    if not d:
        return old, new, [], []
    if abs(d) > 8:
        sys.exit('%d / %d functions: no pairing' % (len(old), len(new)))
    n = min(len(old), len(new))
    before = [same(old[i], new[i]) for i in range(n)]
    after = [same(old[i - min(d, 0)], new[i + max(d, 0)]) for i in range(n)]
    at, best, have = 0, sum(after), sum(after)
    for i in range(n):                                   # the first i + 1 as they stand, the rest moved by d
        have += before[i] - after[i]
        if have > best:
            at, best = i + 1, have
    if d > 0:
        return old, new[:at] + new[at + d:], [], new[at:at + d]
    return old[:at] + old[at - d:], new, old[at:at - d], []


def carry(hot, left, old, new, changed, lifted=None):
    """hot, left: offsets in the old main; old, new: [(start, size)] of the paired functions; changed: their indexes. -> (hot, left) in the new main"""
    starts, spans = [s for s, _ in old], sorted((new[i][0], sum(new[i])) for i in changed)

    def there(a):
        i = bisect.bisect_right(starts, a) - 1
        if i < 0:
            sys.exit('%x: before the first function' % a)
        return i, new[i][0] + a - starts[i]

    def inside(a):
        i = bisect.bisect_right([s for s, _ in spans], a) - 1
        return i >= 0 and a < spans[i][1]
    a = {there(x)[1] for x in hot if there(x)[0] not in changed or x == starts[there(x)[0]]}
    b = {there(x)[1] for x in left if there(x)[0] not in changed} | {s for s, _ in spans}
    if lifted is not None:
        b = {x for x in b if x in lifted or not inside(x)} | {x for x in lifted if inside(x)}
        gone = (a | b) - lifted
        if gone:
            sys.exit('not functions of the new lift: ' + ' '.join('%x' % x for x in sorted(gone)[:8]))
    return a, b - a


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for n in ('--from-elf', '--to-elf', '--list', '--out'):
        ap.add_argument(n, required=True)
    ap.add_argument('--to-funcs')
    p = ap.parse_args()
    import coverage_port as cp
    import verify_build as vb
    ea, eb = vb.Elf(p.from_elf), vb.Elf(p.to_elf)
    old, new = sorted(vb.unwind_functions(ea).items()), sorted(vb.unwind_functions(eb).items())
    same = lambda x, y: x[1] == y[1] and [cp.norm(w) for w in cp.words(ea, *x)] == [cp.norm(w) for w in cp.words(eb, *y)]
    old, new, gone, extra = pair(old, new, same)
    changed = {i for i, (x, y) in enumerate(zip(old, new)) if not same(x, y)}
    rows = [l.split() for l in open(p.list) if l.strip() and l[0] != '#']
    part = lambda kind: next(({int(x, 16) for x in r[2:]} for r in rows if r[0] == 'main' and (r[1] == 'left') == kind), set())
    if next(r[1] for r in rows if r[0] == 'main' and r[1] != 'left') != code_sha(p.from_elf):
        sys.exit('%s was not made from %s' % (p.list, p.from_elf))
    lifted = None
    if p.to_funcs:
        lifted = {int(x, 16) - 0x7100000000 for x in re.findall(r'^void f_([0-9a-f]+)\(', open(p.to_funcs).read(), re.M)}
    keep = lambda xs: {x for x in xs if not any(s <= x < s + n for s, n in gone)}
    hot, left = carry(keep(part(False)), keep(part(True)), old, new, changed, lifted)
    left |= {s for s, _ in extra} - hot                 # a function the old version does not have: nothing was swept, clang
    name = os.path.splitext(os.path.basename(p.out))[0]
    with open(p.out, 'w', newline='\n') as f:
        f.write('# written by tools/occ/port_hot.py from %s: functions of SSBU %s that clang compiles; ours (occ_opt.c) does the others\n' % (os.path.basename(p.list), name))
        f.write(' '.join(['main', code_sha(p.to_elf)] + ['%x' % x for x in sorted(hot)]) + '\n')
        f.write(' '.join(['main', 'left'] + ['%x' % x for x in sorted(left)]) + '\n')
        f.writelines(' '.join(r) + '\n' for r in rows if r[0] != 'main')
    print('%d functions paired, %d only in the old version, %d only in the new one, %d changed; main: %d hot (%d before), %d left (%d before)%s' % (
        len(old), len(gone), len(extra), len(changed), len(hot), len(part(False)), len(left), len(part(True)), '' if lifted else '; NOT checked against a lift'))


if __name__ == '__main__':
    main()
