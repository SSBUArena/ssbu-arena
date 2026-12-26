#!/usr/bin/env python3
"""(round 22, 20/12) RECOMP_SPROMO: stack reloads of -O0 code served from host variables (write-through), a build-time rewrite of the
lifted C like neongen.py (tu_prepare.py calls rewrite(name, lines) on every optimised function).

The game's jemalloc 5.1.0 (0x7103915000-0x7103940000) is compiled -O0: every value goes through a stack slot (`str x0, [sp, #8]`
then `ldr x8, [sp, #8]` before each use). The lifted C keeps both as guest memory accesses (wrs64 / rd64, wr64 for the x29-based
ones), and LLVM cannot forward the store to the load because any guest store in between (wr64(c->x[8] + 0, ...)) may alias it.

WRITE-THROUGH, so guest memory is byte for byte what it was: every store is still made, unchanged, and only also copied into a host
variable for its slot; a later load of the SAME slot (same entry-SP-relative offset, same size) reads the variable instead of memory
when a forward data-flow analysis proves the variable equals memory on every path to it:
  - the slot was stored (or loaded) on every path since function entry, with no store to an overlapping byte in between (a store to
    a known overlapping range kills the slot, one to an unknown frame range kills all);
  - nothing else can write it: if the function ever puts an SP- / FP-derived value anywhere except an address of its own load / store
    (`add x2, sp, #32` passed to a callee, x29 stored after it became this frame's FP, ...), the frame "escapes" and every call, every
    store through another register and every unknown statement kills all slots; without escape callees and other threads cannot hold
    a pointer into this frame (the AArch64 ABI: callees only save / restore x29, never write through it), so only this function's own
    stores matter; a call also kills slots below the current SP (a tail call after the epilogue reuses that memory);
  - only this frame's own slots (offset < 0 from the entry SP) are promoted; the SP and FP are tracked as known offsets from the entry
    SP (prologue `sub sp`, pre / post-index writeback, epilogue `add sp`, `add x29, sp, #k`); an unknown SP / FP at an access = no
    rewrite there (and a store kills all).
Functions not rewritten at all: a jump table (L_dispatch: any label is a target), setjmp-like helpers (`jmp`), a `switch`, a write to
x31 / x29 in an unrecognised form, an access statement through the frame this parser does not fully understand, a goto to an unknown
label. Their text is left exactly as it was (objects of files with no rewritten function are byte-identical).

RECOMP_SPROMO: '' / 0 off (the DLL is unchanged); unset = `jem` on Windows x86-64 (test 0.2.94), off on Linux / macOS; `jem` = the jemalloc range only; `all` = every optimised function;
`lo-hi` = a hex guest address range. RECOMP_SPROMO_CHECK=1 (TEST DLL ONLY): every forwarded load becomes
a statement expression that reads memory as before and keeps the MEMORY value (behaviour unchanged), counting the loads and the
differences into rt_nchk[0] / [1] (game_shim.c; exe: the NEONCHK lines, "two ways differ" must stay 0), the first 8 differences as
samples kind 9 in rt_nchk_log[16..23] (bits, memory, variable, address). Nothing outside the rewritten functions changes.
RECOMP_SPROMO_INLINE (default 60 with RECOMP_SPROMO, below): the range's small functions inlined into their callers of the same unit.
Round 22 (OTTIMIZZAZIONE_GIOCO_1912.md 22, `jem`): the reloads alone cut only ~2.6 % of jemalloc's boot instructions (LLVM already
forwarded most of them); with the inlining the boot's main thread runs -2.5 G instructions (-10 %), warm boot -0.46 s; CHECK 3.05 G
served loads with 0 differences, stress pair IDENTICAL. `all` is NOT measured or proven (28 007 functions, mostly the callee-saved
register restores of -O2 code): do not use it without its own CHECK run and pairs.
    rewrite(name, lines) -> lines;  stamp() / report() -> str;  python spromo.py <file.c> [range] [out.c] : statistics (and output)"""
import os, re, sys, threading

# (test 0.2.94) default `jem` on Windows x86-64 (unset = jem, as the NEON parts: game_code.neon_parts); Linux / macOS builds
# (RECOMP_TARGET linux / macos) default off. RECOMP_SPROMO=0 (or empty) turns it off: the DLL of before.
_SP_DEFAULT = '' if os.environ.get('RECOMP_TARGET') in ('linux', 'macos') else 'jem'
MODE = os.environ.get('RECOMP_SPROMO', _SP_DEFAULT).strip().lower()
CHECK = os.environ.get('RECOMP_SPROMO_CHECK', '0') not in ('', '0')
# RECOMP_SPROMO_INLINE=<n> (with RECOMP_SPROMO; default 60, 0 = off): functions of the range with at most n statements (not calling
# themselves) get __attribute__((always_inline)): LLVM's mandatory inliner puts them into their callers IN THE SAME UNIT (the definition
# stays for every other caller). A C-level inlining: the same program by construction (the guest registers / c->fn / LR writes are
# the same statements in the same order); the gain is the -O0 call chains (no guest-register flush at each call, frames folded).
INLINE = int(os.environ.get('RECOMP_SPROMO_INLINE', '60') or 0)
# the game's jemalloc by game version (the folder name of RECOMP_BIN, as in build_opt.py): on 13.0.5 the same 638 functions, none changed, +0x5b0
JEM_AT = {'13.0.5': (0x71039155b0, 0x71039405b0)}
JEM = JEM_AT.get(os.path.basename(os.path.normpath(os.environ.get('RECOMP_BIN') or '.')), (0x7103915000, 0x7103940000))


def _range(mode):
    if mode in ('', '0', 'off'):
        return None
    if mode == 'jem':
        return JEM
    if mode == 'all':
        return (0, 1 << 64)
    m = re.match(r'^(?:0x)?([0-9a-f]+)-(?:0x)?([0-9a-f]+)$', mode)
    if not m:
        raise SystemExit('RECOMP_SPROMO: jem, all or <hex>-<hex>, not %r' % mode)
    return (int(m.group(1), 16), int(m.group(2), 16))


RANGE = _range(MODE)
ON = RANGE is not None
_LOCK = threading.Lock()      # (tu_prepare prepares units in threads: the counters only)
STATS = {'fns_seen': 0, 'fns_rewritten': 0, 'fns_bail': 0, 'fns_escaped': 0, 'loads_frame': 0, 'loads_fwd': 0, 'bail': {}}

LABEL = re.compile(r'^(L_[0-9a-f]+): (.*)$')
GOTO = re.compile(r'\bgoto (L_[0-9a-f]+);')
ACC_HEAD = re.compile(r'^\{ (?:c->x\[31\] \+= \(uint64_t\)(-?\d+)LL; )?\s*uint64_t a = c->x\[(31|29)\]'
                      r'(?: ([+-]) (?:\(uint64_t\))?(-?\d+)(?:ULL|LL))?; (.*)\}$')
POST = re.compile(r'\s*c->x\[31\] \+= \(uint64_t\)(-?\d+)LL;\s*$')
SPCH = re.compile(r'^c->x\[31\] = \(uint64_t\)\(c->x\[31\] ([+-]) (\d+)ULL\);$')
FPSET = re.compile(r'^c->x\[29\] = \(uint64_t\)\(c->x\[31\] \+ (\d+)ULL\);$')
SPFP = re.compile(r'c->x\[(?:31|29)\]')
# the accesses inside a frame statement: rdN(a [+ M]), wr[s]N(a [+ M], EXPR), rdv(a [+ M], n), wr[s]v(a [+ M], &..., n)
RD = re.compile(r'\brd(8|16|32|64)\(a(?: \+ (\d+))?\)')
WR = re.compile(r'\b(wrs?)(8|16|32|64)\(a(?: \+ (\d+))?, ')
VRD = re.compile(r'\brdv\(a(?: \+ (\d+))?, (\d+)\)')
VWR = re.compile(r'\bwrs?v\(a(?: \+ (\d+))?, &c->v\[\d+\], (\d+)\)')
CALLID = re.compile(r'\b([A-Za-z_]\w*)\(')
PURE = {'cond', 'adds32f', 'adds64f', 'adds32', 'adds64', 'logic32f', 'logic64f', 'logic32', 'logic64', 'ror32', 'ror64', 'vzero',
        'fcmp', 'fnan32', 'fnan64', 'set_nzcv', 'trunc', 'truncf', 'floorf', 'floor', 'ceilf', 'ceil', 'f2s64', 'f2s32', 'f2u64',
        'f2u32', 'sdiv64', 'sdiv32', 'udiv64', 'udiv32', 'rd8', 'rd16', 'rd32', 'rd64', 'rdv', 'lda8', 'lda16', 'lda32', 'lda64',
        'sizeof', 'clz32', 'clz64', 'rbit32', 'rbit64', 'rev32', 'rev64', 'rev16', 'cls32', 'cls64', 'umulh', 'smulh'}
STORES = re.compile(r'\b(?:wrs?(?:8|16|32|64|v)|stl(?:8|16|32|64)|stx(?:8|16|32|64)|stxp64)\(')


def _match_paren(s, i):
    """s[i - 1] is '(' : index of its closing ')'"""
    d = 1
    while i < len(s):
        ch = s[i]
        if ch == '(':
            d += 1
        elif ch == ')':
            d -= 1
            if d == 0:
                return i
        i += 1
    return -1


class Bail(Exception):
    pass


def _parse(lines):
    """-> (stmts, labels): stmt = dict(kind, text, label, ...) per body line"""
    stmts, labels = [], {}
    for i, raw in enumerate(lines[1:-1]):
        m = LABEL.match(raw)
        if m:
            lab, s = m.group(1), m.group(2)
            labels[lab] = len(stmts)
        elif raw.startswith('  '):
            lab, s = None, raw[2:]
        elif raw == '':
            lab, s = None, ''
        else:
            raise Bail('line shape')
        stmts.append({'lab': lab, 's': s, 'raw': raw})
    return stmts, labels


def _classify(st, escaped_ok_x29):
    """fills st['kind'] and the parse of a frame access statement"""
    s = st['s']
    if 'jmp' in s or 'switch' in s or 'L_dispatch' in s:
        raise Bail('jmp/switch')
    m = ACC_HEAD.match(s)
    if m:
        pre = int(m.group(1)) if m.group(1) else 0
        base = int(m.group(2))
        off = 0
        if m.group(4):
            off = int(m.group(4)) * (-1 if m.group(3) == '-' else 1)
        body = m.group(5)
        post = 0
        pm = POST.search(body)
        if pm:
            post = int(pm.group(1))
            body = body[:pm.start()]
        if pre and base != 31:
            raise Bail('pre-index on x29')
        if post and base != 31:
            raise Bail('post-index on x29')
        # the accesses in text order
        acc, pos = [], 0
        rest = body
        for mm in RD.finditer(body):
            acc.append((mm.start(), 'ld', int(mm.group(2) or 0), int(mm.group(1)) // 8, mm))
        for mm in WR.finditer(body):
            e = _match_paren(body, body.index('(', mm.start()) + 1)
            if e < 0:
                raise Bail('paren')
            acc.append((mm.start(), 'st', int(mm.group(3) or 0), int(mm.group(2)) // 8, (mm, e)))
        for mm in VRD.finditer(body):
            acc.append((mm.start(), 'vld', int(mm.group(1) or 0), int(mm.group(2)), mm))
        for mm in VWR.finditer(body):
            acc.append((mm.start(), 'vst', int(mm.group(1) or 0), int(mm.group(2)), mm))
        acc.sort(key=lambda t: t[0])
        # every use of `a` must be one of these
        scrub = body
        for t in acc:
            if t[1] == 'st':
                mm, e = t[4]
                scrub = scrub[:mm.start()] + ' ' * (e + 1 - mm.start()) + scrub[e + 1:]
            else:
                mm = t[4]
                scrub = scrub[:mm.start()] + ' ' * (mm.end() - mm.start()) + scrub[mm.end():]
        if re.search(r'\ba\b', scrub):
            raise Bail('other use of a')
        # the stored values must not hold SP / FP (x29 only in the entry block before the FP is this frame's: decided by the caller)
        for t in acc:
            if t[1] == 'st':
                mm, e = t[4]
                val = body[mm.end():e]
                if SPFP.search(val):
                    if 'c->x[31]' in val or not escaped_ok_x29(st):
                        st['escape'] = True
        if re.search(r'c->x\[31\]', scrub):
            raise Bail('x31 in frame statement body')
        st['fp_write'] = bool(re.search(r'c->x\[29\] =', scrub))
        if re.search(r'c->x\[29\]', scrub.replace('c->x[29] =', '')):
            st['escape'] = True
        st.update(kind='acc', base=base, off=off, pre=pre, post=post, acc=acc, body=body, head=s[:s.index(body)] if body else s,
                  tail='')
        st['calls'] = any(n not in PURE and not re.match(r'^(?:wrs?(?:8|16|32|64|v))$', n) for n in CALLID.findall(scrub))
        if st['calls']:
            raise Bail('call in frame statement')
        return
    m = SPCH.match(s)
    if m:
        st.update(kind='spch', delta=int(m.group(2)) * (-1 if m.group(1) == '-' else 1))
        return
    m = FPSET.match(s)
    if m:
        st.update(kind='fpset', k=int(m.group(1)))
        return
    if re.search(r'c->x\[(?:31|29)\] (?:=|\+=|-=)', s):
        raise Bail('sp/fp write')
    if SPFP.search(s):
        st['escape'] = True
    names = [n for n in CALLID.findall(s)]
    st['kind'] = 'other'
    st['clobber'] = any(n not in PURE for n in names) or bool(STORES.search(s))


def _succs(stmts, labels):
    out = []
    n = len(stmts)
    for i, st in enumerate(stmts):
        s = st['s']
        tg = GOTO.findall(s)
        for t in tg:
            if t not in labels:
                raise Bail('goto outside')
        su = [labels[t] for t in tg]
        body = s
        uncond = bool(re.match(r'^(?:\{ )?goto L_[0-9a-f]+;(?: \})?$', s.strip()))
        term = bool(re.search(r'(?:^|; |\{ )return;(?: \})?$', s.strip())) and not s.strip().startswith('if')
        if 'return' in s and not term:
            raise Bail('conditional return')
        if not uncond and not term and i + 1 < n:
            su.append(i + 1)
        out.append(su)
    return out


def _entry_block(stmts, labels):
    """indices of the straight-line entry statements before any jump target (x29 stores there before the FP set are the caller's)"""
    targets = set()
    for st in stmts:
        for t in GOTO.findall(st['s']):
            targets.add(labels.get(t))
    blk = set()
    for i, st in enumerate(stmts):
        if i and i in targets:
            break
        if 0 in targets:
            break
        blk.add(i)
        if 'goto' in st['s'] or 'return' in st['s']:
            break
    return blk


def _chk(bits, rdexpr, var, addr):
    return ('({ uint%d_t _sm = %s, _sv = %s; rt_nchk[0]++; if (_sm != _sv) { long long _k = __atomic_fetch_add(&rt_nchk[1], 1, 0); '
            'if (_k < 8) { volatile uint32_t *_l = rt_nchk_log[16 + _k]; _l[1] = %d; _l[2] = (uint32_t)_sm; _l[3] = (uint32_t)((uint64_t)_sm >> 32); '
            '_l[4] = (uint32_t)_sv; _l[5] = (uint32_t)((uint64_t)_sv >> 32); _l[8] = (uint32_t)(%s); _l[9] = (uint32_t)((%s) >> 32); _l[0] = 9; } } _sm; })'
            % (bits, rdexpr, var, bits, addr, addr))


def _var(o, n):
    return 'spv_%s%d_%d' % ('m' if o < 0 else 'p', abs(o), n)


def rewrite(name, lines):
    if not ON or not lines or not lines[0].startswith('void ') or not lines[-1].startswith('}'):
        return lines
    try:
        addr = int(name[2:], 16)
    except ValueError:
        return lines
    if not (RANGE[0] <= addr < RANGE[1]):
        return lines
    st = {'esc': 0, 'nld': 0, 'nfwd': 0}
    try:
        out = _rewrite(lines, st)
        why = None
    except Bail as e:
        out, why = lines, str(e)
    inl = False
    if INLINE and len(lines) - 2 <= INLINE and lines[0] == 'void %s(Ctx *c) {' % name and \
            not any(re.search(r'\b%s\(c\)' % name, l) for l in lines[1:]):
        out = ['__attribute__((always_inline)) ' + out[0]] + list(out[1:])
        inl = True
    with _LOCK:
        STATS['fns_seen'] += 1
        STATS['fns_escaped'] += st['esc']
        STATS['loads_frame'] += st['nld']
        STATS['loads_fwd'] += st['nfwd']
        if why:
            STATS['fns_bail'] += 1
            STATS['bail'][why] = STATS['bail'].get(why, 0) + 1
        elif out is not lines and len(out) != len(lines):
            STATS['fns_rewritten'] += 1
        STATS['inlined'] = STATS.get('inlined', 0) + int(inl)
    return out


def _rewrite(lines, stt):
    if not re.match(r'^void [fsu]_[0-9a-f]+\(Ctx \*c\) \{$', lines[0]):
        raise Bail('signature')
    stmts, labels = _parse(lines)
    if not stmts:
        return lines
    entry = _entry_block(stmts, labels)
    fpset_seen = [False]

    def x29_ok(st):         # a store of x29 in the entry block before the FP set: the caller's FP (the frame record)
        return st['idx'] in entry and not fpset_seen[0]
    for i, st in enumerate(stmts):
        st['idx'] = i
        _classify(st, x29_ok)
        if st['kind'] == 'fpset' and i in entry:
            fpset_seen[0] = True
        elif st['kind'] == 'fpset':
            fpset_seen[0] = True
    escaped = any(st.get('escape') for st in stmts)
    stt['esc'] = int(escaped)
    succ = _succs(stmts, labels)
    n = len(stmts)
    TOP = None      # unvisited
    # state: (sp, fp, avail) ; sp / fp = offset from the entry SP or None (unknown); avail = frozenset of (off, size)
    ins = [TOP] * n
    ins[0] = (0, None, frozenset())

    def join(a, b):
        if a is TOP:
            return b
        return (a[0] if a[0] == b[0] else None, a[1] if a[1] == b[1] else None, a[2] & b[2])

    def kill_range(av, lo, hi):
        return frozenset(x for x in av if x[0] + x[1] <= lo or x[0] >= hi)

    def transfer(st, state, rec=None):
        sp, fp, av = state
        k = st['kind']
        if k == 'spch':
            return (sp + st['delta'] if sp is not None else None, fp, av)
        if k == 'fpset':
            return (sp, sp + st['k'] if sp is not None else None, av)
        if k == 'other':
            if st['clobber']:
                if escaped or sp is None:
                    av = frozenset()
                else:
                    av = frozenset(x for x in av if x[0] >= sp)       # a callee may reuse memory below the SP
            return (sp, fp, av)
        # frame access
        if st['pre']:
            sp = sp + st['pre'] if sp is not None else None
        b = sp if st['base'] == 31 else fp
        base = b + st['off'] if b is not None else None
        for (_, kind, m, size, obj) in st['acc']:
            if base is None:
                if kind in ('st', 'vst'):
                    av = frozenset()
                if rec is not None:
                    rec.append(None)
                continue
            o = base + m
            mine = o + size <= 0 and (sp is None or o >= sp)
            if kind == 'ld':
                if mine and (o, size) in av:
                    if rec is not None:
                        rec.append(('fwd', o, size))
                elif mine:
                    if rec is not None:
                        rec.append(('keep', o, size))
                    av = av | {(o, size)}
                elif rec is not None:
                    rec.append(None)
            elif kind == 'vld':
                if rec is not None:
                    rec.append(None)
            else:
                av = kill_range(av, o, o + size)
                if kind == 'st' and mine:
                    av = av | {(o, size)}
                    if rec is not None:
                        rec.append(('st', o, size))
                elif rec is not None:
                    rec.append(None)
        if st.get('fp_write'):
            fp = None
        if st['post']:
            sp = sp + st['post'] if sp is not None else None
        return (sp, fp, av)

    # fixed point (worklist)
    work = [0]
    inq = {0}
    guard = 0
    while work:
        guard += 1
        if guard > 200 * n + 1000:
            raise Bail('no fixed point')
        i = work.pop()
        inq.discard(i)
        out = transfer(stmts[i], ins[i])
        for j in succ[i]:
            nj = join(ins[j], out)
            if nj != ins[j]:
                ins[j] = nj
                if j not in inq:
                    work.append(j)
                    inq.add(j)
    # rewrite
    used = {}
    nfwd = nld = 0
    new = [lines[0]]
    body_out = []
    for i, st in enumerate(stmts):
        if st['kind'] != 'acc' or ins[i] is TOP:
            body_out.append(st['raw'])
            continue
        rec = []
        transfer(st, ins[i], rec)
        body = st['body']
        # apply from the end so the offsets stay valid
        edits = []
        for (t, r) in zip(st['acc'], rec):
            kind = t[1]
            if kind == 'ld':
                nld += 1
            if r is None:
                continue
            what, o, size = r
            v = _var(o, size)
            used[v] = size
            if kind == 'ld':
                mm = t[4]
                if what == 'fwd':
                    nfwd += 1
                    rdexpr = mm.group(0)
                    rep = _chk(size * 8, rdexpr, v, 'a' + (' + %d' % t[2] if t[2] else '')) if CHECK else v
                    edits.append((mm.start(), mm.end(), rep))
                else:
                    edits.append((mm.start(), mm.end(), '(%s = %s)' % (v, mm.group(0))))
            elif kind == 'st':
                mm, e = t[4]
                val = body[mm.end():e]
                edits.append((mm.end(), e, '%s = (uint%d_t)(%s)' % (v, size * 8, val)))
        for (a0, a1, rep) in sorted(edits, key=lambda x: -x[0]):
            body = body[:a0] + rep + body[a1:]
        raw = st['raw']
        k = raw.rindex(st['body'])
        body_out.append(raw[:k] + body + raw[k + len(st['body']):])
    stt['nld'], stt['nfwd'] = nld, nfwd
    if not nfwd:
        return lines
    decl = '  ' + ' '.join('uint%d_t %s;' % (used[v] * 8, v) for v in sorted(used)) + '      /* spromo.py */'
    if CHECK:
        decl += ' extern volatile long long rt_nchk[8]; extern volatile uint32_t rt_nchk_log[24][20];'
    return [lines[0], decl] + body_out + [lines[-1]]


def stamp():
    """the objects' stamp part (build_opt.py _defs.txt): another range / inline size / check compiles everything again"""
    return 'spromo:%s,inl%d%s' % (MODE, INLINE, ',check' if CHECK else '')


def report():
    if not ON:
        return 'spromo: off'
    b = ', '.join('%s %d' % kv for kv in sorted(STATS['bail'].items(), key=lambda kv: -kv[1]))
    return ('spromo %s%s: %d functions seen, %d rewritten, %d left as they were (%s), %d with an escaping frame; frame loads %d, '
            'served from host variables %d; always_inline (<= %d statements) %d' % (MODE, ' CHECK' if CHECK else '', STATS['fns_seen'], STATS['fns_rewritten'],
                                              STATS['fns_bail'], b, STATS['fns_escaped'], STATS['loads_frame'], STATS['loads_fwd'],
                                              INLINE, STATS.get('inlined', 0)))


if __name__ == '__main__':
    if len(sys.argv) > 2:
        RANGE, ON, MODE = _range(sys.argv[2]), True, sys.argv[2]
    elif not ON:
        RANGE, ON, MODE = JEM, True, 'jem'
    text = open(sys.argv[1], encoding='utf-8', errors='surrogateescape').read().split('\n')
    out, cur, name = [], None, None
    DEF = re.compile(r'^void ([fsu]_[0-9a-f]+)\(Ctx \*c\) \{$')
    for line in text:
        if cur is None:
            m = DEF.match(line)
            if m:
                cur, name = [line], m.group(1)
            else:
                out.append(line)
        else:
            cur.append(line)
            if line.startswith('}'):
                out.extend(rewrite(name, cur))
                cur = None
    if len(sys.argv) > 3:
        open(sys.argv[3], 'w', encoding='utf-8', errors='surrogateescape', newline='\n').write('\n'.join(out))
    print(report())
