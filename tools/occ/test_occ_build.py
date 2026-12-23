"""The build with RECOMP_OCC=1 (occ_build.py), checked on a few modules in a work folder of its own.

    test_occ_build.py --work DIR [--jobs 4] [--parts same,switches,sdk,hash,refuse] [--sample 3000] [--modules all|name,..]
                      [--differ FILE: the functions that differ are written there]

DIR: laid out by the stage step with the switch on (runtime, tools/lifter, tools/nro, tools/occ as occ/, ro_study/nro and
nro_map.json, sdklift_gen.c), the environment that of setup.py's build_env. Its own nro_map.json is cut down to three modules in
a copy. What each part shows:
  same      code.obj holds the code the sweep runs (occsweep.py's settings), byte for byte, for main and the modules
  switches  occ.cflags (the sweep's reference) says what build_opt.py says; other switches, another system: refused; the game code
  sdk       the parts of sdklift_gen.c hold the same functions, text for text
  hash      a module that is another file than the hot list's goes to clang, whole, and is lifted by the usual lifter
  refuse    a function our compiler leaves goes to clang by itself, and the module links
            a function nobody compiles, or two do, stops the link; so does an object with one bit changed"""
import hashlib
import json
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import time

arg = lambda k, d=None: sys.argv[sys.argv.index(k) + 1] if k in sys.argv else d
WORK = os.path.abspath(arg('--work', '.'))
OCC = os.path.join(WORK, 'occ')
os.chdir(WORK)
sys.path[:0] = [OCC, WORK, os.path.join(WORK, 'ro_study')]
SMALL, OTHER, THIRD = 'lua2cpp_mario', 'lua2cpp_kirby', 'lua2cpp_common'
bad = []


def check(ok, text):
    print('%s %s' % ('ok   ' if ok else 'WRONG', text), flush=True)
    ok or bad.append(text)


def coff(path):
    """{function: (its bytes with every relocated place zero, [(place, type, symbol, what stood there)])} of .text"""
    d = open(path, 'rb').read()
    _m, ns, _t, ptab, nsym, opt = struct.unpack_from('<HHIIIH', d)
    strings = ptab + nsym * 18

    def name(b):
        return b.rstrip(b'\0').decode() if b[:4] != b'\0\0\0\0' else d[strings + struct.unpack_from('<I', b, 4)[0]:d.index(b'\0', strings + struct.unpack_from('<I', b, 4)[0])].decode()
    syms, funcs, i, at_index = [], [], 0, {}
    while i < nsym:
        n, value, sect, _ty, _cl, aux = struct.unpack_from('<8sIhHBB', d, ptab + i * 18)
        at_index[i] = name(n)
        if sect == 1 and re.match(r'[fgu]_[0-9a-f]+$', at_index[i]):
            funcs.append((value, at_index[i]))
        i += 1 + aux
    _n, _vs, _va, size, raw, rel, _l, nrel, _nl, chars = struct.unpack_from('<8sIIIIIIHHI', d, 20 + opt)
    if chars & 0x01000000:                                 # (more than 65,535: the number stands in the first)
        nrel, rel = struct.unpack_from('<I', d, rel)[0] - 1, rel + 10
    text = bytearray(d[raw:raw + size])
    places = []
    for va, sym, ty in struct.iter_unpack('<IIH', d[rel:rel + nrel * 10]):
        n = 8 if ty == 1 else 4
        places.append((va, ty, at_index[sym], bytes(text[va:va + n])))
        text[va:va + n] = bytes(n)
    places.sort()
    funcs.sort()
    import bisect
    out, ends = {}, sorted({v for v, _n in funcs} | {size})
    keys = [p[0] for p in places]
    for v, n in funcs:
        e = ends[bisect.bisect_right(ends, v)]
        out[n] = bytes(text[v:e]), [(p[0] - v,) + p[1:] for p in places[bisect.bisect_left(keys, v):bisect.bisect_left(keys, e)]], v
    return out


def same_code(swept, made, at, shift=0):
    """Two functions of coff(): equal, but for calls and jumps to functions of the same object, which only the build's object holds
    as distances: each must lead to the very function the sweep's object names (at: {function: its place in the build's object}).
    shift: the call sites' words ($cache) are numbered from the start of the object: how much further on the build's are."""
    move = lambda p: p[:3] + (struct.pack('<i', struct.unpack('<i', p[3])[0] - shift),) if p[2] == '$cache' else p
    code, places, v = bytearray(made[0]), dict((p[0], move(p)) for p in made[1]), made[2]
    for p in swept[1]:
        if p[0] not in places and p[1] == 4 and p[2][:2] in ('f_', 'u_') and p[3] == bytes(4):
            if v + p[0] + 4 + struct.unpack_from('<i', code, p[0])[0] != at.get(p[2]):
                return False
            code[p[0]:p[0] + 4] = bytes(4)
            places[p[0]] = p
    return bytes(code).rstrip(b'\xcc') == swept[0].rstrip(b'\xcc') and sorted(places.values()) == swept[1]      # (0xcc: up to the next one's start)


def build(*args, env=None, module='occ/occ_build.py'):
    r = subprocess.run([sys.executable, module, *args], capture_output=True, text=True, errors='replace', env=dict(os.environ, **(env or {})))
    return r.returncode, r.stdout + r.stderr


def copy(name):
    """a second work folder with three modules"""
    to = os.path.join(os.path.dirname(WORK), os.path.basename(WORK) + '_' + name)
    if os.path.isdir(to):
        shutil.rmtree(to)
    skip = {'ro_study', 'obj_occ', 'gen_eh_o2', 'gen_nro_eh_o2', 'nro_bin_eh_o2r1', 'obj_nro_eh_o2r1', 'obj_r1', 'obj_r1_big', 'obj_r1_tu', 'obj_r1_data', 'obj_r1_data_tu'}
    shutil.copytree(WORK, to, ignore=lambda d, names: [n for n in names if d == WORK and n in skip or n.endswith('.dll')])
    ro = os.path.join(to, 'ro_study')
    os.makedirs(os.path.join(ro, 'nro'))
    for n in os.listdir(os.path.join(WORK, 'ro_study')):
        p = os.path.join(WORK, 'ro_study', n)
        if os.path.isfile(p):
            shutil.copy(p, ro)
    m = [e for e in json.load(open(os.path.join(ro, 'nro_map.json'))) if e['name'] in (SMALL, OTHER, THIRD)]
    json.dump(m, open(os.path.join(ro, 'nro_map.json'), 'w'))
    for e in m:
        shutil.copy(os.path.join(WORK, 'ro_study', 'nro', e['file']), os.path.join(ro, 'nro'))
    return to


def same():
    """Our objects against the code the sweep has: the same compiler, asked as occsweep.py asks it, for parts of the functions."""
    import occ
    import occ_build
    import occ_lift
    os.environ['RECOMP_OCC_DIR'] = occ_build.OUT
    entries = {e['name']: e for e in json.load(open('ro_study/nro_map.json'))}
    rng = random.Random(1)
    for name in (['main'] + sorted(entries) if arg('--modules') == 'all' else (arg('--modules') or 'main,%s,%s' % (SMALL, THIRD)).split(',')):
        L, env = occ_lift.lifter_of(name, entries.get(name), 'ro_study')
        if name == 'main':
            import recomp_eh
        m = occ_lift.Module(name, L, env, recomp_eh.eh_info() if name == 'main' else L.eh_info())
        made = coff(os.path.join('obj_occ', name, 'code.obj'))
        ours = [f for f in m.code if 'f_%x' % (m.base + f[0]) in made]
        made_n = len(ours)
        n = min(len(ours), int(arg('--sample', '3000')))
        k = rng.randrange(max(1, len(ours) - n))
        part = ours[k:k + n]                               # (a stretch of functions, as the sweep's parts are)
        c = occ.Module(L.IMG[L.FILE_OFF:] if name == 'main' else L.IMG, m.base, part, m.functions, m.pads, L, name == 'main', re.sub(r'\W', '_', name))
        c.open = True
        path = os.path.join('obj_occ', 'sweep_%s.obj' % name)
        done, left, _s = c.compile(part, path)
        swept = coff(path)
        os.remove(path)
        at = {k: x[2] for k, x in made.items()}
        # the two bytes before a function with landing pads (xor edx, edx: its f_, which has no name in the sweep's object) are its own
        marks = {swept['g_%x' % (m.base + f[0])][2] for f in done if f[2] == occ.TWO}
        for k, x in list(swept.items()):
            if x[2] + len(x[0]) in marks:
                if x[0][-2:] == b'\x31\xd2':
                    swept[k] = (x[0][:-2],) + x[1:]
        where = lambda x: [struct.unpack('<i', p[3])[0] for p in x[1] if p[2] == '$cache']
        shift = next((b[0] - a[0] for a, b in ((where(swept['g_%x' % (m.base + f[0])]), where(made[('u_%x' if f[2] else 'f_%x') % (m.base + f[0])])) for f in done) if a and b), 0)
        differ = [f for f in done if not same_code(swept['g_%x' % (m.base + f[0])], made[('u_%x' if f[2] else 'f_%x') % (m.base + f[0])], at, shift)]
        heads = [f for f in done if f[2]]                  # (f_ of a function with landing pads, which the sweep enters by its u_)
        wrong = 0
        for a, _z, kind in heads:
            code, places, v = made['f_%x' % (m.base + a)]
            u = 'u_%x' % (m.base + a)
            if kind == occ.TWO:                            # xor edx, edx, and on into u_
                wrong += code != b'\x31\xd2' or at[u] != v + 2
            else:                                          # lea rdx, u_; jmp nro_catch_call
                to = [p[2] for p in places if p[0] == 3] == [u] or v + 7 + struct.unpack_from('<i', code, 3)[0] == at[u]
                wrong += code[:3] != b'\x48\x8d\x15' or not to or code[7:].rstrip(b'\xcc') != b'\xe9\0\0\0\0' or [p[2] for p in places if p[0] == 8] != ['nro_catch_call']
        check(not wrong, '%s: %d entries of functions with landing pads, %d through nro_catch_call' % (name, len(heads), sum(f[2] == occ.CATCH for f in heads)))
        some = done[len(done) // 2]                       # (and the comparison sees one wrong byte)
        x = swept['g_%x' % (m.base + some[0])]
        check(not same_code((bytes([x[0][0] ^ 1]) + x[0][1:],) + x[1:], made[('u_%x' if some[2] else 'f_%x') % (m.base + some[0])], at, shift), 'a changed byte would be seen')
        check(not differ and not left and len(done) == n, '%s: %d of the %d functions of code.obj are the swept code (%d with landing pads)%s' % (
            name, n, made_n, sum(bool(f[2]) for f in done), ', %d DIFFER, first %x' % (len(differ), m.base + differ[0][0]) if differ else ''))
        if differ and arg('--differ'):
            with open(arg('--differ'), 'a') as f:
                f.write(name + ' ' + ' '.join('%x' % (m.base + x[0]) for x in differ) + '\n')


def switches():
    import build_opt
    import occ
    import occ_build
    main, nro = occ_build.flags()
    plain = lambda f: sorted(x for x in f if x[:2] in ('-D', '-f') or x == '-w' if x not in ('-DGAME_NOCRT', '-DRECOMP_ICACHE'))
    check(plain(main) == sorted(occ.cflags(True)) and plain(nro) == sorted(occ.cflags(False)) and occ.HELPER_OPT in main, 'the sweep\'s reference is compiled with the build\'s switches')
    seen = []
    build_opt.run_limited = lambda cmd, *a, **k: (seen.append(cmd), (0, '', 0.0))[1]
    build_opt.compile_big('x.c', os.path.join(WORK, 'obj_occ', 'x.obj'), build_opt.main_base_flags())
    have = seen[0][seen[0].index('-c') + 1:-3]
    check(sorted(have) == sorted(main[1:]), 'and those are what a cold unit of today\'s build gets (compile_big)')
    for what, env in (('a line-mark build', {'RECOMP_CFLAGS': '-DR1_MARK -DR1_LINEMARK'}), ('a memo build', {'RECOMP_CFLAGS': '-DR1_MARK -DR1_MEMO'}),
                      ('a read-count build', {'RECOMP_CFLAGS': '-DR1_MARK -DR1_RDCOUNT'}), ('no marks', {'RECOMP_CFLAGS': ''}), ('the old NEON helpers', {'RECOMP_NEON_VEC': '0'}),
                      ('the NEON check', {'RECOMP_NEON_CHECK': '1'}), ('Linux', {'RECOMP_TARGET': 'linux'}), ('macOS', {'RECOMP_TARGET': 'macos'}),
                      ('a coverage build', {'RECOMP_NRO_COVERAGE': '1'}), ('no icache', {'RECOMP_ICACHE': '0'})):
        r, out = build('-c', 'import sys; sys.path[:0]=["occ",".","ro_study"]; import occ_build; occ_build.flags(); print("TAKEN")', module='-B', env=env)
        check(r and 'RECOMP_OCC' in out and 'TAKEN' not in out, 'refused: ' + what)
    import game_code
    env = {k: v for k, v in os.environ.items() if not k.startswith('RECOMP_OCC')}
    codes = {what: game_code.dll_code(env=dict(env, **e)) for what, e in (
        ('off', {}), ('off (0)', {'RECOMP_OCC': '0'}), ('on', {'RECOMP_OCC': '1'}), ('on, counting', {'RECOMP_OCC': '1', 'RECOMP_OCC_COUNT': '1'}),
        ('on, another list', {'RECOMP_OCC': '1', 'RECOMP_OCC_LIST': os.path.join(OCC, 'occ_marks.S')}))}
    print('      ', codes)
    check(codes['off'] == codes['off (0)'] and len(set(codes.values())) == 4 and len({c[:9] for c in codes.values()}) == 1, 'the game code: off is one, on another, with a count or another list others again')


def sdk():
    import occ_sdk
    text = open('sdklift_gen.c').read()
    get = lambda t: re.findall(r'(?ms)^(?:static )?(void f_[0-9a-f]+\(Ctx \*c\) \{\n.*?\n\})$', t)
    parts = occ_sdk.split(text, 8)
    check([x for p in parts for x in get(p)] == get(text) and len(get(text)) > 1000, 'the SDK: %d functions in %d files, text for text, in order' % (len(get(text)), len(parts)))
    tail = text[text.index('const char *const sdk_host_names'):]
    check(parts[-1].endswith(tail) and not any('sdk_fns[]' in p for p in parts[:-1]), 'its tables in the last file')
    check(all(p.count('#define call_indirect sdk_call_indirect') == 1 for p in parts), 'indirect calls go through sdk_dispatch in every file')


def small(name, env):
    """three modules lifted and two linked in a folder of its own: (folder, output)"""
    to = copy(name)
    env = dict(env, RECOMP_COVERAGE=os.path.join(to, 'obj_occ', 'coverage_main.txt'), RECOMP_NRO_COVERAGE_LIST=os.path.join(to, 'obj_occ', 'coverage_nro.txt'))
    e = dict(os.environ, **env)
    r = subprocess.run([sys.executable, 'occ/occ_build.py', 'lift', arg('--jobs', '4')], cwd=to, capture_output=True, text=True, errors='replace', env=e)
    q = subprocess.run([sys.executable, 'build_opt.py', 'nro', arg('--jobs', '4'), SMALL, OTHER], cwd=to, capture_output=True, text=True, errors='replace', env=e)
    return to, e, r.returncode, r.stdout + r.stderr, q.returncode, q.stdout + q.stderr


def altered_list(name, change):
    path = os.path.join(WORK, 'list_%s.txt' % name)
    lines = [change(l) for l in open(os.path.join(OCC, 'hot', '13.0.4.txt'))]
    open(path, 'w').write(''.join(lines))
    return path


def hash_():
    """main's and one module's hash changed by one digit: both whole to clang, the others ours."""
    def change(l):
        if l.startswith(('main ', SMALL + ' ')):
            p = l.split(' ')
            p[1] = ('0' if p[1][0] != '0' else '1') + p[1][1:]
            return ' '.join(p)
        return l
    to, e, r, out, q, out2 = small('hash', {'RECOMP_OCC_LIST': altered_list('hash', change)})
    check(r == 0 and 'main: compiled by clang' in out and SMALL + ': compiled by clang' in out and OTHER + ': compiled by clang' not in out, 'wrong hash: main and %s go to clang, whole' % SMALL)
    check(q == 0 and os.path.isfile(os.path.join(to, 'nro_bin_eh_o2r1', SMALL + '.dll')), 'and %s is lifted, compiled and linked as today' % SMALL)
    today = '--today' in sys.argv and arg('--today')
    if today:
        for sub in ('gen_eh_o2', os.path.join('gen_nro_eh_o2', SMALL)):
            a, b = os.path.join(to, sub), os.path.join(today, sub)
            na = sorted(n for n in os.listdir(a) if n.endswith(('.c', '.h')))
            check(na == sorted(n for n in os.listdir(b) if n.endswith(('.c', '.h'))) and all(open(os.path.join(a, n), 'rb').read() == open(os.path.join(b, n), 'rb').read() for n in na),
                  '%s: %d files, all as in today\'s build' % (sub, len(na)))
        ver = os.path.basename(os.environ['RECOMP_BIN'])
        read = lambda p: {int(x, 16) for x in open(p) if x.strip() and x[0] != '#'}
        check(read(os.path.join(to, 'obj_occ', 'coverage_main.txt')) == read(os.path.join(to, 'coverage', ver + '.txt')), 'main\'s list for clang -O1 is today\'s')
    shutil.rmtree(to)


def refuse():
    """Two functions left on purpose: they go to clang, once each; then one that nobody makes and one made twice."""
    import occ_lift
    entry = {e['name']: e for e in json.load(open('ro_study/nro_map.json'))}[SMALL]
    L, env = occ_lift.lifter_of(SMALL, entry, 'ro_study')
    m = occ_lift.Module(SMALL, L, env, L.eh_info())
    hot = {int(x, 16) for l in open(os.path.join(OCC, 'hot', '13.0.4.txt')) if l.startswith(SMALL + ' ') for x in l.split()[2:]}
    two = [next(f[0] for f in m.code[50:] if f[0] not in hot and f[2]), next(f[0] for f in m.code[200:] if f[0] not in hot and not f[2])]
    to, e, r, out, q, out2 = small('refuse', {'RECOMP_OCC_REFUSE': '%s:%s' % (SMALL, ','.join('%x' % a for a in two))})
    made = coff(os.path.join(to, 'obj_occ', SMALL, 'code.obj'))
    text = ''.join(open(os.path.join(to, 'gen_nro_eh_o2', SMALL, n)).read() for n in os.listdir(os.path.join(to, 'gen_nro_eh_o2', SMALL)) if n.startswith('c_'))
    names = ['f_%x' % (m.base + a) for a in two]
    check(r == 0 and all(n not in made and len(re.findall(r'(?m)^void %s\(Ctx \*c\) \{' % n, text)) == 1 for n in names), 'refused on purpose: %s are in the C for clang, not in our object' % ' '.join(names))
    dll = os.path.join(to, 'nro_bin_eh_o2r1', SMALL + '.dll')
    check(q == 0 and os.path.isfile(dll), 'and the module links')
    # nobody's: one of them taken out of the C and compiled again
    for f in os.listdir(os.path.join(to, 'gen_nro_eh_o2', SMALL)):
        p = os.path.join(to, 'gen_nro_eh_o2', SMALL, f)
        t = open(p).read()
        k = t.find('void %s(Ctx *c) {' % names[1])
        if f.startswith('c_') and k >= 0:
            end = t.index('\n}', k) + 2
            open(p, 'w').write(t[:k] + t[end:])
            os.utime(p, (time.time() + 5, time.time() + 5))
            q = subprocess.run([sys.executable, 'build_opt.py', 'nro', '4', SMALL], cwd=to, capture_output=True, text=True, errors='replace', env=e)
            check(q.returncode != 0 and 'undefined symbol: ' + names[1] in q.stdout + q.stderr, 'a function nobody makes stops the link: %s' % re.findall(r'.*undefined symbol.*', q.stdout + q.stderr)[:1])
            other = next(n for n in made if n[:2] == 'f_')
            open(p, 'w').write(t + 'void %s(Ctx *c) { }\n' % other)
            os.utime(p, (time.time() + 9, time.time() + 9))
            q = subprocess.run([sys.executable, 'build_opt.py', 'nro', '4', SMALL], cwd=to, capture_output=True, text=True, errors='replace', env=e)
            check(q.returncode != 0 and 'duplicate symbol' in q.stdout + q.stderr, 'one made twice too: %s' % re.findall(r'.*duplicate symbol.*', q.stdout + q.stderr)[:1])
            break
    # a damaged object
    p = os.path.join(to, 'obj_occ', OTHER, 'code.obj')
    d = bytearray(open(p, 'rb').read())
    d[len(d) // 2] ^= 1
    open(p, 'wb').write(d)
    os.remove(os.path.join(to, 'nro_bin_eh_o2r1', OTHER + '.dll'))
    q = subprocess.run([sys.executable, 'build_opt.py', 'nro', '4', OTHER], cwd=to, capture_output=True, text=True, errors='replace', env=e)
    check('is damaged or gone' in q.stdout + q.stderr and not os.path.isfile(os.path.join(to, 'nro_bin_eh_o2r1', OTHER + '.dll')), 'one bit changed in an object of ours: not linked')
    shutil.rmtree(to)


if __name__ == '__main__':
    os.environ.setdefault('OPENBLAS_NUM_THREADS', '1')
    os.environ['RECOMP_OCC'] = '1'
    t0 = time.time()
    for part in arg('--parts', 'same,switches,sdk,hash,refuse').split(','):
        {'same': same, 'switches': switches, 'sdk': sdk, 'hash': hash_, 'refuse': refuse}[part]()
    print('%d wrong, %.0f s' % (len(bad), time.time() - t0))
    sys.exit(bool(bad))
