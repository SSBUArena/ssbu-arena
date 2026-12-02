"""Test of the light install's build side (feat/os-light-install), without game files or compilers: made-up files in a
temporary folder only.

    python tests/os_light_test.py

Checks: scripts/setup.py cleanup level A removes only the lifted C (gen_eh_o2, gen_nro_eh_o2) of a finished build, keeps
the objects, records it in work\\gen_removed.json, and does nothing without work\\gen_cleanup.txt, with SSBU_BUILD_CLEANUP=0,
or when the game library is missing; relift_for asks for the lift only when compile, nro or link will run and the C was
removed. tools/lifter/build_nro.py compile_jobs keeps a unit whose generated files are newer than its object but the same
bytes as recorded (_srchash.json), compiles it again when the bytes differ, and RECOMP_NRO_CONTENT_CHECK=0 goes by the
dates alone.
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
    with open(path, 'w') as f:
        f.write(text)
    if when is not None:
        os.utime(path, (when, when))


def fake_cx(build):
    cx = types.SimpleNamespace(build=build, work=os.path.join(build, 'work'), posix=False, linux=False, mac=False,
                               state={'done': {'link': {'secs': 1}}})
    return cx


def test_cleanup():
    import setup
    tmp = tempfile.mkdtemp(prefix='os_light_')
    try:
        cx = fake_cx(tmp)
        w = cx.work
        for d in ('gen_eh_o2', 'gen_nro_eh_o2/lua2cpp_mario'):
            write(os.path.join(w, d, 'c_0000.c'), 'int a;' * 1000)
        write(os.path.join(w, 'obj_r1', 'c_0000.obj'))
        write(os.path.join(w, 'obj_nro_eh_o2r1', 'lua2cpp_mario', 'g_c_0000.obj'))
        write(os.path.join(w, 'ssbu_game_r1.dll'))
        write(os.path.join(w, 'nro_bin_eh_o2r1', 'lua2cpp_mario.dll'))

        setup.cleanup_gen(cx)
        check('no policy file: nothing removed', os.path.isdir(os.path.join(w, 'gen_eh_o2')) and not setup.gen_removed(cx))

        write(os.path.join(w, setup.GEN_POLICY), 'A\n')
        os.environ['SSBU_BUILD_CLEANUP'] = '0'
        setup.cleanup_gen(cx)
        check('SSBU_BUILD_CLEANUP=0: nothing removed', os.path.isdir(os.path.join(w, 'gen_eh_o2')))
        del os.environ['SSBU_BUILD_CLEANUP']

        os.remove(os.path.join(w, 'ssbu_game_r1.dll'))
        setup.cleanup_gen(cx)
        check('game library missing: nothing removed', os.path.isdir(os.path.join(w, 'gen_eh_o2')))
        write(os.path.join(w, 'ssbu_game_r1.dll'))

        cx.state['done'] = {}
        setup.cleanup_gen(cx)
        check('link not done: nothing removed', os.path.isdir(os.path.join(w, 'gen_eh_o2')))
        cx.state['done'] = {'link': {'secs': 1}}

        todo = setup.STEPS
        check('C there: no relift', setup.relift_for(cx, todo, {'compile': 1, 'nro': 1, 'link': 1}, set()) == [])
        freed = setup.cleanup_gen(cx)
        check('policy A: both C folders removed', not os.path.exists(os.path.join(w, 'gen_eh_o2')) and not os.path.exists(os.path.join(w, 'gen_nro_eh_o2')))
        check('policy A: objects, library, modules kept', all(os.path.isfile(os.path.join(w, p)) for p in (
            'obj_r1/c_0000.obj', 'obj_nro_eh_o2r1/lua2cpp_mario/g_c_0000.obj', 'ssbu_game_r1.dll', 'nro_bin_eh_o2r1/lua2cpp_mario.dll')))
        rec = setup.gen_removed(cx)
        check('policy A: gen_removed.json written', rec and rec.get('level') == 'A' and set(rec.get('removed', [])) == set(setup.GEN_DIRS))
        check('policy A: freed counted', freed > 0)
        done = {'compile': 1, 'nro': 1, 'link': 1}
        check('removed, nothing to build: no relift', setup.relift_for(cx, todo, done, set()) == [])
        check('removed, link to run: relift', setup.relift_for(cx, todo, {'compile': 1, 'nro': 1}, set()) == ['link'])
        check('removed, compile forced: relift', setup.relift_for(cx, todo, done, {'compile'}) == ['compile'])
        check('removed, --only check: no relift', setup.relift_for(cx, ['deps', 'stage', 'check'], {}, set()) == [])
        check('second cleanup: nothing to do', setup.cleanup_gen(cx) == 0.0)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def test_nro_content():
    tmp = tempfile.mkdtemp(prefix='os_light_nro_')
    old = os.environ.get('RECOMP_NRO_CONTENT_CHECK')
    try:
        import build_nro
        build_nro.HERE = tmp                            # the headers the generated code includes: made up here
        for h in build_nro.GEN_HEADERS:
            write(os.path.join(tmp, h), '/* %s */' % h, time.time() - 1000)
        build_nro.unity = 2
        e = {'name': 'lua2cpp_test'}
        gen, obj = os.path.join(tmp, 'gen', 'lua2cpp_test'), os.path.join(tmp, 'obj', 'lua2cpp_test')
        os.makedirs(obj)
        past = time.time() - 500
        for n in ('c_0000.c', 'c_0001.c', 'c_0002.c', 'table.c'):
            write(os.path.join(gen, n), 'int %s;' % n[:-2], past)

        def objs_now():
            for n in ('g_c_0000.obj', 'c_0002.obj', 'table.obj', '_shim.obj'):
                write(os.path.join(obj, n), 'o', time.time())
        write(os.path.join(tmp, 'nro_shim.c'), 's', past)

        build_nro.CONTENT_CHECK = True
        _, todo = build_nro.compile_jobs(e, gen, obj, '-O0')
        check('first build: every unit compiled', len(todo) == 4)
        objs_now()
        build_nro.write_hashes(obj)                     # (link_module does it after a clean compile)
        check('record written', os.path.isfile(os.path.join(obj, build_nro.HASH_FILE)))
        _, todo = build_nro.compile_jobs(e, gen, obj, '-O0')
        check('up to date: nothing compiled', todo == [])
        build_nro.write_hashes(obj)

        # cleanup level A, then a lift that writes the same bytes with new dates
        shutil.rmtree(gen)
        later = time.time() + 100
        for n in ('c_0000.c', 'c_0001.c', 'c_0002.c', 'table.c'):
            write(os.path.join(gen, n), 'int %s;' % n[:-2], later)
        _, todo = build_nro.compile_jobs(e, gen, obj, '-O0')
        check('same bytes, newer dates: kept (no compile)', todo == [])
        build_nro.write_hashes(obj)

        write(os.path.join(gen, 'c_0001.c'), 'int changed;', later)
        _, todo = build_nro.compile_jobs(e, gen, obj, '-O0')
        check('one file changed: only its unit compiled', [j[1] for j in todo] == ['g_c_0000.c'])
        build_nro._pending.pop(obj, None)                # (a failed compile: no record written)

        write(os.path.join(gen, 'c_0001.c'), 'int c_0001;', later)
        build_nro.CONTENT_CHECK = False
        _, todo = build_nro.compile_jobs(e, gen, obj, '-O0')
        check('RECOMP_NRO_CONTENT_CHECK=0: the dates alone (all newer: all compiled)', len(todo) == 3)
    finally:
        if old is None:
            os.environ.pop('RECOMP_NRO_CONTENT_CHECK', None)
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    test_cleanup()
    test_nro_content()
    print('all passed' if not fails else '%d FAILED' % fails)
    sys.exit(1 if fails else 0)
