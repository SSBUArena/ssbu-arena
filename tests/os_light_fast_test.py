"""Test of the faster, lighter light install (feat/os-light-fast), without game files or compilers: made-up files in a
temporary folder only.

    python tests/os_light_fast_test.py

Checks:
- tools/lifter/build_opt.py with RECOMP_TU_DROP: a game -O0 unit (cold_unit) is compiled from its files' parts, then its
  record (<unit>_b.parts) is written and the parts and the unit are removed; called again with nothing changed it stands
  (no compile, no part made again), also when the lifted C was written again with the same bytes and newer dates (the lift
  after cleanup level A); when one file of the group changed, the parts of ALL its files are made again from the lifted C
  and the unit is compiled with every one of them (not only the changed file's); without a record (an install built before)
  the old rule holds; `tu_seal` records a unit whose parts are there.
- scripts/setup.py cleanup level A also removes obj_r1_tu (after tu_seal), the modules' *_tu folders and ro_study\\nro,
  keeps obj_r1_tu when tu_seal fails, keeps every object and library; RECOMP_TU_DROP follows the policy; the objects kept
  are stored compressed by Windows (WOF, NTFS only), same content and dates.
- the same run's cold phase keeps a unit cold_ready sealed; a group with no -O0 code is recorded and not prepared again.
- scripts/install.py SSBU_SHARED_LATE: the whole read of the shared data.arc beside the build (late_start / late_join):
  a good read records the SHA-256 and clears the mark; a bad one stops the install, removes the link, marks every build
  step from the conversion on to run again and makes the next install read data.arc whole first.
- scripts/setup.py step_check (SSBU_CHECK_PARALLEL): the PAD and C++ runtime self-tests run beside the SDK one, in their own
  save folder; an SDK failure still stops the step, after the other games ended; =0 runs them one after the other.
- scripts/install.py menu_work early (SSBU_MENU_ART_EARLY): the Kirby atlas is made beside the compile; after the build it is
  only copied; =0 makes it after the build, as before.
"""
import json
import os
import shutil
import sys
import tempfile
import time
import types

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'scripts'))
sys.path.insert(0, os.path.join(HERE, '..', 'tools', 'lifter'))

fails = 0


def check(what, ok):
    global fails
    print(('ok    ' if ok else 'FAIL  ') + what)
    fails += 0 if ok else 1


def write(path, text='x', when=None):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', newline='\n') as f:
        f.write(text)
    if when is not None:
        os.utime(path, (when, when))


def gen_file(addrs, tag=''):
    """a lifted file of the lifter's shape: head, #include "funcs.h", one function per address"""
    body = ''.join('void f_%x(Ctx *c) {\n  c->x[0] = %d;%s\n}\n' % (a, i, tag) for i, a in enumerate(addrs))
    return '#include "runtime.h"\n#include "funcs.h"\n' + body


def test_cold_units():
    tmp = tempfile.mkdtemp(prefix='os_fast_')
    saved = {k: os.environ.get(k) for k in ('RECOMP_GEN', 'RECOMP_OBJ', 'RECOMP_TU_DROP', 'RECOMP_COVERAGE')}
    try:
        gen, obj = os.path.join(tmp, 'gen_eh_o2'), os.path.join(tmp, 'obj_r1')
        files = {'c_0000.c': [0x7100001000, 0x7100001100], 'c_0001.c': [0x7100002000], 'c_0002.c': [0x7100003000, 0x7100003100]}
        past = time.time() - 1000
        for n, addrs in files.items():
            write(os.path.join(gen, n), gen_file(addrs), past)
        allf = [a for v in files.values() for a in v]
        write(os.path.join(gen, 'funcs.h'), ''.join('void f_%x(Ctx *c);\n' % a for a in allf), past)
        cov = os.path.join(tmp, 'cov.txt')
        write(cov, '# hot\n7100001000\n7100002000\n7100003000\n')      # 1100 and 3100 never executed: -O0 parts
        os.environ.update(RECOMP_GEN=gen, RECOMP_OBJ=obj, RECOMP_TU_DROP='1', RECOMP_COVERAGE=cov)
        import build_opt
        import build
        import tu_prepare
        build.GEN, build.OBJ = gen, obj
        build_opt.COVERAGE, build_opt.TU_DROP, build_opt.HERE = cov, True, tmp
        build_opt._cov.clear()
        build.GEN_HEADERS = ['runtime.h']
        write(os.path.join(tmp, 'runtime.h'), '/* h */', past)
        compiled = []

        def fake_big(unit, bobj, base):
            with open(unit) as f:
                inc = [l for l in f if l.startswith('#include')]
            compiled.append((os.path.basename(unit), len(inc), all(os.path.exists(l.split('"')[1]) for l in inc)))
            write(bobj, 'obj')
            return 0, '', 0.1
        build_opt.compile_big = fake_big
        grp = sorted(files)
        unit = 'g_c_0000'
        tu, big = obj + '_tu', obj + '_big'
        for n in grp:                                   # the queue: each file's parts, its optimised object
            tu_prepare.prepare(os.path.join(gen, n), tu, build_opt.SPLIT_LINES, build_opt.cold, True, {})
            write(os.path.join(obj, n[:-2] + '.obj'), 'o')
        build_opt._prepared_now.update(grp)           # (compile_one_main: this run's parts)
        # (27/12/2026, a light install with our own compiler) the first finished group has no -O0 code: no folder for the units yet
        try:
            r = build_opt.cold_unit('g_c_0001', ['c_0001.c'], [])
            check('new build, first a group with no -O0 code: its record is written', not r[0] and build_opt.cold_record('g_c_0001')['parts'] == [])
            os.remove(os.path.join(big, 'g_c_0001_b.parts'))
            os.rmdir(big)
        except FileNotFoundError as e:
            check('new build, first a group with no -O0 code: %s' % e, False)
        r = build_opt.cold_unit(unit, grp, [])
        check('first build: the -O0 unit compiled with the 2 parts', r[0] and compiled == [('g_c_0000_b.c', 2, True)])
        rec = build_opt.cold_record(unit)
        check('record written (files, the 2 that have a part)', rec and rec['files'] == grp and rec['parts'] == ['c_0000.c', 'c_0002.c'])
        check('parts and unit removed', not any(n.endswith('_b.c') for n in os.listdir(tu)))
        compiled.clear()
        r = build_opt.cold_unit(unit, grp, [])          # (cold_phase after the queue, same run: 2026-12-03 it removed the unit)
        check('same run, cold_phase: the sealed unit and its record stand', not r[0] and not compiled
              and os.path.exists(os.path.join(big, unit + '_b.obj')) and build_opt.cold_record(unit) == rec)
        # a group none of whose files has -O0 code: recorded with no parts, nothing made again later
        g2 = ['c_0009.c']
        write(os.path.join(gen, 'c_0009.c'), gen_file([0x7100001000]), past)
        tu_prepare.prepare(os.path.join(gen, 'c_0009.c'), tu, build_opt.SPLIT_LINES, build_opt.cold, True, {})
        build_opt._prepared_now.add('c_0009.c')
        r = build_opt.cold_unit('g_c_0009', g2, [])
        check('group with no -O0 code: nothing compiled, recorded with no parts',
              not r[0] and build_opt.cold_record('g_c_0009')['parts'] == [] and not os.path.exists(os.path.join(big, 'g_c_0009_b.obj')))
        build_opt._prepared_now.clear()
        build_opt._cold_keys.clear()
        build_opt.tu_drop([os.path.join(tu, 'c_0009.c')])
        again_calls, real_again = [], build_opt.cold_parts_again
        build_opt.cold_parts_again = lambda names: again_calls.append(list(names)) or real_again(names)
        r = build_opt.cold_unit('g_c_0009', g2, [])
        check('next run: that group is not prepared again', not r[0] and again_calls in ([], [[]]))
        build_opt.cold_parts_again = real_again
        os.remove(os.path.join(gen, 'c_0009.c'))
        os.remove(os.path.join(big, 'g_c_0009_b.parts'))
        for n in grp:                                   # (compile_one_main removes the optimised parts)
            build_opt.tu_drop([os.path.join(tu, n)])
        compiled.clear()
        build_opt._cold_keys.clear()
        r = build_opt.cold_unit(unit, grp, [])
        check('nothing changed: the unit stands (no compile, no part made)', not r[0] and not compiled and not os.listdir(tu))
        later = time.time() + 50
        for n, addrs in files.items():                  # the lift after cleanup A: same bytes, newer dates
            write(os.path.join(gen, n), gen_file(addrs), later)
        build_opt._cold_keys.clear()
        r = build_opt.cold_unit(unit, grp, [])
        check('lifted again, same bytes: the unit stands', not r[0] and not compiled and not os.listdir(tu))
        write(os.path.join(gen, 'c_0001.c'), gen_file(files['c_0001.c'], ' /* changed */'), later)
        tu_prepare.prepare(os.path.join(gen, 'c_0001.c'), tu, build_opt.SPLIT_LINES, build_opt.cold, True, {})
        build_opt._cold_keys.clear()
        r = build_opt.cold_unit(unit, grp, [])
        check('one file changed: the unit compiled again with ALL its parts (made again from the lifted C)',
              r[0] and compiled == [('g_c_0000_b.c', 2, True)])
        check('after it: parts and the optimised parts it made removed', sorted(os.listdir(tu)) == ['c_0001.c'])
        # the groups moved (the record lists other files): every missing part made again, the unit compiled
        rec = build_opt.cold_record(unit)
        rec['files'] = grp[:2]
        with open(os.path.join(big, unit + '_b.parts'), 'w') as f:
            json.dump(rec, f)
        compiled.clear()
        build_opt._cold_keys.clear()
        r = build_opt.cold_unit(unit, grp, [])
        check('record of other files: all missing parts made again, unit compiled with the 2', r[0] and compiled == [('g_c_0000_b.c', 2, True)]
              and build_opt.cold_record(unit)['files'] == grp)
        # an install built before (no record): the old rule, by the dates of the parts
        os.remove(os.path.join(big, unit + '_b.parts'))
        build_opt.TU_DROP = False
        for n in grp:
            tu_prepare.prepare(os.path.join(gen, n), tu, build_opt.SPLIT_LINES, build_opt.cold, True, {})
        compiled.clear()
        os.utime(os.path.join(big, unit + '_b.obj'), (later + 100, later + 100))
        build_opt._cold_keys.clear()
        r = build_opt.cold_unit(unit, grp, [])
        check('no record, parts older than the unit: stands, nothing removed (TU_DROP off)',
              not r[0] and not compiled and os.path.exists(os.path.join(tu, 'c_0000_b.c')) and not build_opt.cold_record(unit))
        build_opt.cold_seal(unit, grp, [os.path.join(tu, 'c_0000_b.c'), os.path.join(tu, 'c_0002_b.c')])
        check('cold_seal: record written, parts removed', build_opt.cold_record(unit)['parts'] == ['c_0000.c', 'c_0002.c']
              and not os.path.exists(os.path.join(tu, 'c_0000_b.c')))
    finally:
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
        shutil.rmtree(tmp, ignore_errors=True)


def test_cleanup_more():
    import setup
    tmp = tempfile.mkdtemp(prefix='os_fast_clean_')
    try:
        calls = []

        def run_ok(step, argv, cwd=None, env=None, **k):
            calls.append(argv[-1])
            return ''
        cx = types.SimpleNamespace(build=tmp, work=os.path.join(tmp, 'work'), posix=False, linux=False, mac=False,
                                   state={'done': {'link': {'secs': 1}}}, run=run_ok)
        w = cx.work
        old_env = setup.build_env
        setup.build_env = lambda cx: {}
        for p in ('gen_eh_o2/c_0000.c', 'gen_nro_eh_o2/lua2cpp_mario/c_0000.c', 'obj_r1_tu/c_0000_b.c',
                  'obj_nro_eh_o2r1/lua2cpp_mario_tu/c_0000.c', 'ro_study/nro/lua2cpp_mario.nro', 'ro_study/nro_map.json',
                  'obj_r1/c_0000.obj', 'obj_r1_big/g_c_0000_b.obj', 'obj_nro_eh_o2r1/lua2cpp_mario/g_c_0000.obj',
                  'ssbu_game_r1.dll', 'nro_bin_eh_o2r1/lua2cpp_mario.dll'):
            write(os.path.join(w, p), 'int a;' * 100)
        write(os.path.join(w, setup.GEN_POLICY), 'A\n')
        check('TU_DROP on with policy A', setup.cleanup_policy(cx) == 'A')
        setup.cleanup_gen(cx)
        check('tu_seal run first', calls == ['tu_seal'])
        gone = ('gen_eh_o2', 'gen_nro_eh_o2', 'obj_r1_tu', 'obj_nro_eh_o2r1/lua2cpp_mario_tu', 'ro_study/nro')
        check('C, units and extracted modules removed', not any(os.path.exists(os.path.join(w, p)) for p in gone))
        check('objects, records, libraries, nro_map.json kept', all(os.path.isfile(os.path.join(w, p)) for p in (
            'obj_r1/c_0000.obj', 'obj_r1_big/g_c_0000_b.obj', 'obj_nro_eh_o2r1/lua2cpp_mario/g_c_0000.obj', 'ssbu_game_r1.dll',
            'nro_bin_eh_o2r1/lua2cpp_mario.dll', 'ro_study/nro_map.json')))
        rec = setup.gen_removed(cx)
        check('gen_removed.json lists them', set(os.path.normpath(p) for p in rec['removed']) == set(os.path.normpath(p) for p in gone))
        check('modules: not extracted any more', not setup.nro_extracted(cx))

        def run_bad(step, argv, cwd=None, env=None, **k):
            raise setup.Fail('build_opt.py tu_seal failed (exit 1)')
        cx.run = run_bad
        for p in ('gen_eh_o2/c_0000.c', 'obj_r1_tu/c_0000_b.c'):
            write(os.path.join(w, p))
        setup.cleanup_gen(cx)
        check('tu_seal failed: obj_r1_tu kept, the C removed', os.path.isfile(os.path.join(w, 'obj_r1_tu', 'c_0000_b.c'))
              and not os.path.exists(os.path.join(w, 'gen_eh_o2')))
        setup.build_env = old_env
        if os.name == 'nt':
            wof = setup._wof()
            big = os.path.join(w, 'obj_r1', 'c_0001.obj')
            write(big, 'int x;\n' * 20000)
            os.utime(big, (1000000000, 1000000000))
            setup.cleanup_gen(cx)                          # the objects compressed at the end of the cleanup
            st = wof.stored(big)
            check('cleanup level A: the objects stored compressed (WOF)', st is not None and st < os.path.getsize(big))
            check('WOF keeps the content and the time', open(big).read() == 'int x;\n' * 20000 and os.stat(big).st_mtime == 1000000000)
            ok, bad, mb0, mb1 = wof.compress([big, os.path.join(w, 'ssbu_game_r1.dll')])
            check('compress again: already compressed or too small, nothing bad', (ok, bad) == (2, 0) and mb1 < mb0)
            write(big, 'int y;\n' * 20000)
            check('a file written again is plain', wof.stored(big) == os.path.getsize(big))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def test_late_read():
    import install
    import shared_gamedata as sg
    tmp = tempfile.mkdtemp(prefix='os_fast_late_')
    old_build, old_sha = install.BUILD, sg.arc_sha256
    try:
        install.BUILD = tmp
        out = os.path.join(tmp, install.SHARED_DUMP)
        os.makedirs(os.path.join(out, 'romfs'))
        write(os.path.join(out, 'shared_from.json'), json.dumps({'root': 'X', 'version': '13.0.5', 'arc_size': 5}))
        state = {'done': {s: {'secs': 1} for s in install.SETUP_STEPS}, 'game_version': '13.0.5'}
        write(os.path.join(tmp, 'state.json'), json.dumps(state))
        rec = sg.mark_late(out)
        check('mark_late: the link says the whole read is to come', rec.get(sg.LATE_KEY) == 'pending')
        sg.arc_sha256 = lambda arcl, size: sg.ARC_SHA256['13.0.5']
        cx = types.SimpleNamespace()
        install.late_start(cx, out)
        install.late_join(cx)
        rec = json.load(open(os.path.join(out, 'shared_from.json')))
        check('good read: SHA-256 recorded, mark cleared, link kept', rec.get('sha256') == sg.ARC_SHA256['13.0.5']
              and sg.LATE_KEY not in rec and os.path.isdir(out))
        sg.mark_late(out)
        sg.arc_sha256 = lambda arcl, size: '0' * 64
        cx = types.SimpleNamespace(menu_early=None)
        install.late_start(cx, out)
        try:
            install.late_join(cx)
            stopped = False
        except install.Stop as e:
            # (fix/0281) a data.arc with another SHA-256 is said as OpenSmash's damaged game data, with its action
            stopped = 'game data is damaged' in str(e) and e.action == 'opensmash_data_damaged' and e.extra.get('sha256') == '0' * 64
        st = json.load(open(os.path.join(tmp, 'state.json')))
        check('bad read: the install stops, the link is removed', stopped and not os.path.exists(out))
        check('bad read: the steps from the conversion on run again, deps/stage kept',
              sorted(st['done']) == ['deps', 'stage'] and st['game_version'] == '13.0.5')
        check('bad read: the next install reads data.arc whole first', os.path.isfile(os.path.join(tmp, install.SHARED_LATE_FAILED)))
        install.late_join(types.SimpleNamespace())
        check('no read started: late_join does nothing', True)
    finally:
        install.BUILD, sg.arc_sha256 = old_build, old_sha
        shutil.rmtree(tmp, ignore_errors=True)


def fake_check_cx(tmp, sdk_out='SDK self-test: 12 passed, 0 failure(s)'):
    """a made-up setup.py context for step_check: run() sleeps, records (log, start, end, SSBU_USERDATA) and answers"""
    import threading
    runs, lock = [], threading.Lock()

    def run(step, argv, cwd=None, env=None, log=None, ok=(0,), timeout=None):
        t0 = time.time()
        time.sleep(0.4 if log == 'check_sdk' else 0.15)
        with lock:
            runs.append((log, t0, time.time(), (env or {}).get('SSBU_USERDATA')))
        return {'check_sdk': sdk_out, 'check_pad': 'pad backend: 4/4', 'check_cxxrt': '=== self-test: 9 passed, 0 failed'}[log]
    cx = types.SimpleNamespace(build=tmp, work=os.path.join(tmp, 'work'), bin=os.path.join(tmp, 'bin'), posix=False, linux=False,
                               mac=False, tools={}, a=types.SimpleNamespace(full_check=False), state={'dump': {'romfs': tmp}},
                               env=lambda **kw: dict(kw), run=run)
    return cx, runs


def test_check_parallel():
    import setup
    tmp = tempfile.mkdtemp(prefix='os_fast_check_')
    old = os.environ.pop('SSBU_CHECK_PARALLEL', None)
    try:
        cx, runs = fake_check_cx(tmp)
        setup.step_check(cx)
        r = {x[0]: x for x in runs}
        check('check: the three self-tests ran', sorted(r) == ['check_cxxrt', 'check_pad', 'check_sdk'])
        check('check: PAD ran beside the SDK self-test', r['check_pad'][1] < r['check_sdk'][2] and r['check_sdk'][1] < r['check_pad'][2])
        check('check: own save folders (SDK / PAD + C++)', r['check_sdk'][3] != r['check_pad'][3] == r['check_cxxrt'][3]
              and all(os.path.isdir(r[k][3]) for k in r))
        cx, runs = fake_check_cx(tmp, sdk_out='SDK self-test: 1 failure(s)\n  FAIL time: x')
        try:
            setup.step_check(cx)
            failed = False
        except setup.Fail:
            failed = True
        check('check: an SDK failure stops the step after the other games ended', failed and len(runs) == 3)
        os.environ['SSBU_CHECK_PARALLEL'] = '0'
        cx, runs = fake_check_cx(tmp)
        setup.step_check(cx)
        order = [x[0] for x in sorted(runs, key=lambda x: x[1])]
        check('SSBU_CHECK_PARALLEL=0: one after the other in one save folder, as before',
              order == ['check_sdk', 'check_pad', 'check_cxxrt'] and len({x[3] for x in runs}) == 1
              and all(a[2] <= b[1] for a, b in zip(sorted(runs, key=lambda x: x[1]), sorted(runs, key=lambda x: x[1])[1:])))
    finally:
        os.environ.pop('SSBU_CHECK_PARALLEL', None)
        if old is not None:
            os.environ['SSBU_CHECK_PARALLEL'] = old
        shutil.rmtree(tmp, ignore_errors=True)


def test_menu_art_early():
    import install
    tmp = tempfile.mkdtemp(prefix='os_fast_menu_')
    old_build, old_repo, old_stream = install.BUILD, install.REPO, install.stream
    try:
        install.BUILD, install.REPO = os.path.join(tmp, 'build'), os.path.join(tmp, 'repo')
        os.makedirs(os.path.join(install.BUILD, 'work'))
        cmds = []

        def run(cmd, cwd=None):
            cmds.append(os.path.basename(cmd[1]))
            if cmds[-1] == 'loading_inhale.py':
                write(os.path.join(install.REPO, 'media', 'loading_kirby.png'), 'png')
            return 0
        cx = types.SimpleNamespace(a=types.SimpleNamespace(dry_run=False))
        r = install.menu_work(cx, run, early=True)
        check('early menu: menu, competitive and the Kirby atlas beside the compile',
              r[0] == 'done' and cmds == ['prepare_menu_classic.py', 'make_competitive.py', 'loading_inhale.py'])
        install.stream = lambda cmd, cwd=None: (cmds.append('stream ' + os.path.basename(cmd[1])) or (0, []))
        r = install.menu_art(r[1])
        check('after the build: the atlas only copied beside the exe (not made again)',
              r[0] == 'done' and cmds[-1] == 'loading_inhale.py' and os.path.isfile(os.path.join(install.BUILD, 'work', 'loading_kirby.png')))
        os.environ['SSBU_MENU_ART_EARLY'] = '0'
        os.remove(os.path.join(install.REPO, 'media', 'loading_kirby.png'))
        del cmds[:]
        install.menu_work(cx, run, early=True)
        install.menu_art(os.path.join(install.BUILD, 'characters', 'arena_menu'))
        check('SSBU_MENU_ART_EARLY=0: the atlas after the build, as before', cmds[-1] == 'stream loading_inhale.py' and len(cmds) == 3)
    finally:
        os.environ.pop('SSBU_MENU_ART_EARLY', None)
        install.BUILD, install.REPO, install.stream = old_build, old_repo, old_stream
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    test_cold_units()
    test_cleanup_more()
    test_late_read()
    test_check_parallel()
    test_menu_art_early()
    print('all passed' if not fails else '%d FAILED' % fails)
    sys.exit(1 if fails else 0)
