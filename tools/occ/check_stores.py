#!/usr/bin/env python3
"""Every store in an object occ_opt.c wrote, looked at by a program that shares nothing with it: llvm-objdump's text of the
code, and the guest words decoded here.   check(object, lines file, code bytes, script module?) -> (problems, counts)

It needs no run, so it sees the functions no test reaches. For each guest instruction (occ_opt.c, In.lines, says where its
code begins) it requires:
  - a store that marks (all but main's through SP): one call of occ_w<bits> or occ_l<bits> for each register it stores, of its
    width, occ_l for an ordered one; the address put in r11 right before, the second of a pair's its width further on;
    main's may be in the function itself instead (In.inl): `inline` says what must stand there, instruction for instruction;
  - main's store through SP: as many plain writes of that width, and no call;
  - anything else: neither. A plain write goes to the context (its register, 0 to 847, no index) or to the frame (rsp).
  - no SSE instruction with memory that wants 16-byte alignment (Ctx promises 8): UNALIGNED are those that do not;
  - a word given to its own C (ow_<tag>_<word>): the call is of that same word; Arena's C marks there."""
import os
import re
import struct
import subprocess
import sys

OBJDUMP = os.path.join(os.path.dirname(os.environ.get('RECOMP_CLANG', r'C:\llvm-9.0.0\bin\clang.exe')), 'llvm-objdump.exe')
READS = re.compile(r'(cmp|test|bt[lwq]?$|ucomis|comis|push|call|jmp|mul|imul|div|idiv|prefetch|nop|ptest|lea)')
MEM = re.compile(r'(-?(?:0x)?[0-9a-f]*)\(([^)]*)\)$')
UNALIGNED = re.compile(r'(movup[sd]|movdqu|movs[sd]|mov[qd]|movlp[sd]|movhp[sd]|(add|sub|mul|div|sqrt|min|max|cmp\w*|ucomi|comi)s[sd]|cvt\w+|insertps|pinsr[bwdq])$')
WIDTH = {'movb': 1, 'movw': 2, 'movl': 4, 'movq': 8, 'movss': 4, 'movsd': 8, 'movups': 16, 'movupd': 16, 'movdqu': 16, 'movaps': 16}


def guest(w):
    """(kind, base register, bytes a register, registers): kind 0 no store, 1 plain, 2 ordered, 3 exclusive or a structure."""
    rn, size, vec = w >> 5 & 31, w >> 30, w >> 26 & 1
    if w & 0x3FFFFC00 == 0x089FFC00:
        return 2, rn, 1 << size, 1
    if w & 0x3F000000 == 0x08000000:
        return (0 if w >> 22 & 1 else 3), rn, 0, 0
    if w & 0xBE000000 == 0x0C000000:
        return (0 if w >> 22 & 1 else 3), rn, 0, 0
    if w & 0x3A000000 == 0x28000000:                       # pairs
        if w >> 22 & 1:
            return 0, 0, 0, 0
        return 1, rn, (4 << size) if vec else 8 if size == 2 else 4, 2
    if w & 0x3A000000 == 0x38000000:                       # one register
        opc = w >> 22 & 3
        if not w >> 24 & 1 and w >> 21 & 1 and not w >> 10 & 3:
            return 3, rn, 0, 0                             # (an atomic: occ has none)
        if opc == 0:
            return 1, rn, 1 << size, 1
        if vec and opc == 2 and size == 0:
            return 1, rn, 16, 1
    return 0, 0, 0, 0


def operands(text):
    """AT&T operands, split at the commas outside brackets."""
    out, depth, at = [], 0, 0
    for i, ch in enumerate(text):
        depth += (ch == '(') - (ch == ')')
        if ch == ',' and not depth:
            out.append(text[at:i].strip())
            at = i + 1
    return out + [text[at:].strip()]


def disassemble(path):
    """[(function, [[place, mnemonic, operands, symbol it refers to]])]"""
    p = subprocess.Popen([OBJDUMP, '-d', '-r', '--no-show-raw-insn', '-j', '.text', path], stdout=subprocess.PIPE, text=True, creationflags=subprocess.IDLE_PRIORITY_CLASS)
    funcs, now = [], None
    for line in p.stdout:
        if line.endswith(':\n') and ' ' in line and line[0] != ' ' and line[0] != '\t':
            head = line.split()
            if len(head) == 2 and re.fullmatch(r'[0-9a-f]+', head[0]):
                now = []
                funcs.append((head[1].rstrip(':').strip('<>'), now))
            continue
        if now is None:
            continue
        if 'IMAGE_REL' in line:
            now[-1][3] = line.split()[-1]
            continue
        a, sep, rest = line.partition(':')
        rest = rest.split('#')[0].split(None, 1)
        if sep and rest:
            if rest[0] in ('rex.w', 'rex64', 'rep', 'lock', 'data16') and len(rest) > 1:
                rest = rest[1].split(None, 1)
            now.append([int(a, 16), rest[0], operands(rest[1].strip()) if len(rest) > 1 else [], ''])
    if p.wait():
        raise RuntimeError('llvm-objdump: ' + path)
    return funcs


def without_tables(path, rows):
    """(a copy of the object with nops where its code has jump tables, [(table, where an entry goes)])."""
    d, jumps = bytearray(open(path, 'rb').read()), []
    at = next(struct.unpack_from('<I', d, 20 + 40 * i + 20)[0] for i in range(struct.unpack_from('<H', d, 2)[0]) if d[20 + 40 * i:28 + 40 * i] == b'.text\0\0\0')
    for (place, pc), (end, _pc) in zip(rows, rows[1:]):
        if pc == 0xFFFFFFFE:
            jumps += [(place, place + v) for v in struct.unpack_from('<%di' % ((end - place) // 4), d, at + place)]
            d[at + place:at + end] = b'\x90' * (end - place)
    if not jumps:
        return path, jumps
    open(path + '.nop', 'wb').write(d)
    return path + '.nop', jumps


def inline(body, i):
    """The plain write body[i] as a marked store of main's: (its place in memory, the rows after it that are its mark), or None.
    cmp value, m; je over; mov value, m (16 bytes: movups m, xmm5; pcmpeqb; pmovmskb; addw $1; je; movups xmm, m), then the same address
    in r11, its bits 8 to 36, and a 1 written there in the table at 0x10000000."""
    _at, op, (value, m), _s = body[i]
    q = MEM.search(m)
    text = lambda k: ' '.join([body[k][1], ','.join(body[k][2])]) if 0 <= k < len(body) else ''
    if text(i + 2) != 'shlq $27,%r11' or text(i + 3) != 'shrq $35,%r11' or text(i + 4) != 'movb $1,268435456(%r11)' or i + 5 >= len(body):
        return None
    if body[i + 1][1] == 'leaq':
        if body[i + 1][2] != [m, '%r11']:
            return None
    elif body[i + 1][1] != 'movq' or body[i + 1][2] != [q.group(2), '%r11'] or q.group(1):
        return None
    over = re.search(r'\+0x([0-9a-f]+)>', body[i - 1][2][0]) if body[i - 1][1] == 'je' else None
    if not over or body[0][0] + int(over.group(1), 16) != body[i + 5][0]:
        return None
    if op == 'movups':
        if [text(i - 5), text(i - 4), text(i - 3), text(i - 2)] != ['movups %s,%%xmm5' % m, 'pcmpeqb %s,%%xmm5' % value, 'pmovmskb %xmm5,%r10d', 'addw $1,%r10w'] or value == '%xmm5':
            return None
    elif body[i - 2][1:3] != ['cmp' + op[3:], [value, m]] or value[0] != '%':
        return None
    return (int(q.group(1) or '0', 0), q.group(2)), 4


def check(path, lines, code, script):
    rows = sorted(struct.iter_unpack('<II', open(lines, 'rb').read()), key=lambda r: r[0])   # (of equal places the last is the one with the code)
    path, jumps = without_tables(path, rows)
    bad, counts, k = [], {'marked': 0, 'plain through SP': 0, 'by their own C': 0, 'to the context': 0, 'functions': 0}, 0
    places = set()
    for name, body in disassemble(path):
        if not name.startswith(('g_', 'f_', 'u_')):
            continue
        counts['functions'] += 1
        context = '%rcx'
        for row in body[:16]:
            if row[1] == 'movq' and row[2] == ['%rcx', '%rbx']:
                context = '%rbx'
        pc, calls, plain, own, last, prev = None, [], [], 0, None, None

        def settle():
            nonlocal calls, plain, own, last
            if pc is None or pc >= 0xFFFFFFFE:
                if calls or plain:
                    bad.append((name, hex(place), 'a store outside an instruction', calls, plain))
            else:
                w, = struct.unpack_from('<I', code, pc)
                kind, rn, size, n = guest(w)
                marked = kind == 2 or kind == 1 and (script or rn != 31)
                if own:
                    if own != w or calls or plain:
                        bad.append((name, hex(pc), '%08x: another word\'s C, or a store beside it' % w, calls, plain))
                    counts['by their own C'] += kind > 0
                elif kind == 3:
                    bad.append((name, hex(pc), '%08x: an exclusive store or a structure not by its own C' % w, calls, plain))
                elif marked:
                    if [c[1] for c in calls] != [size] * n or plain or kind == 2 and any(c[0] != 'l' for c in calls):
                        bad.append((name, hex(pc), '%08x: %d marked stores of %d bytes wanted' % (w, n, size), calls, plain))
                    elif n == 2 and not (calls[0][2][1:] == calls[1][2][1:] and calls[1][2][0] - calls[0][2][0] == size):
                        bad.append((name, hex(pc), '%08x: the pair\'s second is not beside its first' % w, calls, plain))
                    counts['marked'] += len(calls)
                elif kind:
                    if plain != [size] * n or calls:
                        bad.append((name, hex(pc), '%08x: %d plain stores of %d bytes wanted' % (w, n, size), calls, plain))
                    counts['plain through SP'] += len(plain)
                elif calls or plain:
                    bad.append((name, hex(pc), '%08x: no store, but the code has one' % w, calls, plain))
            calls, plain, own, last = [], [], 0, None

        place = body[0][0] if body else 0
        while k + 1 < len(rows) and rows[k + 1][0] < place:
            k += 1
        if k < len(rows) and rows[k][0] < place:
            k += 1
        places.update(row[0] for row in body)
        skip = 0
        for i, (place, op, args, sym) in enumerate(body):
            if k < len(rows) and rows[k][0] <= place:
                settle()
                while k + 1 < len(rows) and rows[k + 1][0] <= place:
                    k += 1
                pc = rows[k][1]
                k += 1
            if skip:                                       # (a mark `inline` has seen: none of its rows begins an instruction)
                skip -= 1
                prev = (place, op, args, sym)
                continue
            if op.startswith('call') and sym:
                if sym.startswith(('occ_w', 'occ_l')):
                    t = sym[5:].split('_')
                    if last is None or prev[1] not in ('leaq', 'movq') or prev[2][-1] != '%r11':
                        bad.append((name, hex(place), 'no address put in r11 right before ' + sym, [], []))
                    calls.append((sym[4], int(t[0]) // 8, last or (0,)))
                    last = None
                elif sym.startswith('ow_'):
                    own = int(sym.rsplit('_', 1)[1], 16)
            elif args:
                if any(a.startswith('%xmm') for a in args) and any(MEM.search(a) for a in args) and not UNALIGNED.match(op):
                    bad.append((name, hex(place), 'memory that must be aligned: %s %s' % (op, args), [], []))
                m = MEM.search(args[-1])
                if m and op == 'leaq':
                    m = None
                if args[-1] == '%r11' and op in ('leaq', 'movq'):
                    q = MEM.search(args[0])
                    last = (int(q.group(1) or '0', 16) if q.group(1)[-2:-1] != '' and 'x' in q.group(1) else int(q.group(1) or '0'), q.group(2)) if q else (0, '(' + args[0])
                    last = (last[0], last[1].strip('()'))
                if m and not READS.match(op):
                    base = m.group(2).split(',')
                    d = int(m.group(1), 0) if m.group(1) not in ('', '-') else 0
                    if base[0] == '%rsp' and len(base) == 1:
                        pass
                    elif base[0] == context:
                        counts['to the context'] += 1
                        if len(base) > 1 or not 0 <= d < 848:
                            bad.append((name, hex(place), 'a write beside the context: %s %s' % (op, args), [], []))
                    else:
                        it = None if script or len(args) != 2 else inline(body, i)
                        if it:
                            calls.append(('w', WIDTH.get(op, 0), it[0]))
                            skip = it[1]
                        else:
                            plain.append(WIDTH.get(op, 0))
            prev = (place, op, args, sym)
        settle()
    bad += [('', hex(at), 'a jump table\'s entry that is no instruction: %x' % to, [], []) for at, to in jumps if to not in places]
    return bad, counts


if __name__ == '__main__':
    found, n = check(sys.argv[1], sys.argv[2], open(sys.argv[3], 'rb').read(), sys.argv[4] == 'script')
    print(n)
    for f in found[:20]:
        print(f)
    sys.exit(bool(found))
