"""The game compiled with our own compiler (occ_opt.c), for scripts/setup.py with RECOMP_OCC=1 (its default on Windows and Linux).

    python occ_build.py lift [jobs]          in the build's work folder, instead of recomp_eh.py, for main and every script module

Only the functions of the hot list (hot/<game version>.txt) and the few occ_opt.c leaves are lifted to C, into the files and with
the text the whole lift gives them; clang compiles those as before. Every other function goes to obj_occ/<module>/code.obj, with
the statements it has no form for in helpers*.obj, the import stubs in stubs.obj and the page marks' routines in marks.obj.
funcs.h, table.c and imports.c are those of the whole lift, so that a function made twice or by nobody stops the link.

A module that is not the file its hot functions were found in (its sha256) is built the way it is without the switch.
obj_occ/<module>/occ.json, written last, says what the objects were made from; build.py and build_nro.py link what objects() gives.
RECOMP_OCC_LIST: another hot list; RECOMP_OCC_COUNT=1: a count of each function's calls (.occcnt); RECOMP_OCC_REFUSE=<module>:
<offset>,...: functions to leave to clang (a test)."""
import concurrent.futures
import glob
import hashlib
import json
import os
import re
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.dirname(HERE)                               # (HERE is work/occ, staged by setup.py)
RO = os.path.join(WORK, 'ro_study')
OUT = os.path.join(WORK, 'obj_occ')
GEN = os.path.join(WORK, os.environ.get('RECOMP_GEN', 'gen_eh_o2'))
GEN_NRO = os.path.join(WORK, 'gen_nro' + os.environ.get('RECOMP_NRO_GEN_SUFFIX', os.environ.get('RECOMP_NRO_SUFFIX', '_eh')))
MARK = 'occ.json'
HELPERS = 1500                                             # helpers in a file: main has some 7,000
TOOLS = ('occ.py', 'occ_tables.py', 'occ_opt.c', 'occ_marks.S', 'occ_lift.py') + tuple(os.path.join('crt', n) for n in (
    'fltused.c', 'ntdll.def', 'setjmp.h', 'stdio.h', 'stdlib.h', 'string.h', 'ucrtbase.def')) + ('occ_build.py',)
LIFTERS = ('recomp.py', 'recomp_eh.py', 'genflags.py', os.path.join('ro_study', 'recomp_nro.py'), os.path.join('ro_study', 'nro_eh.py'), os.path.join('ro_study', 'nro_entries.json'))
MAY = {'main': {'R1_MARK', 'R1_GAMEDLL', 'RECOMP_ICACHE', 'RECOMP_NEON_VEC', 'RECOMP_NEON_EST', 'GAME_NOCRT'}, 'nro': {'R1_MARK', 'GAME_NOCRT'}}
LINUX = sys.platform.startswith('linux')
if LINUX:                                                  # (with the marks or without: setup.py RECOMP_LINUX_MARKS; NEON's vector forms or not: the same bits)
    _r1 = {'R1_MARK'} if '-DR1_MARK' in os.environ.get('RECOMP_CFLAGS', '').split() else set()
    MAY = {'main': {'RECOMP_ICACHE', 'RECOMP_NEON_VEC', 'RECOMP_NEON_EST', '_GNU_SOURCE'} | (_r1 and _r1 | {'R1_GAMEDLL'}), 'nro': {'_GNU_SOURCE'} | _r1}
MAY_LACK = {'GAME_NOCRT'} | ({'RECOMP_NEON_VEC', 'RECOMP_NEON_EST', '_GNU_SOURCE'} if LINUX else set())
on = lambda: os.environ.get('RECOMP_OCC', '') not in ('', '0')


def hot_file():
    if os.environ.get('RECOMP_OCC_LIST'):
        return os.environ['RECOMP_OCC_LIST']
    return os.path.join(HERE, 'hot', os.path.basename(os.path.normpath(os.environ.get('RECOMP_BIN', 'none'))) + '.txt')


def hot_list():
    """{module: (sha256, [offsets])}, or {} for a game version without a list."""
    if not os.path.isfile(hot_file()):
        return {}
    rows = (l.split() for l in open(hot_file()) if l.strip() and l[0] != '#')
    return {r[0]: (r[1], [int(x, 16) for x in r[2:]]) for r in rows if r[1] != 'left'}


def left_list():
    """{module: [offsets]}: functions our compiler leaves, each to be compiled just as without the switch (-O1 or -O0): the sweep did not get through
    all of their arithmetic, and they ran in fights."""
    if not os.path.isfile(hot_file()):
        return {}
    rows = (l.split() for l in open(hot_file()) if l.strip() and l[0] != '#')
    return {r[0]: [int(x, 16) for x in r[2:]] for r in rows if r[1] == 'left'}


def _digest(paths):
    h = hashlib.sha256()
    for p in paths:
        h.update(os.path.basename(p).encode() + b'\0' + (open(p, 'rb').read().replace(b'\r\n', b'\n') if os.path.isfile(p) else b'none') + b'\0')
    return h.hexdigest()


def code_text(folder=HERE, env=None):
    """What the switch adds to the DLL's game code (tools/lifter/game_code.py): our compiler, the hot list, the count."""
    env = os.environ if env is None else env
    hot = env.get('RECOMP_OCC_LIST')
    lists = [hot] if hot else sorted(glob.glob(os.path.join(glob.escape(folder), 'hot', '*.txt')))      # (escape: a folder named "... [NSZ]" is no pattern)
    return '%s count=%s refuse=%s' % (_digest([os.path.join(folder, n) for n in TOOLS[:-1]] + lists), env.get('RECOMP_OCC_COUNT', '0'), env.get('RECOMP_OCC_REFUSE', ''))


def flags():
    """(clang's arguments for main's cold code, for a script module's): build_opt.py's own. Refuses a build whose switches
    are not those our compiler's code stands for (a diagnostic build, another system)."""
    if os.environ.get('RECOMP_TARGET', '') != ('linux' if LINUX else '') or not (LINUX or os.name == 'nt'):
        raise SystemExit('RECOMP_OCC: our compiler writes objects for Windows and Linux only, each on its own system')
    import build
    import build_nro
    import build_opt
    first = ['-O0'] if LINUX else ['-mno-incremental-linker-compatible', '-O0']      # (no date in the object)
    main = first + build_opt.EXTRA + build_opt.main_base_flags()
    nro = first + build_opt.EXTRA + ['-w', '-fno-strict-aliasing', '-I', WORK] + build.NOCRT_FLAGS + build.PLAT_FLAGS
    for kind, f in (('main', main), ('nro', nro)):
        have = {x[2:] for x in f if x.startswith('-D')}
        need = MAY[kind] - MAY_LACK
        if have - MAY[kind] or need - have:
            raise SystemExit('RECOMP_OCC: our compiler does not stand for this build: %s%s' % (
                'it adds ' + ' '.join(sorted(have - MAY[kind])) if have - MAY[kind] else '', ' it lacks ' + ' '.join(sorted(need - have)) if need - have else ''))
    if build_nro.COVERAGE_BUILD or os.environ.get('RECOMP_PATCHES') or os.environ.get('RECOMP_EXTRA_RESUME') or os.environ.get('RECOMP_NF_FNS'):
        raise SystemExit('RECOMP_OCC: not for a coverage build, a patched lift or RECOMP_NF_FNS')
    return main, nro


def for_asm(args):
    """the same arguments for a .S file: without the header every C file of a Linux build begins with"""
    args = list(args)
    while '-include' in args:
        i = args.index('-include')
        del args[i:i + 2]
    return args


def clang(args):
    import occ
    r = subprocess.run([occ.CLANG, '-c', *args], capture_output=True, text=True, errors='replace')
    if r.returncode:
        raise RuntimeError('clang %s\n%s' % (' '.join(args[-3:]), (r.stdout + r.stderr)[-3000:]))


def _write(path, text):
    """Text mode, as the lifter's files; a file that is already so stays."""
    try:
        with open(path) as f:
            if f.read() == text:
                return
    except (OSError, UnicodeDecodeError):
        pass
    with open(path, 'w') as f:
        f.write(text)


# ---------------------------------------------------------------- one module (in worker processes)
_lifters = {}


def _lifter(name, entry):
    """The lifter set up for a module; the last one stays, main's parts come one after the other."""
    os.chdir(WORK)
    sys.path[:0] = [p for p in (HERE, WORK, RO) if p not in sys.path]
    import occ_lift
    if name not in _lifters:
        _lifters.clear()
        _lifters[name] = occ_lift.lifter_of(name, entry, RO)
    return _lifters[name]


def find(name, entry, sha, hot, gen):
    """The module's functions (an occ_lift.Module) with its tables written, or why the whole module is clang's (a text)."""
    L, env = _lifter(name, entry)
    import occ_lift
    if (L.CODE_SHA if name == 'main' else hashlib.sha256(open(os.path.join(RO, 'nro', os.path.basename(entry['file'])), 'rb').read()).hexdigest()) != sha:
        return 'it is another file than the one of the hot list'
    if name == 'main':
        import recomp_eh
        info = recomp_eh.parse_main_eh()
        with open(recomp_eh.EH_CACHE, 'w') as f:
            json.dump(info, f)
        eh = recomp_eh.eh_info()
    else:
        eh = L.eh_info()
    m = occ_lift.Module(name, L, env, eh)
    code = {f[0] for f in m.code}
    strange = [a for a in hot if a not in code and a not in m.stubs]
    if strange:
        return '%d offsets of the hot list are not its functions (%x)' % (len(strange), strange[0])
    os.makedirs(gen, exist_ok=True)
    m.write_tables(gen)
    m.hot = sorted(set(hot) & code)
    return m


def jump_tables(img, funcs):
    """occ.find_tables of the functions that have such a jump at all (br: 0xd61f....)."""
    import numpy as np
    import occ
    w = np.frombuffer(img, '<u4', len(img) // 4)
    at = np.nonzero((w & 0xFFFFFC1F) == 0xD61F0000)[0] * 4
    start = np.array([f[0] for f in funcs], 'i8')
    some = np.searchsorted(at, start) < np.searchsorted(at, start + np.array([f[1] for f in funcs], 'i8'))
    return occ.find_tables(img, [f for f, x in zip(funcs, some) if x])


def compile_code(name, L, base, code, functions, pads, tables, hot, refuse):
    """code.obj and the helpers' C. Returns (functions left to clang, helpers' files, the first function done, how many, stats)."""
    import occ
    folder, keep = os.path.join('obj_occ', name), set(hot) | set(refuse)       # (a path below work: any characters may lead there)
    c = occ.Module(L.IMG[L.FILE_OFF:] if name == 'main' else L.IMG, base, code, functions, pads, L, name == 'main', re.sub(r'\W', '_', name), tables)
    done, left, stats = c.compile([f for f in code if f[0] not in keep], os.path.join(folder, 'code.obj'))
    words, files = sorted(c.text.items()), []
    for i in range(0, len(words), HELPERS):
        c.text = dict(words[i:i + HELPERS])
        files.append('helpers%d.c' % (i // HELPERS))
        with open(os.path.join(folder, files[-1]), 'w') as f:
            f.write(c.helpers_c())
    return sorted([f[0] for f in left] + [a for a in refuse if a not in hot]), files, base + done[0][0] if done else 0, len(done), stats


def write_c(name, entry, starts, functions, gen):
    """The C of these functions (all that clang gets of their files). Returns the files' names."""
    L, env = _lifter(name, entry)
    import occ_lift
    if starts:
        env.starts = starts
    texts = occ_lift.c_files(L, env, name == 'main', functions)
    for f, text in texts.items():
        _write(os.path.join(gen, f), text)
    return sorted(texts)


def write_stubs(m):
    if m.stubs:
        with open(os.path.join('obj_occ', m.name, 'stubs.S'), 'w') as f:
            f.write(m.stubs_s())
    return ['stubs.S'] if m.stubs else []


def result(base, left, c, helpers, first, count, stats, stubs, hot, t):
    return {'left': [base + a for a in left], 'c': c, 'helpers': helpers, 'first': first, 'functions': count, 'stats': stats, 'stubs': stubs, 'hot': hot,
            'seconds': [round(b - a, 2) for a, b in zip(t, t[1:])]}


def module(name, entry, sha, hot, refuse, gen):
    """A script module, whole."""
    t = [time.time()]
    m = find(name, entry, sha, hot, gen)
    if isinstance(m, str):
        return {'clang': m}
    t.append(time.time())
    tables = jump_tables(m.lifter.IMG, m.code)
    t.append(time.time())
    left, helpers, first, count, stats = compile_code(name, m.lifter, m.base, m.code, m.functions, m.pads, tables, m.hot, refuse)
    t.append(time.time())
    c = write_c(name, entry, None, m.hot + left, gen)
    helpers += write_stubs(m)
    t.append(time.time())
    return result(m.base, left, c, helpers, first, count, stats, len(m.stubs), len(m.hot), t)


def main_find(sha, hot, gen):
    m = find('main', None, sha, hot, gen)
    if isinstance(m, str):
        return m
    return {'base': m.base, 'code': m.code, 'functions': m.functions, 'pads': m.pads, 'starts': m.env.starts, 'hot': m.hot, 'stubs': len(m.stubs), 'files': write_stubs(m)}


def main_tables(funcs):
    L, _env = _lifter('main', None)
    return jump_tables(L.IMG[L.FILE_OFF:], funcs)


def main_code(r, tables, refuse):
    L, _env = _lifter('main', None)
    return compile_code('main', L, r['base'], r['code'], r['functions'], r['pads'], tables, r['hot'], refuse)


def main_all(run, sha, hot, refuse, gen, parts):
    """main, in parts side by side where it can be (run: a call in a worker process, a future)."""
    t = [time.time()]
    r = run(main_find, sha, hot, gen).result()
    if isinstance(r, str):
        return {'clang': r}
    t.append(time.time())
    code = r['code']
    tables = [x for f in [run(main_tables, code[i * len(code) // parts:(i + 1) * len(code) // parts]) for i in range(parts)] for x in f.result()]
    t.append(time.time())
    left, helpers, first, count, stats = run(main_code, r, tables, refuse).result()
    t.append(time.time())
    size, buckets = {f[0]: f[1] for f in code}, {}
    for a in sorted(r['hot'] + left):
        buckets.setdefault(a // 0xC000, []).append(a)      # (whole files: recomp.BUCKET)
    share = [[0, []] for _ in range(parts * 2)]
    for b in sorted(buckets.values(), key=lambda b: -sum(size[a] for a in b)):
        s = min(share, key=lambda s: s[0])
        s[0] += sum(size[a] for a in b)
        s[1] += b
    c = sorted(x for f in [run(write_c, 'main', None, r['starts'], s[1], gen) for s in share if s[1]] for x in f.result())
    t.append(time.time())
    return result(r['base'], left, c, helpers + r['files'], first, count, stats, r['stubs'], len(r['hot']), t)


# ---------------------------------------------------------------- the whole game
def marker(name):
    """The module's occ.json when our compiler made it, else None."""
    try:
        with open(os.path.join(OUT, name, MARK)) as f:
            r = json.load(f)
        return None if 'clang' in r else r
    except (OSError, ValueError):
        return None


def objects(name):
    """The object files of a module for its link ([] when clang makes all of it), each still what was written."""
    r = marker(name) if on() else None
    if not r:
        return []
    out = []
    for f, (size, sha) in r['objects'].items():
        p = os.path.join(OUT, name, f)
        data = open(p, 'rb').read() if os.path.isfile(p) else b''
        if len(data) != size or hashlib.sha256(data).hexdigest() != sha:
            os.remove(os.path.join(OUT, name, MARK))
            raise SystemExit('%s is damaged or gone: the build makes it again when it is started again' % p)
        out.append(p)
    return out


def coverage_files():
    return os.path.join(OUT, 'coverage_main.txt'), os.path.join(OUT, 'coverage_nro.txt')


def lift(jobs):
    t0 = time.time()
    os.environ.setdefault('OPENBLAS_NUM_THREADS', '1')      # (numpy keeps 370 MB for its threads otherwise, in every worker)
    os.environ['RECOMP_OCC_DIR'] = OUT
    sys.path[:0] = [p for p in (HERE, WORK, RO) if p not in sys.path]
    os.chdir(WORK)
    os.makedirs(OUT, exist_ok=True)
    f_main, f_nro = flags()
    import game_code
    import occ
    hot, count = hot_list(), os.environ.get('RECOMP_OCC_COUNT', '0')
    entries = {'main': None, **{e['name']: e for e in json.load(open(os.path.join(RO, 'nro_map.json')))}}
    common = _digest([os.path.join(HERE, n) for n in TOOLS] + [os.path.join(WORK, n) for n in LIFTERS] +
                     [os.path.join(WORK, n) for n in game_code.closure(WORK, game_code.DLL_HEADERS)]) + repr((f_main, f_nro, count) + (('no game fixes',) if os.environ.get('RECOMP_GAME_FIXES') == '0' else ()))
    main_file = os.path.join(os.environ['RECOMP_BIN'], 'main.elf')
    refuse = left_list()
    for part in os.environ.get('RECOMP_OCC_REFUSE', '').split(';'):
        if ':' in part:
            refuse[part.split(':')[0]] = refuse.get(part.split(':')[0], []) + [int(x, 16) for x in part.split(':')[1].split(',')]
    gen_of = lambda n: GEN if n == 'main' else os.path.join(GEN_NRO, n)
    keys, rows, todo = {}, {}, []
    for n, e in entries.items():
        what = '%d %d' % (os.path.getsize(main_file), os.path.getmtime(main_file)) if e is None else e['sha256']
        keys[n] = hashlib.sha256(repr((common, what, hot.get(n), refuse.get(n))).encode()).hexdigest()
        try:
            with open(os.path.join(OUT, n, MARK)) as f:
                r = json.load(f)
        except (OSError, ValueError):
            r = None
        if r and r['key'] == keys[n] and ('clang' in r or all(os.path.isfile(os.path.join(gen_of(n), x)) for x in r['c'] + ['funcs.h', 'table.c', 'imports.c'])
                                          and all(os.path.isfile(os.path.join(OUT, n, x)) for x in r['objects'])):
            rows[n] = r
        else:
            todo.append(n)
    lock, stats, room = threading.Lock(), {'clang': 0.0}, threading.Semaphore(max(1, jobs - 4) if 'main' in todo else jobs)

    def compiled(args):
        t = time.time()
        clang(args)
        with lock:
            stats['clang'] += time.time() - t

    def one(n):
        folder, gen = os.path.join(OUT, n), gen_of(n)
        os.makedirs(folder, exist_ok=True)
        for f in os.listdir(folder):
            os.remove(os.path.join(folder, f))
        if n not in hot:
            r = {'clang': 'the hot list has no such module'}
        elif n == 'main':                                  # (the longest chain: four places are kept for its parts)
            r = main_all(pool.submit, hot[n][0], hot[n][1], refuse.get(n, []), gen, max(2, min(8, jobs - 2)))
        else:
            with room:
                r = pool.submit(module, n, entries[n], hot[n][0], hot[n][1], refuse.get(n, []), gen).result()
        if n == 'main':
            for _ in range(jobs):
                room.release()
        r['key'] = keys[n]
        if 'clang' in r:
            print('%s: compiled by clang as without the switch: %s' % (n, r['clang']), flush=True)
            if os.path.isfile(os.path.join(gen, 'table.c')):  # (the lift's stamp: build_nro.py lifts the module again)
                os.remove(os.path.join(gen, 'table.c'))
            return n, r, []
        for f in os.listdir(gen):
            if f.endswith('.c') and f not in r['c'] and f not in ('table.c', 'imports.c'):
                os.remove(os.path.join(gen, f))
        fl = f_main if n == 'main' else f_nro
        return n, r, [(for_asm(fl) if f.endswith('.S') else fl) + [os.path.join(folder, f), '-o', os.path.join(folder, f.rsplit('.', 1)[0] + '.obj')] for f in r['helpers']] + \
            [for_asm(fl) + [os.path.join(HERE, 'occ_marks.S'), '-o', os.path.join(folder, 'marks.obj')]]

    def finish(n, r):
        folder = os.path.join(OUT, n)
        if 'clang' not in r:
            r['objects'] = {}
            for f in sorted(os.listdir(folder)):
                if f.endswith('.obj'):
                    data = open(os.path.join(folder, f), 'rb').read()
                    r['objects'][f] = (len(data), hashlib.sha256(data).hexdigest())
                else:
                    os.remove(os.path.join(folder, f))
        with open(os.path.join(folder, MARK + '.tmp'), 'w') as f:
            json.dump(r, f)
        os.replace(os.path.join(folder, MARK + '.tmp'), os.path.join(folder, MARK))
        rows[n] = r

    if todo:
        size = lambda n: 1 << 40 if n == 'main' else entries[n]['text_size']
        todo.sort(key=size, reverse=True)
        occ.dll(OUT)                                       # (our compiler itself, once, before the workers look for it)
        with concurrent.futures.ProcessPoolExecutor(jobs if 'main' in todo else min(jobs, len(todo))) as pool, concurrent.futures.ThreadPoolExecutor(jobs) as small, \
                concurrent.futures.ThreadPoolExecutor(jobs) as large:
            waits = {}
            for f in concurrent.futures.as_completed([large.submit(one, n) for n in todo]):
                n, r, cmds = f.result()
                waits[n] = r, [small.submit(compiled, c) for c in cmds]
            for n, (r, w) in waits.items():
                for x in w:
                    x.result()
            list(small.map(lambda x: finish(x[0], x[1][0]), waits.items()))
    # what clang compiles at -O1: the hot functions and, of those left over, the ones today's list has; whole modules: today's list
    ver, base = os.path.basename(os.path.normpath(os.environ['RECOMP_BIN'])), {}
    for kind, path in zip(('', '_nro'), coverage_files()):
        try:
            with open(os.path.join(WORK, 'coverage', ver + kind + '.txt')) as f:
                today = {int(x, 16) for x in f if x.strip() and x[0] != '#'}
        except OSError:
            today = set()
        want = set()
        for n, r in rows.items():
            if (n == 'main') != (kind == ''):
                continue
            lo = 0x7100000000 if n == 'main' else int(entries[n]['base'], 16)
            if 'clang' in r:
                want |= today if n == 'main' else {a for a in today if lo <= a < lo + entries[n]['image_size']}
            else:                                          # (never empty: build_opt.py compiles a module the list does not know at -O1)
                want |= {lo + a for a in hot[n][1]} | set(r['left']) & today or {r['first']}
        _write(path, '# written by occ_build.py\n' + ''.join('%x\n' % a for a in sorted(want)))
    ours = [r for r in rows.values() if 'clang' not in r]
    if 'clang' in rows['main'] and 'main' in todo or not os.path.isfile(os.path.join(GEN, 'table.c')):
        print('main: the whole lift', flush=True)
        subprocess.run([sys.executable, 'recomp_eh.py', os.path.basename(GEN), str(jobs)], check=True)
    print('our compiler: %d modules (%d made now), %d functions, %d import stubs; for clang: %d hot functions, %d it left, %d whole modules; %.1f s (helpers: %.0f s of clang)' % (
        len(ours), len(todo), sum(r['functions'] for r in ours), sum(r['stubs'] for r in ours), sum(r['hot'] for r in ours), sum(len(r['left']) for r in ours),
        len(rows) - len(ours), time.time() - t0, stats['clang']), flush=True)
    if todo and ours:
        print('  sums over the modules: find the functions %.0f s, prepare %.0f s, compile and write %.0f s, C and tables %.0f s; main %s' % (
            *(sum(r['seconds'][i] for r in ours) for i in range(4)), rows['main'].get('seconds')), flush=True)
    return 0


if __name__ == '__main__':
    sys.exit(lift(int(sys.argv[2]) if len(sys.argv) > 2 else 12))
