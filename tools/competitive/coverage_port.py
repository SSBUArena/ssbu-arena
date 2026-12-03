"""The game's coverage list of one game build carried over to another build of the same game (13.0.4 -> 13.0.5).

    python tools/competitive/coverage_port.py --from-elf <13.0.4 main.elf> --to-elf <13.0.5 main.elf>
        --list tools/lifter/coverage/13.0.4.txt --from-funcs <13.0.4 lift>/funcs.h --to-funcs <13.0.5 lift>/funcs.h
        --out tools/lifter/coverage/13.0.5.txt

The two main.elf hold the same functions in the same order (their .eh_frame_hdr tables pair 1:1; 13.0.5 moved most of
them and changed a few dozen). An executed address of the old list goes to the new address of the same place: the start of
the old function that holds it (or the last one before it) moved by the same amount. Kept EXECUTED (never -O0), whatever
the old list says:
  - every lifted function of the new build inside a function whose code differs between the two builds (a different size,
    or different instructions once branch / page offsets are left out: also a changed constant);
  - every lifted function of the new build that is not the moved place of a lifted function of the old build.
So the new list only ever sends to -O0 code that is the same in both builds and that the coverage campaign never ran.
Writes addresses only (no game bytes). build_opt.coverage() still refuses a list that is not 98 % functions of the lift."""
import argparse
import bisect
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'port'))
import verify_build as vb  # noqa: E402

BASE = 0x7100000000
FN = re.compile(r'\b[fu]_([0-9a-f]+)\(Ctx')


def norm(w):
    """an instruction word with the parts a move changes (branch targets, page offsets) left out"""
    op = w & 0xfc000000
    if op in (0x94000000, 0x14000000):           # BL / B imm26
        return op
    if (w & 0x9f000000) in (0x90000000, 0x10000000):   # ADRP / ADR
        return w & 0x9f00001f
    if (w & 0xff800000) == 0x91000000:           # ADD imm (lo12)
        return w & 0xffc003ff
    if (w & 0x3b000000) == 0x39000000:           # LDR/STR unsigned imm (lo12 of a page)
        return w & 0xffc003ff
    if (w & 0x7e000000) == 0x34000000:           # CBZ/CBNZ
        return w & 0xff00001f
    if (w & 0xff000010) == 0x54000000:           # B.cond
        return w & 0xff00001f
    if (w & 0x7e000000) == 0x36000000:           # TBZ/TBNZ
        return w & 0xfff8001f
    if (w & 0x3b000000) == 0x18000000:           # LDR literal
        return w & 0xff00001f
    return w


def words(e, s, z):
    b = e.rd(s, z // 4 * 4)
    return [int.from_bytes(b[i:i + 4], 'little') for i in range(0, len(b), 4)]


def lifted(funcs_h):
    with open(funcs_h, encoding='latin-1') as f:
        return set(int(m.group(1), 16) for m in FN.finditer(f.read()))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--from-elf', required=True)
    ap.add_argument('--to-elf', required=True)
    ap.add_argument('--list', required=True, help='the coverage list of the --from-elf build')
    ap.add_argument('--from-funcs', required=True, help='funcs.h of a lift of the --from-elf build (gen_eh_o2)')
    ap.add_argument('--to-funcs', required=True, help='funcs.h of a lift of the --to-elf build (gen_eh_o2)')
    ap.add_argument('--out', required=True)
    ap.add_argument('--label', default='13.0.5')
    a = ap.parse_args(argv)
    ea, eb = vb.Elf(a.from_elf), vb.Elf(a.to_elf)
    fa, fb = sorted(vb.unwind_functions(ea).items()), sorted(vb.unwind_functions(eb).items())
    if len(fa) != len(fb):
        sys.exit('the two builds have %d / %d functions: no 1:1 pairing, no list' % (len(fa), len(fb)))
    starts_a = [BASE + s for s, _ in fa]
    starts_b = [BASE + s for s, _ in fb]
    delta = [sb - sa for (sa, _), (sb, _) in zip(fa, fb)]
    changed_b = []                                   # [start, end) in the new build of the functions whose code differs
    for (sa, za), (sb, zb) in zip(fa, fb):
        if za != zb or [norm(x) for x in words(ea, sa, za)] != [norm(x) for x in words(eb, sb, zb)]:
            changed_b.append((BASE + sb, BASE + sb + zb))

    def moved(addr):
        i = bisect.bisect_right(starts_a, addr) - 1
        return addr + delta[i] if i >= 0 else None

    def in_changed(addr):
        i = bisect.bisect_right([s for s, _ in changed_b], addr) - 1
        return i >= 0 and addr < changed_b[i][1]

    with open(a.list, encoding='ascii', errors='replace') as f:
        old = [int(l.strip(), 16) for l in f if l.strip() and not l.startswith('#')]
    lift_a, lift_b = lifted(a.from_funcs), lifted(a.to_funcs)
    carried = set(x for x in (moved(o) for o in old) if x is not None)
    images = set(moved(x) for x in lift_a)
    hot_changed = set(x for x in lift_b if in_changed(x))
    hot_new = set(x for x in lift_b if x not in images)
    new = (carried & lift_b) | hot_changed | hot_new
    lost = carried - lift_b
    print('functions: %d paired; %d with different code' % (len(fa), len(changed_b)))
    print('old list: %d addresses; carried over: %d, of them %d functions of the new lift (%d not: left out)'
          % (len(old), len(carried), len(carried & lift_b), len(lost)))
    print('kept executed in addition: %d lifted functions inside changed code, %d with no counterpart in the old lift'
          % (len(hot_changed - carried), len(hot_new - carried - hot_changed)))
    print('new list: %d of the %d lifted functions executed, %d at -O0' % (len(new), len(lift_b), len(lift_b - new)))
    with open(a.list, encoding='ascii', errors='replace') as f:
        head = [l.rstrip() for l in f if l.startswith('#')]
    with open(a.out, 'w', encoding='ascii', newline='\n') as f:
        f.write('# SSBU %s: %s carried over to the %s addresses by tools/competitive/coverage_port.py (the two main.elf pair\n'
                '# 1:1 by function; %d functions with different code and %d lifted functions with no counterpart are always kept\n'
                '# executed). The source list:\n' % (a.label, os.path.basename(a.list), a.label, len(changed_b), len(hot_new - carried - hot_changed)))
        for l in head:
            f.write('#  ' + l.lstrip('# ').rstrip() + '\n')
        for x in sorted(new):
            f.write('%x\n' % x)
    print('written', a.out)


if __name__ == '__main__':
    main()
