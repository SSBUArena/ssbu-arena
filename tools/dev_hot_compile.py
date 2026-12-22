"""How long the hot functions alone take with today's compiler (clang 9 front end, LLVM 19 opt + llc). A measurement, not a build:
the objects are thrown away, nothing is linked.
  dev_hot_compile.py prep <hot list> <run folder> <inst folder> [--map main_map.txt] [--jobs 4]
  dev_hot_compile.py run  <run folder> <inst folder> [--jobs 12] [--limit 480] [--only N] [--sdk hot|whole] [--group 1] [--unit name,..]
The hot list: a line a module, "<module> <file sha256> <hex offsets>". main_map.txt: "<offset in the list's version> <offset here>"
(hex) for main, when the list is of another game version. The run folder holds work\\ (runtime headers + tools\\lifter\\*.py);
prep writes src\\ into it (the hot functions' C only) and run writes obj\\, emptied as it goes. The inst folder is only read."""
import json, os, re, shutil, sys, threading, time
from concurrent.futures import ProcessPoolExecutor, as_completed

BASE = {'main': 0x7100000000, 'sdk': 0x7500000000}
NAME = re.compile(r'^(?:static )?void ([fu])_([0-9a-f]+)\(Ctx \*c(?:, uint64_t rp)?\) \{', re.M)


def opts(argv):
    pos, o, i = [], {}, 0
    while i < len(argv):
        if argv[i].startswith('--'):
            o[argv[i][2:]] = argv[i + 1]; i += 2
        else:
            pos.append(os.path.abspath(argv[i])); i += 1
    return pos, o


def setup(run, inst):
    """The environment of scripts/setup.py build_env (Windows, rollback build) and build_opt from work."""
    work = os.path.join(run, 'work')
    for k in [k for k in os.environ if k.startswith(('RECOMP_', 'SSBU_'))]:
        del os.environ[k]
    iw = os.path.join(inst, 'build', 'work')
    os.environ.update(
        RECOMP_GEN=os.path.join(iw, 'gen_eh_o2'), RECOMP_OBJ=os.path.join(run, 'obj'), RECOMP_DLL='ssbu_game_r1.dll',
        RECOMP_NRO_SUFFIX='_eh_o2r1', RECOMP_NRO_GEN_SUFFIX='_eh_o2', RECOMP_SHIM='game_shim_r1.c', RECOMP_CFLAGS='-DR1_MARK',
        RECOMP_DATA_CFLAGS='-DR1_MARK -DR1_GAMEDLL', RECOMP_R1='1', RECOMP_R1_GAMEDLL='1', RECOMP_INLINE='1', RECOMP_NOCRT='1',
        RECOMP_CLANG=r'C:\llvm-9.0.0\bin\clang.exe', RECOMP_LLVM19=os.path.join(inst, 'deps', 'llvm19'))
    sys.dont_write_bytecode = True
    sys.path.insert(0, work)
    os.chdir(work)
    import build_opt
    return build_opt, iw


def hot_sets(path, mapfile):
    m = dict((int(a, 16), int(b, 16)) for a, b in (l.split() for l in open(mapfile))) if mapfile else None
    hot, lost = {}, 0
    for l in open(path):
        if l.startswith('#') or not l.strip():
            continue
        f = l.split()
        s = {int(x, 16) for x in f[2:]}
        if f[0] == 'main' and m is not None:
            lost = len([x for x in s if x not in m]); s = {m[x] for x in s if x in m}
        hot[f[0]] = s
    return hot, lost


def split_one(job):
    """One lifted file -> its hot functions' C. Returns (module, file, addresses found, addresses in the part, bytes)."""
    run, inst, module, src, addrs, out = job
    with open(src, encoding='latin-1') as f:
        text = f.read()
    have = {int(a, 16) for _, a in NAME.findall(text)} & addrs
    if not have:
        return module, src, 0, 0, 0
    b, _ = setup(run, inst)
    tp = b.tu_prepare
    write = tp._write_if_changed
    tp._write_if_changed = lambda p, t: None if p.endswith('_b.c') else write(p, t)      # (the other functions: not wanted here)

    def cold(name):
        return name[:2] in ('f_', 'u_') and int(re.match('[0-9a-f]+', name[2:]).group(0), 16) not in addrs
    if module == 'sdk':                                  # the declarations and the table stay, the other functions' bodies go
        L, keep, drop = text.split('\n'), [], False
        for l in L:
            m = NAME.match(l)
            if m:
                drop = int(m.group(2), 16) not in addrs
            if not drop:
                keep.append(l)
            elif l.startswith('}'):
                drop = False
        os.makedirs(out, exist_ok=True)
        p = os.path.join(out, 'sdklift_gen.c')
        write(p, '\n'.join(keep))
    else:
        p = tp.prepare(src, out, 20000, cold, module == 'main', {}, neon=module == 'main')[0][0]
    with open(p, encoding='latin-1') as f:
        t = f.read()
    got = {int(a, 16) for _, a in NAME.findall(t)} & addrs
    return module, src, len(have), len(got), len(t)


def prep(hotlist, run, inst, o):
    t0 = time.time()
    b, iw = setup(run, inst)
    hot, lost = hot_sets(hotlist, o.get('map'))
    nro = {e['name']: int(e['base'], 16) for e in b.build_nro.load_map()} if os.path.isdir(os.path.join(run, 'work', 'ro_study')) else {
        e['name']: int(e['base'], 16) for e in json.load(open(os.path.join(iw, 'ro_study', 'nro_map.json')))}
    src = os.path.join(run, 'src')
    if os.path.exists(src):
        sys.exit('%s is there already: list and delete it first' % src)
    jobs, out_of = [], []
    for module, s in sorted(hot.items()):
        base = BASE.get(module, nro.get(module))
        if base is None:
            out_of.append((module, len(s))); continue
        a = {base + x for x in s}
        if module == 'sdk':
            jobs.append((run, inst, module, os.path.join(iw, 'sdklift_gen.c'), a, os.path.join(src, 'sdk'))); continue
        g = os.path.join(iw, 'gen_eh_o2') if module == 'main' else os.path.join(iw, 'gen_nro_eh_o2', module)
        out = os.path.join(src, module)
        os.makedirs(out)
        if module != 'main':
            shutil.copyfile(os.path.join(g, 'funcs.h'), os.path.join(out, 'funcs.h'))
        jobs += [(run, inst, module, os.path.join(g, n), a, out) for n in sorted(os.listdir(g)) if n.startswith('c_') and n.endswith('.c')]
    jobs.sort(key=lambda j: -os.path.getsize(j[3]))
    tot = {}
    with ProcessPoolExecutor(int(o.get('jobs', 4))) as ex:
        for module, f, h, g, n in ex.map(split_one, jobs, chunksize=4):
            k = module if module in ('main', 'sdk') else 'modules'
            t = tot.setdefault(k, [0, 0, 0, 0]); t[0] += h > 0; t[1] += h; t[2] += g; t[3] += n
    print('hot list %s: %s' % (hotlist, {k: sum(len(s) for m, s in hot.items() if (m if m in ('main', 'sdk') else 'modules') == k) for k in tot}))
    print('main functions without a place in this version: %d; modules not lifted here: %s' % (lost, out_of))
    for k, t in tot.items():
        print('%-8s %4d files with hot code, %5d hot functions found, %5d in the optimised part, %.1f MB of C' % (k, t[0], t[1], t[2], t[3] / 1e6))
    print('prep %.0f s' % (time.time() - t0))


_b = None


def compile_job(job):
    global _b
    run, inst, kind, name, srcs = job
    if _b is None:
        _b = setup(run, inst)[0]
    b = _b
    import build
    t1 = time.time()
    here = os.path.join(run, 'work')
    obj = os.path.join(run, 'obj', name + '.obj')
    unit = srcs[0]
    if len(srcs) > 1:
        unit = os.path.join(run, 'obj', name + '.c')
        with open(unit, 'w') as f:
            f.write(b.build_nro.unity_text(srcs))
    com = ['-w', '-fno-strict-aliasing']
    if kind == 'main':
        r = b.compile_pipeline(unit, obj, com + ['-I', here, '-I', build.GEN] + build.NOCRT_FLAGS + build.PLAT_FLAGS + b.GAME_DEFS, True)
    elif kind == 'sdk':
        r = b.compile_pipeline(unit, obj, com + ['-DSDKLIFT_GEN', '-I', here, '-I', build.GEN] + build.NOCRT_FLAGS + build.PLAT_FLAGS, True,
                               ['-ffp-contract=off', '-DR1_MARK', '-DR1_GAMEDLL'] + b.GAME_DEFS)
    else:
        r = b.compile_pipeline(unit, obj, com + ['-I', here, '-I', os.path.dirname(srcs[0])] + build.NOCRT_FLAGS + build.PLAT_FLAGS, False)
    code, out, secs, note = r
    size = os.path.getsize(obj) if code == 0 and os.path.exists(obj) else 0
    for p in [obj] + ([unit] if len(srcs) > 1 else []):
        if os.path.exists(p):
            os.remove(p)
    return kind, name, code, (out or '')[-600:] if code or note else '', secs, note, size, time.time(), t1


def run_all(run, inst, o):
    src, group = os.path.join(run, 'src'), int(o.get('group', 1))
    os.makedirs(os.path.join(run, 'obj'), exist_ok=True)
    jobs = []
    for m in sorted(os.listdir(src)):
        fs = sorted(os.path.join(src, m, n) for n in os.listdir(os.path.join(src, m)) if n.endswith('.c'))
        if m == 'sdk':
            jobs.append(('sdk', 'sdk', fs if o.get('sdk', 'hot') == 'hot' else [os.path.join(inst, 'build', 'work', 'sdklift_gen.c')]))
        else:
            n = group if m == 'main' else 8              # (a module's files by 8, as today: RECOMP_NRO_UNITY)
            jobs += [('main' if m == 'main' else 'module', m + '_' + os.path.basename(g[0])[:-2], g) for g in (fs[i:i + n] for i in range(0, len(fs), n))]
    jobs.sort(key=lambda j: -sum(os.path.getsize(s) for s in j[2]) * (3 if j[0] != 'module' else 1))       # the slowest first
    if 'only' in o:                                      # a smoke test: the smallest of each kind and one from the middle
        k = int(o['only'])
        jobs = sum((sorted([j for j in jobs if j[0] == kd], key=lambda j: sum(os.path.getsize(s) for s in j[2]))[:k] for kd in ('main', 'module')), [])
    if 'unit' in o:                                      # (a test: these units alone)
        jobs = [j for j in jobs if j[1] in o['unit'].split(',')]
    n, limit = int(o.get('jobs', 12)), float(o.get('limit', 480))
    res, bad, t0 = [], [], None
    ex = ProcessPoolExecutor(n)
    list(ex.map(warm, [(run, inst)] * n))                # (the workers' start and imports: not counted)
    samples, stop = [(time.time(),) + cpu_times()], threading.Event()
    threading.Thread(target=sampler, args=(samples, stop), daemon=True).start()
    t0 = time.time()
    fut = [ex.submit(compile_job, (run, inst) + j) for j in jobs]
    try:
        for f in as_completed(fut, timeout=limit):
            r = f.result(); res.append(r)
            if r[2] or r[5]:
                bad.append(r)
    except Exception as e:
        print('STOPPED after %.0f s: %r, %d of %d done' % (time.time() - t0, e, len(res), len(jobs)))
        for f in fut:
            f.cancel()
    wall = time.time() - t0
    stop.set()
    ex.shutdown(wait=True, cancel_futures=True)
    print('%d units, %d jobs at once: wall %.1f s, %.0f job-s, %.1f MB of objects, %d failed or fell back' % (len(res), n, wall, sum(r[4] for r in res), sum(r[6] for r in res) / 1e6, len(bad)))
    for k in ('main', 'module', 'sdk'):
        s = [r for r in res if r[0] == k]
        if s:
            x = max(s, key=lambda r: r[4])
            print('  %-7s %4d units %6.0f job-s, last done at %.1f s, longest %s %.1f s' % (k, len(s), sum(r[4] for r in s), max(r[7] for r in s) - t0, x[1], x[4]))
    print('  longest five:', ', '.join('%s %.1f' % (r[1], r[4]) for r in sorted(res, key=lambda r: -r[4])[:5]))
    print('  processor use, a value for each 5 s (whole computer):', ' '.join('%.0f%%' % (100 - 100.0 * (b[1] - a[1]) / max(1, b[2] - a[2])) for a, b in zip(samples[::5], samples[5::5])))
    print('  units at work, at each 5 s:', ' '.join(str(sum(r[8] - t0 <= t < r[7] - t0 for r in res)) for t in range(0, int(wall) + 1, 5)))
    ends = sorted(r[7] - t0 for r in res)
    if len(ends) > n:
        print('  the queue was empty at %.1f s: tail %.1f s' % (max(r[8] for r in res) - t0, wall - (max(r[8] for r in res) - t0)))
    for r in bad[:8]:
        print('  BAD', r[1], r[2], r[5], r[3])
    with open(os.path.join(run, 'result.json'), 'w') as f:
        json.dump(dict(wall=wall, jobs=n, group=group, samples=samples, units=[(r[0], r[1], r[2], round(r[4], 2), r[6], round(r[8] - t0, 2), round(r[7] - t0, 2)) for r in res]), f)


def cpu_times():
    """(idle, all) of the whole computer, in 100 ns (Windows)."""
    import ctypes
    v = [ctypes.c_uint64() for _ in range(3)]
    ctypes.windll.kernel32.GetSystemTimes(*[ctypes.byref(x) for x in v])
    return v[0].value, v[1].value + v[2].value           # (the kernel time holds the idle time)


def sampler(out, stop):
    while not stop.wait(1.0):
        out.append((time.time(),) + cpu_times())


def warm(a):
    global _b
    if _b is None:
        _b = setup(*a)[0]
    time.sleep(0.5)


if __name__ == '__main__':
    p, o = opts(sys.argv[2:])
    if 'map' in o:
        o['map'] = os.path.abspath(o['map'])
    prep(p[0], p[1], p[2], o) if sys.argv[1] == 'prep' else run_all(p[0], p[1], o)
