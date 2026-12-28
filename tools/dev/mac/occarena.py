"""Our own macOS compiler (tools/mac/occ_arm.c) against the lifter's C, function by function, from made-up states.
Run in the work folder (build-macos/work) with setup.py's environment, after the lift.

  occarena.py main [--sample N] [--careful] [--size N] [--workers N] [--part N] [--more N] [--fault N] [--time] [--out DIR] [--minutes N]
  occarena.py faults         every planted mistake (occ_arm.c FAULT): each must be found
  occarena.py show <part's folder> <function address> [state]     one function's differences

The reference is the lifter's C as it is written, statement by statement, clang -O0. Each function runs from its start and
from each of its blocks (the context holds the state there), and only runs that came to the function's end count: the
instructions those ran through are the ones compared; a second program compares up to a stop. What is never reached is listed.

  --only LIST  these functions only: addresses with commas, or one range a-b
  --sample N   every N-th function (default 1); --careful: only those with landing pads or an exception table
  --time       our code's time against the lifter's C at the build's own level"""
import json
import multiprocessing
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import time
from collections import Counter

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(os.path.dirname(HERE))
sys.path[:0] = [os.path.join(TOOLS, 'mac'), os.path.join(TOOLS, 'lifter')]
import occ_arena  # noqa: E402
from jump_tables import Tables, gpr_defs  # noqa: E402

CLANG = os.environ.get('RECOMP_CLANG', 'clang')
RUNTIME = os.path.join(os.path.dirname(TOOLS), 'runtime')
PRELUDE = '''#include "runtime.h"
extern unsigned enter_, steps_, ran_n, budget_, *ran_list; extern unsigned char *ran_; void too_long(void); void occ_stopped(Ctx *, unsigned long long, unsigned long long);
void nro_catch_call(Ctx *c, void (*body)(Ctx *, uint64_t));
#define E_STOP(k) if (--budget_ == 0) occ_stopped(c, c->N << 31 | c->Z << 30 | c->C << 29 | c->V << 28, k)
#define S_(k) do { if (!ran_[k]) { ran_[k] = 1; ran_list[ran_n++] = k; } if (++steps_ > 200000) too_long(); } while (0)
'''
FAULTS = {1: 'a callee-saved register is not written back before a call', 2: 'an address kept after its register changed',
          3: 'a register changed in one block is right in the context in the next', 4: 'the flags at the entry are not taken',
          5: 'a call counts as writing back every register', 6: 'the return address',
          8: 'a piece of a constant', 9: "a pair's writeback", 10: "SP's writeback not in the context",
          11: 'a register out of two loaded, both without a host register', 12: "a jump table's empty place",
          13: "a far conditional jump's condition", 14: 'cbz looks at half the register', 15: 'ldrsw of a constant: the sign',
          16: 'adrp from the instruction, not its page', 17: 'vector registers not read back after a call',
          18: 'a vector register written in part, not read first', 19: 'stxr always stores',
          21: "the host's d8 and d9 not kept", 22: 'the thread pointer from another place',
          25: "a trap's address", 27: 'the exclusive monitor stays open after a store', 28: 'blr x30', 29: "an index register's extension",
          30: "a system call's number", 31: 'a return without x19-x28', 32: 'a register the next block wants in the context is not',
          33: "a landing pad's address", 35: 'arithmetic on a constant', 36: 'a register without a host register not stored',
          37: 'a store-exclusive narrower than its load compares the whole of what was loaded', 38: 'the flags not put back after a call',
          40: 'the flags not handed on', 41: 'the flags not taken',
          42: "a scalar's NaN keeps its sign", 43: "a vector's NaN keeps its sign", 44: 'infinity x zero in frecps and frsqrts is a number',
          45: "faddp's own NaN is Arm's", 46: 'a register loaded is still held to be without a NaN', 47: "a register the host may read at an import is not in the context",
          48: "a double's NaN is looked for in its low half"}
# what a planted mistake needs to show: the instructions of which the sample must have some functions
FORMS = [(0xFFFFFFE0, 0xD53BD040), (0xFFFFFFE0, 0xD53BD060), (0xFFFFFFFF, 0xD63F03C0), (0xFFE0001F, 0xD4000001), (0xFF000000, 0x08000000), (0xFF000000, 0x48000000), (0x3F000000, 0x08000000),
         (0xBFA0FC00, 0x0E20FC00), (0xBFA0FC00, 0x0EA0FC00), (0xBFA0FC00, 0x2E20D400), (0xFFBFFC00, 0x7E30D800), (0xFFC00000, 0xB9800000), (0xFF20FC00, 0x1E202800), (0xFFE0FC00, 0x1E603800),
         (0xFFE0FC00, 0x1E600800), (0xFF000000, 0x1F000000)]


def with_forms(m, each=25):
    """The smallest functions with each of FORMS."""
    out = set()
    small = sorted((z, a) for a, z in m.every if 16 <= z < 3000)
    for mask, value in FORMS:
        n = 0
        for z, a in small:
            if any(w & mask == value for w in struct.unpack_from('<%dI' % (z // 4), m.img, a)):
                out.add((a, z))
                n += 1
                if n == each:
                    break
    return sorted(out)


def option(name, default):
    return type(default)(sys.argv[sys.argv.index(name) + 1]) if name in sys.argv else default


def write(path, text):
    with open(path, 'w') as f:
        f.write(text)


def call(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace')
    if r.returncode:
        raise SystemExit(' '.join(cmd)[:300] + '\n' + r.stderr[:4000])


def bases(ws):
    m = 0
    for w in ws:
        if w >> 25 & 5 == 4 and w >> 5 & 31 != 31 and (w >> 27 & 7 != 3 or w >> 24 & 3):
            m |= 1 << (w >> 5 & 31)
    return m


def wants(ws):
    """(registers a block takes addresses from, registers it adds to them), before it writes them: found backwards through
    its additions and copies. Only a hint for the states (occarena.c begin)."""
    ptr = small = 0
    for w in reversed(ws):
        d, n, m = w & 31, w >> 5 & 31, w >> 16 & 31
        was_ptr, was_small = ptr >> d & 1, small >> d & 1
        for r in gpr_defs(w):
            ptr, small = ptr & ~(1 << r), small & ~(1 << r)
        if w >> 25 & 5 == 4 and (w >> 27 & 7 != 3 or w >> 24 & 3):
            ptr |= 1 << n
            if w >> 27 & 7 == 7 and not w >> 24 & 1 and w >> 21 & 1 and w >> 10 & 3 == 2:
                small |= 1 << m
        elif w >> 23 & 0x3F == 0x22 and w >> 31:
            ptr, small = ptr | was_ptr << n, small | was_small << n
        elif w >> 24 & 0x1F == 0x0B and w >> 31 and (was_ptr or was_small):
            ptr, small = ptr | was_ptr << n, small | 1 << m | was_small << n
        elif w & 0x7FE0FFE0 == 0x2A0003E0:
            ptr, small = ptr | was_ptr << m, small | was_small << m
    return ptr & 0x7FFFFFFF & ~(1 << 29), small & 0x7FFFFFFF & ~ptr & ~(1 << 29)


def loaded():
    """main's memory as the loader leaves it; another module's symbol is a pointer to made-up memory (occarena.c ARENA)."""
    import recomp as R
    img, bound = bytearray(R.IMG[R.FILE_OFF:]), 0
    for at, size in ((R.RELA, R.RELASZ), (R.JMPREL, R.PLTRELSZ)):
        for off, info, addend in struct.iter_unpack('<QQq', bytes(img[at:at + size // 24 * 24])):
            if info & 0xFFFFFFFF == 0x403:
                struct.pack_into('<Q', img, off, R.BASE + addend)
            elif info & 0xFFFFFFFF in (0x101, 0x401, 0x402):
                value, = struct.unpack_from('<Q', img, R.SYMTAB + (info >> 32) * 24 + 8)
                bound += 1
                struct.pack_into('<Q', img, off, R.BASE + value + addend if value else 0x7580000000 + 0x1000 * (bound % 60))
    return bytes(img)


class Bench:
    def __init__(self, m, out):
        self.m, self.out, self.image = m, out, os.path.join(out, 'image.bin')
        os.makedirs(out, exist_ok=True)
        with open(self.image, 'wb') as f:
            f.write(loaded())

    def reference(self, a, size, first, ways, plain):
        """The function's C under the name g_, each statement marked with its instruction's place among all (S_), a way in at the
        blocks and a stop there."""
        import recomp_eh
        B = self.m.base
        text = recomp_eh.lift_function(self.m.env, B + a)[0].replace('void f_%x(' % (B + a), 'void g_%x(' % (B + a)).replace('u_%x' % (B + a), 'gu_%x' % (B + a))
        targets = set().union(*Tables(self.m.img).of(a, a + size)[0].values())
        out, head = [], False
        for line in text.split('\n'):
            hit = re.match(r'L_([0-9a-f]+): ', line)
            if hit:
                q = (int(hit.group(1), 16) - B - a) // 4
                if not head and not plain:
                    out.append('  if (enter_ != ~0u) switch (enter_) { %s }' % ' '.join('case %d: goto L_%x;' % (first + w, B + a + 4 * w) for w in ways))
                head = True
                if not plain:
                    line = '%s: %sS_(%d); %s' % (hit.group(0)[:-2], 'E_STOP(%d); ' % q if q in ways else '', first + q, line[hit.end():])
            elif head and re.match(r'  case 0x([0-9a-f]+)ULL: goto', line) and int(line[9:line.index('U')], 16) - B not in targets:
                continue   # (the lifter's dispatch goes to every instruction: here only to those the table has)
            out.append(line)
        return '\n'.join(out)

    def build(self, funcs, work, fault=0, stops=False, timed=False, reuse=False):
        m, B = self.m, self.m.base
        os.makedirs(work, exist_ok=True)
        tag = 's' * stops + 't' * timed + (str(fault) if fault else '')
        ours = os.path.join(work, 'ours%s.o' % tag)
        done, left, stats = m.compile(funcs, ours, 'h_', fault, stops)
        some = set(done)
        done = [f for f in funcs if f[0] in some]
        ways, at, firsts, first = {a: [] for a, _ in done}, {}, {}, 0
        for i, q, *rest in m.ways:
            ways[funcs[i][0]].append(q)
            at[funcs[i][0], q] = rest
        for a, size in done:
            firsts[a], first = first, first + size // 4
        flags = ['-target', 'arm64-apple-macos14', '-w', '-I', RUNTIME, '-fno-strict-aliasing', '-ffp-contract=off']
        g = os.path.join(work, 'g%s' % ('t' * timed))
        if not reuse:
            texts = [self.reference(a, z, firsts[a], ways[a], timed) for a, z in done]
            called = sorted(set(re.findall(r'\bf_([0-9a-f]+)\(c\)', '\n'.join(texts))))
            write(g + '.c', PRELUDE + ''.join('void f_%s(Ctx *c);\n' % x for x in called) + '\n'.join(texts) + '\n')
            call([CLANG, *flags, *(['-O1', '-DRECOMP_ICACHE_OFF', '-Dinline=__inline__ __attribute__((always_inline))'] if timed else ['-O0']), '-c', g + '.c', '-o', g + '.o'])
            os.remove(g + '.c')
            nm = subprocess.run(['nm', '-u', ours], capture_output=True, text=True).stdout
            called = {int(x, 16) for x in called} | {int(x, 16) for x in re.findall(r'\b_f_([0-9a-f]+)', nm)}
            write(os.path.join(work, 'stubs.s'), '.text\n' + ''.join(
                '.globl _f_%x\n.p2align 2\n_f_%x:\nmovz x1, #%d\nmovk x1, #%d, lsl #16\nmovk x1, #%d, lsl #32\nb _stub_named\n' % (v, v, v & 0xFFFF, v >> 16 & 0xFFFF, v >> 32)
                for v in sorted(called)))
            call([CLANG, *flags, '-O2', '-c', os.path.join(HERE, 'occarena.c'), '-o', os.path.join(work, 'bench.o')])
        rows, table, n = [], [], 0
        for a, size in done:
            ws = struct.unpack_from('<%dI' % (size // 4), m.img, a)
            rows.append('{0x%xull, g_%x, h_%x, %d, 0, %du, %d, %d, %d, %d},\n' % (B + a, B + a, B + a, a in m.careful, bases(ws), firsts[a], size // 4, n, 0 if timed else len(ways[a])))
            if not timed:
                for q, end in zip(ways[a], ways[a][1:] + [size // 4]):
                    entry, x, v, fl, lp = at[a, q]
                    ptr, small = wants(ws[q:end])
                    if q and ws[end - 1] & 0xFFFFFC1F == 0xD61F0000 and ws[q - 1] & 0xFF000010 == 0x54000000:
                        ptr = small = 0xFFFFFFFF     # (between a jump table's range check and its jump: no way in, a made-up place in the table is one the game cannot have)
                    table.append('{%du, %d, %du, %du, %du, %du, %du, %sull}' % (firsts[a] + q, entry - (entry >> 31 << 32), x, v, fl, ptr, small, B + lp if lp else 0))
                n += len(ways[a])
        rowc = os.path.join(work, 'rows%s.c' % tag)
        write(rowc, '#include "runtime.h"\ntypedef unsigned u32; typedef unsigned long long u64;\ntypedef struct { u32 k; int at; u32 x, v, fl, ptr, small; u64 rp; } Way;\n'
              'typedef struct { u64 addr; void (*g)(Ctx *), (*h)(Ctx *); int careful, exact; u32 bases, first, n, way, nway; } Row;\n'
              + ''.join('void g_%x(Ctx *), h_%x(Ctx *);\n' % (B + a, B + a) for a, _ in done)
              + 'const u64 IMG_BASE = %dull; const char *IMG_PATH = "%s"; const u32 nrows = %d, ninsns = %d;\n' % (B, self.image, len(done), first)
              + 'const u64 exacts[] = {0}, flins[] = {%s}; const u32 nexacts = 0, nflins = %d, stops = %d, today = %d;\n' % (', '.join('0x%xull' % (B + a) for a in m.flin) or 0, len(m.flin), stops, timed)
              + 'const Way ways[] = {%s};\nconst Row rows[] = {\n' % (', '.join(table) or '{0}') + ''.join(rows) + '};\n')
        call([CLANG, *flags, '-O0', '-c', rowc, '-o', rowc[:-1] + 'o'])
        exe = os.path.join(work, 'compare' + tag)
        import mac_reserve
        call([CLANG, *flags[:2], g + '.o', os.path.join(work, 'bench.o'), rowc[:-1] + 'o', os.path.join(work, 'stubs.s'), ours, *mac_reserve.LINK_FLAGS, '-o', exe])
        mac_reserve.reserve(exe)
        return {'exe': exe, 'done': done, 'left': left, 'stats': stats, 'firsts': firsts}

    def unreached(self, b, marks):
        """{function: [(offset, word)]} of what no run that counts went through."""
        out = {}
        for a, size in b['done']:
            miss = [(a + 4 * q, w) for q, w in enumerate(struct.unpack_from('<%dI' % (size // 4), self.m.img, a)) if not marks[b['firsts'][a] + q]]
            if miss:
                out[a] = miss
        return out


def run(b, states, each, marks=None):
    """marks: go on from them, only where nothing was compared to the function's end yet, in up to that many new states."""
    exe, env = b['exe'], dict(os.environ)
    if marks:
        env['MORE'] = exe + '.more'
        with open(env['MORE'], 'wb') as f:
            f.write(marks)
    r = subprocess.run([exe, str(states), str(each), '0', '1', exe + '.marks'], stdout=subprocess.PIPE, text=True, env=env)
    out = r.stdout.splitlines()
    if r.returncode or not out or not out[-1].startswith('SUM'):
        raise SystemExit('%s stopped with %s: %s' % (exe, r.returncode, out[-3:]))
    total = Counter({k: int(v) for k, v in re.findall(r'(\w+) (\d+)', out[-1].split(' threw ')[0])})
    how = Counter({k: int(v) for k, v in re.findall(r'(\w+/\w+) (\d+)', out[-1])})
    with open(exe + '.marks', 'rb') as f:
        return total, how, out[:-1], f.read()


def merge(x, y):
    return x[0] + y[0], x[1] + y[1], x[2] + y[2], (int.from_bytes(x[3], 'little') | int.from_bytes(y[3], 'little')).to_bytes(len(x[3]), 'little')


def moves(w):
    """Whether an instruction only goes somewhere (branches, hints), and computes, loads or stores nothing."""
    return w >> 26 & 7 == 5 and w >> 20 not in (0xD53, 0xD51, 0xD50)


BENCH = END = None


def one(job):
    """One part: its result, also as a file (so that a run goes on where the last one stopped)."""
    n, funcs = job
    path = os.path.join(BENCH.out, 'part-%d.json' % n)
    if os.path.exists(path):
        with open(path) as f:
            return json.load(f)
    if time.time() > END or shutil.disk_usage(BENCH.out).free < 10.5e9:
        return None
    work, t0, more = os.path.join(BENCH.out, 'work-%d' % n), time.time(), option('--more', 24)
    b = BENCH.build(funcs, work)
    t1 = time.time()
    got = run(b, 4, 2)
    if more:
        got = merge(got, run(b, more, more, got[3]))
    got = merge(got, run(BENCH.build(funcs, work, stops=True, reuse=True), 6, 4))
    marks = got[3]
    missed = {'%x' % (BENCH.m.base + a): c for a, v in BENCH.unreached(b, marks).items() for c in [sum(not moves(w) for _pc, w in v)] if c}
    r = {'functions': len(b['done']), 'instructions': len(marks), 'ended': sum(x & 1 for x in marks), 'stopped': sum(x > 0 for x in marks), 'same': got[0]['same'],
         'wrong': got[0]['wrong'], 'cut': got[0]['cut'], 'how': got[1], 'different': got[2], 'left': {'%x' % (BENCH.m.base + a): w for a, w in b['left'].items()},
         'unreached': missed, 'seconds': [round(t1 - t0, 1), round(time.time() - t1, 1)]}
    with open(path, 'w') as f:
        json.dump(r, f)
    if not got[0]['wrong'] and '--keep' not in sys.argv:
        shutil.rmtree(work)
    return r


def split(funcs, size):
    parts, count = [[]], 0
    for a, z in funcs:
        if parts[-1] and count + z // 4 > size:
            parts.append([])
            count = 0
        parts[-1].append((a, z))
        count += z // 4
    return parts


def report(rs, whole):
    t = Counter()
    how, missed, different = Counter(), {}, []
    for r in rs:
        t.update({k: r[k] for k in ('functions', 'instructions', 'ended', 'stopped', 'same', 'wrong', 'cut')})
        how.update(r['how'])
        missed.update(r['unreached'])
        different += r['different']
    print('%d of %d parts: %s functions, %s instructions, %.2f %% compared to the function\'s end, %.2f %% to an end or a stop; %s runs the same, %d DIFFERENT, %s cut short; '
          '%d computing instructions not reached, in %d functions' % (len(rs), whole, format(t['functions'], ','), format(t['instructions'], ','), 100 * t['ended'] / max(1, t['instructions']),
                                                                       100 * t['stopped'] / max(1, t['instructions']), format(t['same'], ','), t['wrong'], format(t['cut'], ','), sum(missed.values()), len(missed)))
    print('  ends (C/ours): ' + ', '.join('%s %s' % (k, format(v, ',')) for k, v in how.most_common(8)))
    for line in different[:8]:
        print('  ' + line[:500])


def timing(bench, funcs):
    """Our code against the lifter's C as the build compiles it: one after the other, the order turned each time."""
    exe, best = bench.build(funcs, os.path.join(bench.out, 'time'), timed=True)['exe'], {}
    for r in range(4):
        for ours in ((0, 1) if r % 2 else (1, 0)):
            subprocess.run([exe, '4', '0', '0', '1', os.devnull], env={**os.environ, 'TIME': exe + '.time', **({'OURS': '1'} if ours else {})}, stdout=subprocess.DEVNULL, check=True)
            with open(exe + '.time') as f:
                for a, st, ns in map(str.split, f):
                    best[a, st, ours] = min(best.get((a, st, ours), 1e18), float(ns))
    both = [(best[a, s, 0], best[a, s, 1]) for a, s, o in best if not o and (a, s, 1) in best]
    ratio = sorted(o / c for c, o in both)
    print('time: %d states of functions that return; ours against the C: total %.3f, 10 %% %.3f, middle %.3f, 90 %% %.3f'
          % (len(both), sum(o for _c, o in both) / sum(c for c, _o in both), ratio[len(ratio) // 10], ratio[len(ratio) // 2], ratio[len(ratio) * 9 // 10]))


def main():
    global BENCH, END
    what, out = sys.argv[1] if len(sys.argv) > 1 else '', os.path.abspath(option('--out', '../occ/bench'))
    if what == 'show':
        exe = os.path.join(sys.argv[2], 'compares' if '--stops' in sys.argv else 'compare')
        return subprocess.run([exe, '24', '8', '0', '1', os.devnull, *[x for x in sys.argv[3:] if x != '--stops']]).returncode
    if what not in ('main', 'faults'):
        sys.exit(__doc__)
    t0, END = time.time(), time.time() + 60 * option('--minutes', 30.0)
    m = occ_arena.main_module(os.path.join(out, 'occ'), test=True)
    BENCH = Bench(m, out)
    print('set up in %.1f s' % (time.time() - t0), flush=True)
    funcs = [f for f in m.every if '--careful' not in sys.argv or f[0] in m.careful]
    random.Random(option('--seed', 1)).shuffle(funcs)
    if '--careful' not in sys.argv and what == 'main':   # (what is this runtime's own first: landing pads, flags between functions, exclusives)
        funcs.sort(key=lambda f: f[0] not in m.careful and f[0] not in m.flin)
    funcs = funcs[::option('--sample', 1)]
    if '--only' in sys.argv:   # (guest addresses, or one range a-b)
        only = option('--only', '').split(',')
        ab = [int(x, 16) for x in only[0].split('-')]
        funcs = [f for f in funcs if (ab[0] <= m.base + f[0] < ab[1] if len(ab) == 2 else '%x' % (m.base + f[0]) in only)]
    if '--time' in sys.argv:
        return timing(BENCH, split(funcs, option('--size', 60000))[0])
    if what == 'faults':
        some, work = split(funcs, option('--size', 60000))[0], os.path.join(out, 'faults')
        some += [f for f in m.every if f[0] in m.flin and f not in some] + m.odd[:200] + with_forms(m)
        some = sorted(set(some))
        words = {w for a, z in m.every for w in struct.unpack_from('<%dI' % (z // 4), m.img, a)}
        none = [n for n, (mask, value) in {22: (0xFFFFFFC0, 0xD53BD040), 28: (0xFFFFFFFF, 0xD63F03C0), 30: (0xFFE0001F, 0xD4000001)}.items() if not any(w & mask == value for w in words)]
        if run(BENCH.build(some, work), 2, 2)[0]['wrong']:
            raise SystemExit('runs differ without a planted mistake')
        found = {}
        for n in [int(x) for x in sys.argv[2:] if x.isdigit()] or sorted(set(FAULTS) - set(none)):
            b = BENCH.build(some, work, n, reuse=True)
            total = run(b, 2, 2)[0]
            found[n] = total['wrong']
            print('  %2d %s: %s' % (n, FAULTS[n], 'found, %d runs in %d functions' % (total['wrong'], total['functions']) if total['wrong'] else 'NOT FOUND'), flush=True)
            for x in (b['exe'], os.path.join(work, 'ours%d.o' % n)):
                os.remove(x)
        print('%d of %d planted mistakes found; not to be seen in this code, which has no such instruction: %s' % (sum(map(bool, found.values())), len(found), none))
        return not all(found.values())
    parts = list(enumerate(split(funcs, option('--size', 60000))))
    if '--part' in sys.argv:
        parts = [parts[option('--part', 0)]]
    with multiprocessing.get_context('fork').Pool(option('--workers', 3)) as pool:
        rs = []
        for r in pool.imap_unordered(one, parts):
            if r:
                rs.append(r)
    report(rs, len(parts))
    print('%.0f s' % (time.time() - t0))
    return any(r['wrong'] for r in rs)


if __name__ == '__main__':
    sys.exit(1 if main() else 0)
