"""What stopped updates of 0.2.95, without game files or a build: only small programs and files in a temporary folder.

    python tests/build_mends_0296_test.py

Checks: a second build of a folder waits until the first has ended, also when the first is killed, and what a build starts does not wait; a failed step's
reason is on the first line of its error, which install.py gives to the launcher; the lift tries once more after a damaged list of the script modules or a
compiler DLL that cannot be loaded, and only then; our compiler's part of the game code's name is the same in a folder with [ ] in its name (0.2.95 stopped at
the lift there, IndexError)."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import types

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPTS = os.path.join(HERE, '..', 'scripts')
sys.path.insert(0, SCRIPTS)
import build_lock  # noqa: E402
import setup  # noqa: E402

fails = 0


def check(what, ok, why=''):
    global fails
    print(('ok    ' if ok else 'FAIL  ') + what + (' (%s)' % (why,) if why != '' and not ok else ''))
    fails += 0 if ok else 1


HOLD = 'import sys,time; sys.path.insert(0,%r); import build_lock\nwith build_lock.hold(sys.argv[1], print):\n print("in", flush=True); time.sleep(float(sys.argv[2]))' % SCRIPTS


def holder(folder, secs):
    p = subprocess.Popen([sys.executable, '-B', '-c', HOLD, folder, str(secs)], stdout=subprocess.PIPE, text=True)
    p.stdout.readline()
    return p


def main():
    with tempfile.TemporaryDirectory() as d:
        a = holder(d, 2)
        t, said = time.time(), []
        with build_lock.hold(d, said.append):
            took = time.time() - t
            check('a second build waits until the first has ended, and says so once', 1 < took < 6 and len(said) == 1 and 'still running' in said[0], (took, said))
            r = subprocess.run([sys.executable, '-B', '-c', HOLD, d, '0'], capture_output=True, text=True, timeout=20)
            check('what a build starts does not wait for it', r.stdout.strip() == 'in', r.stdout + r.stderr)
            with tempfile.TemporaryDirectory() as other:
                t = time.time()
                with build_lock.hold(other, said.append):
                    check('a build of another folder does not wait', time.time() - t < 1)
        a.wait()
        a = holder(d, 60)
        a.kill()
        a.wait()
        t = time.time()
        with build_lock.hold(d, said.append):
            check('a build that was killed leaves nothing to wait for', time.time() - t < 3, time.time() - t)
        os.environ['SSBU_BUILD_LOCK'] = '0'
        a = holder(d, 2)
        os.environ.pop('SSBU_BUILD_LOCK')
        a.wait()

        cx = types.SimpleNamespace(work=os.path.join(d, 'work'), logs=os.path.join(d, 'logs'), lift_jobs=2, env=lambda **k: dict(os.environ))
        os.makedirs(os.path.join(cx.work, 'occ')), os.makedirs(os.path.join(cx.work, 'ro_study'))
        cx.run = lambda *a, **k: setup.Ctx.run(cx, *a, **k)
        build_env, step_modules, made = setup.build_env, setup.step_modules, []
        setup.build_env = lambda cx: dict(os.environ)
        good, table = [{'name': 'x', 'sha256': '0', 'text_size': 1}], os.path.join(cx.work, 'ro_study', 'nro_map.json')
        setup.step_modules = lambda cx: (made.append(1), json.dump(good, open(table, 'w')))
        with open(os.path.join(cx.work, 'occ', 'occ_build.py'), 'w') as f:      # stands for the lift: reads the list, loads the compiler
            f.write('import json,os,sys\nopen("tries","a").write("x")\njson.load(open("ro_study/nro_map.json"))\n'
                    'if os.path.exists("obj_occ/occ_opt_1.dll"): raise OSError("[WinError 193] occ_opt_1.dll is not a valid application")\n'
                    'if os.path.exists("broken"): raise RuntimeError("no such thing")\nprint("our compiler: 1 modules")\n')
        tries = lambda: (len(open(os.path.join(cx.work, 'tries')).read()), os.remove(os.path.join(cx.work, 'tries')))[0]

        open(table, 'w').write('[{"name": "x", "sh')
        setup.occ_lift(cx)
        check('a cut list of the script modules is made again, and the lift goes on', tries() == 2 and made == [1], made)
        os.makedirs(os.path.join(cx.work, 'obj_occ'))
        dll = os.path.join(cx.work, 'obj_occ', 'occ_opt_1.dll')
        open(dll, 'w').close()
        setup.occ_lift(cx)
        check('a compiler DLL that cannot be loaded is made again', tries() == 2 and not os.path.exists(dll) and made == [1])
        setup.occ_lift(cx)
        check('nothing wrong: once', tries() == 1)
        open(os.path.join(cx.work, 'broken'), 'w').close()
        try:
            setup.occ_lift(cx)
            e = ''
        except setup.Fail as x:
            e = str(x)
        check('another reason: stops at the first try, the reason on the first line', tries() == 1 and 'RuntimeError: no such thing; see ' in e.splitlines()[0], e)
        import install
        m = install.re.match(r'\s*FAILED at step (\w+): (.*)', 'FAILED at step lift: ' + e.splitlines()[0])
        check("... and in what the launcher's error keeps of it", 'no such thing' in m.group(2)[:400])
        setup.build_env, setup.step_modules = build_env, step_modules

        cx.posix = cx.linux = False
        def result(*lines):
            try:
                setup._sdk_result(cx, '\n'.join(lines) + '\nSDK self-test: %d failure(s)\n' % len(lines))
                return True
            except setup.Fail:
                return False
        gc = 'hid: GC ERM Start to a Pro Controller handle and to a GameCube handle without controller: nothing, actual command Stop (8 bytes): FAILED'
        check("controllers plugged into this PC do not stop the install", result(gc))
        check('another failure does, also beside that one', not result('ro: SHA-256 of "abc": FAILED') and not result(gc, 'ro: SHA-256 of "abc": FAILED'))

        # the last check's folders: one of an earlier run that cannot be deleted (OneDrive keeps it) does not stop it
        cx.bin, cx.build, cx.a, seen = d, d, None, []
        cx.run = lambda step, argv, **k: seen.append(k['env']['SSBU_USERDATA']) or 'SDK self-test: 0 failure(s)\npad 1/1\n=== self-test: 0 failed'
        names = ('exe_name', 'game_env', '_difftest')
        was = [getattr(setup, x) for x in names]
        setup.exe_name, setup.game_env, setup._difftest = (lambda cx: 'x.exe'), (lambda cx, **k: k), (lambda cx: None)
        held = os.path.join(cx.build, 'selftest_userdata')                      # (the folder of the players' reports)
        os.makedirs(held, exist_ok=True)
        with open(os.path.join(held, 'save'), 'w') as f:                       # (open: Windows does not delete it)
            f.write('x')
            f.flush()
            try:
                setup.step_check(cx)
                setup.step_check(cx)
                e = ''
            except Exception as x:                                             # noqa: BLE001
                e = '%s: %s' % (type(x).__name__, x)
        check("a self-test's folder that cannot be deleted does not stop the last check", not e and len(set(seen)) == 4, (e, seen))
        check('... and the new ones are gone after it', seen and not any(os.path.exists(p) for p in seen))
        folder, setup.selftest_folder = setup.selftest_folder, lambda build: None
        try:
            setup.step_check(cx)
            e = ''
        except Exception as x:                                                 # noqa: BLE001
            e = '%s: %s' % (type(x).__name__, x)
        setup.selftest_folder = folder
        check('no folder can be made for the self-tests: they are left out, the install goes on', not e and len(seen) == 6, (e, seen))
        for x, y in zip(names, was):
            setattr(setup, x, y)

        # the fighters' script modules: an extraction that was cut is not taken as whole, and a finished build made from it is made again
        N, work = setup.SCRIPT_MODULES, os.path.join(d, 'modules_work')
        nro, dll = os.path.join(work, 'ro_study', 'nro'), os.path.join(work, 'nro_bin_eh_o2r1')
        os.makedirs(nro)
        os.makedirs(dll)
        mx = types.SimpleNamespace(work=work, posix=False)
        put = lambda *p, text='x': open(os.path.join(*p), 'w').write(text)     # noqa: E731
        for i in range(N):
            put(nro, 'm%02d.nro' % i)
            put(dll, 'm%02d.dll' % i)
        check('modules without index.json (the extraction was cut): not whole', not setup.nro_extracted(mx))
        put(nro, 'index.json', text=json.dumps([{'file': 'm%02d.nro' % i, 'size': 1} for i in range(N)]))
        put(work, 'ro_study', 'nro_map.json', text=json.dumps([{}] * N))
        check('all of them: whole, nothing to run again', setup.nro_extracted(mx) and setup.modules_short(mx)[0] == [])
        put(nro, 'm05.nro', text='')
        check('one cut short: not whole', not setup.nro_extracted(mx))
        os.remove(os.path.join(dll, 'm05.dll'))
        check('a library gone: only the modules are compiled again', setup.modules_short(mx)[0] == ['nro', 'check'])
        put(work, 'ro_study', 'nro_map.json', text=json.dumps([{}] * (N - 9)))
        check('never all extracted: from the extraction on', setup.modules_short(mx)[0][:1] == ['modules'] and 'compile' in setup.modules_short(mx)[0])

        occ = os.path.join(HERE, '..', 'tools', 'occ')
        sys.path.insert(0, occ)
        os.environ.setdefault('RECOMP_BIN', d)
        import occ_build
        there = os.path.join(d, 'Game [NSZ]', 'occ')
        shutil.copytree(occ, there, ignore=shutil.ignore_patterns('__pycache__'))
        a, b = occ_build.code_text(occ, {}), occ_build.code_text(there, {})
        check('the game code has the same name in a folder with [ ]', a == b, (a, b))
        text = open(os.path.join(occ, 'occ_build.py'), encoding='utf-8').read()
        check('no other pattern on a whole path in occ_build.py', all('glob.escape' in l for l in text.splitlines() if 'glob.glob(' in l))
    print('ALL OK' if not fails else '%d FAILED' % fails)
    return bool(fails)


if __name__ == '__main__':
    sys.exit(main())
