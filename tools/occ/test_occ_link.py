#!/usr/bin/env python3
"""Is our compiler's code whole and in its place in a linked game DLL? Links the objects of a build made with the switch on once more, into
a DLL of its own with a list of its symbols, and looks at each function of the table the runtime calls through.

    python test_occ_link.py --work WORK [--as GEN_OF_A_BUILD_WITHOUT_THE_SWITCH]

WORK is the build's work folder. Checked: the DLL is the build's own (byte for byte, but for the linker's own stamps); the table holds the
functions, in the order, of the table's source (--as: and of another build's); each entry leads to the function of that address; our objects'
code stands in the DLL as it is in the object, with each relocated place leading to the symbol the object names; every function not on the
hot list and not left to clang is ours. No game is started."""
import argparse, json, os, re, struct, subprocess, sys
A = argparse.ArgumentParser(); A.add_argument('--work', required=True); A.add_argument('--as', dest='other'); A = A.parse_args()
sys.argv = [sys.argv[0], '--work', A.work]
WORK = os.path.abspath(A.work); bad = []; quiet = False; facts = ''


def check(ok, text):
    if not ok or not quiet: print('%s %s' % ('ok   ' if ok else 'WRONG', text), flush=True)
    ok or bad.append(text)


def image(path):
    """the DLL as it lies in memory, and its base"""
    d = open(path, 'rb').read(); pe = struct.unpack_from('<I', d, 60)[0]; n, opt = struct.unpack_from('<H', d, pe + 6)[0], struct.unpack_from('<H', d, pe + 20)[0]
    base = struct.unpack_from('<Q', d, pe + 48)[0]; m = bytearray(struct.unpack_from('<I', d, pe + 80)[0])
    for i in range(n):
        vs, va, rs, raw = struct.unpack_from('<IIII', d, pe + 24 + opt + 40 * i + 8); k = min(vs, rs); m[va:va + k] = d[raw:raw + k]
    return m, base, d


def relocs(path):
    """(.text, [(place, type, symbol)], {symbol of .text: place}) of one object"""
    d = open(path, 'rb').read(); _m, _ns, _t, ptab, nsym, opt = struct.unpack_from('<HHIIIH', d); strings = ptab + nsym * 18
    names, defs, i = {}, {}, 0
    while i < nsym:
        n, value, sect, _ty, cl, aux = struct.unpack_from('<8sIhHBB', d, ptab + i * 18)
        if n[:4] == b'\0\0\0\0': o = strings + struct.unpack_from('<I', n, 4)[0]; s = d[o:d.index(b'\0', o)].decode()
        else: s = n.rstrip(b'\0').decode()
        names[i] = s, sect, value, cl
        if sect == 1 and cl in (2, 3) and not s.startswith('.'): defs[s] = value
        i += 1 + aux
    _n, _vs, _va, size, raw, rel, _l, nrel, _nl, chars = struct.unpack_from('<8sIIIIIIHHI', d, 20 + opt)
    if chars & 0x01000000: nrel, rel = struct.unpack_from('<I', d, rel)[0] - 1, rel + 10
    return bytearray(d[raw:raw + size]), [(va, ty, names[sym]) for va, sym, ty in struct.iter_unpack('<IIH', d[rel:rel + nrel * 10])], defs


def one(name, build):
    main_, mod = name == 'main', '' if name == 'main' else '_' + name; folder = 'obj_r1_data' if main_ else 'obj_nro_eh_o2r1/' + name
    file, gen = ('ssbu_game_r1.dll', 'gen_eh_o2') if main_ else ('nro_bin_eh_o2r1/%s.dll' % name, 'gen_nro_eh_o2/' + name)
    out = os.path.join(WORK, '_linked'); os.makedirs(out, exist_ok=True); dll = os.path.join(out, os.path.basename(file))        # (its own name stands in it)
    mp = os.path.join(out, 'test.map')
    libs = [os.path.join('obj_nocrt', n + '.lib') for n in ('ucrtbase_min', 'ntdll_min')]
    r = subprocess.run([build.LLD_LINK, '/dll', '/noentry', '/nodefaultlib', '/machine:x64', '/out:' + dll, '@' + folder + '/link.rsp', *libs, *(['/implib:' + os.path.join(out, 'ssbu_game_r1.lib')] if main_ else []), '/lldmap:' + mp], capture_output=True, text=True, errors='replace')
    if r.returncode: raise SystemExit('the link failed: ' + (r.stdout + r.stderr)[-800:])
    m, base, raw = image(dll); _m, _b, theirs = image(file)
    n = sum(a != b for a, b in zip(raw, theirs)) if raw != theirs else 0
    check(len(raw) == len(theirs) and n <= 8, 'the DLL with a list is the build\'s: %d bytes, %d differ (the date)' % (len(raw), n))
    where, of, piece = {}, {}, '?'
    for l in open(mp, errors='replace'):
        q = re.match(r'([0-9a-f]{8}) [0-9a-f]{8} +\d+ {1,}(\S.*)$', l)
        if q and ':(' in q[2]: piece = q[2].split(':(')[0].replace('\\', '/').split('/')[-1]
        elif q and not q[2].startswith('.'): where[q[2].strip()] = int(q[1], 16); of[q[2].strip()] = piece
    row = re.compile(r'\{ *(0x[0-9a-fA-F]+)(?:ULL|ull|u|ul)?, *(\w+) *\}')
    def tables(gen):
        t = open(os.path.join(gen, 'table.c')).read(); k = t.index('NroResume resume_table_'); return [[(int(a, 16), f) for a, f in row.findall(x)] for x in (t[:k], t[k:])]
    source, again = tables(gen)
    count = struct.unpack_from('<I', m, where['fn_table_count' + mod])[0]; t = where['fn_table' + mod]
    table = [struct.unpack_from('<QQ', m, t + 16 * i) for i in range(count)]
    check(count == len(source) > (100000 if main_ else 50), 'the table: %d functions, %d in its source' % (count, len(source)))
    check([a for a, _p in table] == [a for a, _f in source], 'the same functions in the same order')
    if A.other:
        check(tables(A.other if main_ else os.path.join(os.path.dirname(os.path.abspath(A.other)), gen)) == [source, again], 'both tables are the other build\'s')
    wrong = [f for (_a, p), (_b, f) in zip(table, source) if p - base != where.get(f)]
    check(not wrong, 'each entry leads to its own function (%d do not: %s)' % (len(wrong), wrong[:4]))
    wrong = [f for a, f in source if f != 'f_%x' % a]; check(not wrong, 'and is named after its address (%d are not)' % len(wrong))
    count = struct.unpack_from('<I', m, where['resume_count_' + name])[0]; t = where['resume_table_' + name]; pads = [struct.unpack_from('<QQ', m, t + 16 * i) for i in range(count)]
    check([(a, p - base) for a, p in pads] == [(a, where.get(f)) for a, f in again], 'the %d landing places lead to their functions' % count)
    by = {}
    for _a, f in source: by[of.get(f, '?')] = by.get(of.get(f, '?'), 0) + 1
    ours = sum(v for k, v in by.items() if k == 'code.obj' or k.startswith('stubs'))
    global facts; facts = '%d functions, %d ours, %d landing places' % (len(source), ours, len(again))
    if main_: print('      from code.obj %d, all of ours %d, from %d other objects %d; largest others %s' % (by.get('code.obj', 0), ours, len([k for k in by if k != 'code.obj' and not k.startswith('stubs')]), len(source) - ours, sorted(((v, k) for k, v in by.items() if k != 'code.obj'), reverse=True)[:5]))
    text, places, defs = relocs('obj_occ/%s/code.obj' % name); at = {where[s] - v for s, v in defs.items() if s in where}
    check(len(at) == 1, 'our code lies in one piece'); at = at.pop(); there = bytearray(m[at:at + len(text)]); odd, seen, unknown = [], 0, {}
    for va, ty, (s, sect, value, _cl) in places:
        k = 8 if ty == 1 else 4; add = struct.unpack_from('<q' if k == 8 else '<i', text, va)[0]; got = struct.unpack_from('<q' if k == 8 else '<i', there, va)[0]
        to = at + value if sect == 1 else where.get(s, where.get('__imp_' + s))
        if to is None: unknown[s] = unknown.get(s, 0) + 1
        elif ty == 1: want = base + to + add
        elif ty == 3: want = to + add
        elif 4 <= ty <= 9: want = to + add - (at + va + ty)
        else: want = None; unknown['type %d' % ty] = unknown.get('type %d' % ty, 0) + 1
        if to is not None and want is not None:
            seen += 1
            if want != got: odd.append((hex(va), ty, s))
        text[va:va + k] = there[va:va + k] = bytes(k)
    check(text == there, 'its %d bytes stand in the DLL as in the object, but for the relocated places' % len(text))
    check(not odd and not unknown, '%d relocated places lead where the object says (%d do not: %s; not to be told: %s)' % (seen, len(odd), odd[:4], dict(sorted(unknown.items(), key=lambda x: -x[1])[:6])))
    for x in os.listdir(out): os.remove(os.path.join(out, x))
    os.rmdir(out)


def main():
    global quiet
    os.chdir(WORK); sys.path.insert(0, WORK)
    import build
    for name in ['main'] + [e['name'] for e in json.load(open('ro_study/nro_map.json'))]:
        n = len(bad); quiet = name != 'main'
        one(name, build)
        if quiet: print('%s %s: %s' % ('ok   ' if len(bad) == n else 'WRONG', name, facts), flush=True)
    print('%d wrong' % len(bad)); sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
