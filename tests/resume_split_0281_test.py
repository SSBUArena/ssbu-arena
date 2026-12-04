"""(fix/resume-split-0281) Test of the resume after a compile stopped half-way, without game files or compilers: made-up files
in a temporary folder only.

    python tests/resume_split_0281_test.py

Checks: scripts/setup.py drop_incomplete_units, run before the compile and nro steps:
- a script module's unit whose -O0 half was being compiled when the setup was stopped (<unit>.obj there, clang's
  <module>_big\\<unit>_b-<random>.obj.tmp left, no <unit>_b.obj; the 04/12 Kirby case) loses its object and the leftover,
  so tools/lifter/build_nro.py compile_jobs compiles it again (without the check it counted it as up to date: the module
  linked without its -O0 half, "undefined symbol u_...", exit 31 on every resume); the other units stay;
- the same from llc's <unit>.obj.part and the pipeline's .fe.bc / .opt.bc;
- light install (cleanup A): a unit whose -O0 C is still in <module>_tu with <unit>.obj but without <unit>_b.obj is compiled
  again; without cleanup A (its C stays after a good compile) it is not touched;
- a complete pair stays up to date (nothing removed, compile_jobs compiles nothing), also with a record (_srchash.json) and
  newer dates;
- the game's leftovers (obj_r1, obj_r1_big) are removed, the game's objects kept (build_opt.py cold_phase checks its units);
- SSBU_BUILD_RESUME_CHECK=0: nothing done.
"""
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
    return types.SimpleNamespace(build=build, work=os.path.join(build, 'work'), posix=False, linux=False, mac=False,
                                 state={'done': {}})


def test_names():
    import setup
    cases = {'g_c_005a_b-1a2b3c4d.obj.tmp': 'g_c_005a', 'g_c_005a-9z8y7x6w.obj.tmp': 'g_c_005a', 'g_c_005a.obj.part': 'g_c_005a',
             'g_c_005a.fe-abcdefgh.bc.tmp': 'g_c_005a', 'c_0001.opt.bc': 'c_0001', 'c_0001.a.ll': 'c_0001', 'c_0001.b.ll': 'c_0001',
             '_shim-12345678.obj.tmp': '_shim', 'g_c_005a.obj': None, 'g_c_005a_b.obj': None, '_srchash.json.tmp': None,
             'g_c_0000_b.parts.tmp': None, 'g_c_0000.mem': None}
    bad = {n: (setup.leftover_unit(n), want) for n, want in cases.items() if setup.leftover_unit(n) != want}
    check('leftover names -> unit (%d cases)%s' % (len(cases), '' if not bad else ': %r' % bad), not bad)


def test_resume():
    import setup
    import build_nro
    tmp = tempfile.mkdtemp(prefix='resume_split_')
    try:
        cx = fake_cx(tmp)
        w = cx.work
        build_nro.HERE = tmp                            # the headers the generated code includes: made up here
        for h in build_nro.GEN_HEADERS:
            write(os.path.join(tmp, h), '/* %s */' % h, time.time() - 1000)
        write(os.path.join(tmp, 'nro_shim.c'), 's', time.time() - 1000)
        build_nro.unity = 2
        build_nro.CONTENT_CHECK = True
        e = {'name': 'lua2cpp_kirby'}
        gen = os.path.join(w, 'gen_nro_eh_o2', 'lua2cpp_kirby')
        obj = os.path.join(w, setup.NRO_OBJ, 'lua2cpp_kirby')
        big, tu = obj + '_big', obj + '_tu'
        os.makedirs(obj)
        past = time.time() - 500
        for n in ('c_0000.c', 'c_0001.c', 'c_0002.c', 'c_0003.c', 'c_0004.c', 'c_0005.c', 'table.c'):
            write(os.path.join(gen, n), 'int %s;' % n[:-2], past)
        units = ('g_c_0000', 'g_c_0002', 'g_c_0004')
        build_nro.compile_jobs(e, gen, obj, '-O0')      # (writes the units' .mem files)
        build_nro._pending.pop(obj, None)
        now = time.time()
        for u in units + ('table', '_shim'):
            write(os.path.join(obj, u + '.obj'), 'o', now)
        for u in units:
            write(os.path.join(big, u + '_b.obj'), 'b', now)
        _, todo = build_nro.compile_jobs(e, gen, obj, '-O0')
        check('complete module: up to date', todo == [])
        build_nro.write_hashes(obj)

        # complete pairs: nothing to do (also a light install whose units' C was removed)
        write(os.path.join(w, setup.GEN_POLICY), 'A\n')
        check('complete pairs: nothing removed', setup.drop_incomplete_units(cx) == {} and
              all(os.path.isfile(os.path.join(obj, u + '.obj')) and os.path.isfile(os.path.join(big, u + '_b.obj')) for u in units))

        # the 04/12 case: stopped while g_c_0002's -O0 half compiled (C of the light install still in _tu)
        os.remove(os.path.join(big, 'g_c_0002_b.obj'))
        write(os.path.join(big, 'g_c_0002_b-1a2b3c4d.obj.tmp'), 'half')
        write(os.path.join(tu, 'g_c_0002.c'), 'unit')
        write(os.path.join(tu, 'g_c_0002_b.c'), 'unit b')
        _, todo = build_nro.compile_jobs(e, gen, obj, '-O0')
        build_nro._pending.pop(obj, None)
        check('without the check: the half-built unit counts as up to date (the bug)', todo == [])
        redo = setup.drop_incomplete_units(cx)
        check('stopped -O0 compile: the unit is compiled again', redo == {'lua2cpp_kirby': ['g_c_0002']})
        check('  its object and the .tmp removed', not os.path.exists(os.path.join(obj, 'g_c_0002.obj')) and not os.listdir(big) == [] and
              not any(n.endswith('.tmp') for n in os.listdir(big)))
        check('  the other units kept', all(os.path.isfile(os.path.join(obj, u + '.obj')) and os.path.isfile(os.path.join(big, u + '_b.obj'))
                                            for u in ('g_c_0000', 'g_c_0004')))
        _, todo = build_nro.compile_jobs(e, gen, obj, '-O0')
        build_nro._pending.pop(obj, None)
        check('  compile_jobs: only that unit compiled (both halves)', [j[1] for j in todo] == ['g_c_0002.c'])
        write(os.path.join(obj, 'g_c_0002.obj'), 'o', time.time())
        write(os.path.join(big, 'g_c_0002_b.obj'), 'b', time.time())
        os.remove(os.path.join(tu, 'g_c_0002.c'))
        os.remove(os.path.join(tu, 'g_c_0002_b.c'))   # (RECOMP_TU_DROP after both objects)
        check('  after the compile: nothing more to do', setup.drop_incomplete_units(cx) == {})

        # light install, stopped between the two halves before clang made its .tmp (or a crash lost it)
        os.remove(os.path.join(big, 'g_c_0004_b.obj'))
        write(os.path.join(tu, 'g_c_0004_b.c'), 'unit b')
        os.remove(os.path.join(w, setup.GEN_POLICY))
        check('no cleanup A: a unit with its -O0 C kept is not touched', setup.drop_incomplete_units(cx) == {} and
              os.path.isfile(os.path.join(obj, 'g_c_0004.obj')))
        write(os.path.join(w, setup.GEN_POLICY), 'A\n')
        check('cleanup A: -O0 C there, no _b.obj -> compiled again', setup.drop_incomplete_units(cx) == {'lua2cpp_kirby': ['g_c_0004']}
              and not os.path.exists(os.path.join(obj, 'g_c_0004.obj')))
        os.remove(os.path.join(tu, 'g_c_0004_b.c'))
        write(os.path.join(obj, 'g_c_0004.obj'), 'o', time.time())
        write(os.path.join(big, 'g_c_0004_b.obj'), 'b', time.time())

        # llc / pipeline leftovers of the optimised half
        write(os.path.join(obj, 'g_c_0000.obj.part'), 'p')
        write(os.path.join(obj, 'g_c_0000.fe.bc'), 'p')
        check('llc .obj.part / .fe.bc: the unit compiled again', setup.drop_incomplete_units(cx) == {'lua2cpp_kirby': ['g_c_0000']}
              and not os.path.exists(os.path.join(obj, 'g_c_0000.obj')) and not os.path.exists(os.path.join(big, 'g_c_0000_b.obj'))
              and not os.path.exists(os.path.join(obj, 'g_c_0000.obj.part')))
        write(os.path.join(obj, 'g_c_0000.obj'), 'o', time.time())
        write(os.path.join(big, 'g_c_0000_b.obj'), 'b', time.time())

        # a record and newer dates (a lift again after cleanup A): the complete pairs stay
        build_nro.write_hashes(obj)
        later = time.time() + 100
        for n in os.listdir(gen):
            os.utime(os.path.join(gen, n), (later, later))
        check('complete pairs, newer C: nothing removed', setup.drop_incomplete_units(cx) == {})
        _, todo = build_nro.compile_jobs(e, gen, obj, '-O0')
        build_nro._pending.pop(obj, None)
        check('  and compile_jobs keeps them (same bytes)', todo == [])

        # the game: leftovers removed, objects kept
        g, gb = os.path.join(w, 'obj_r1'), os.path.join(w, 'obj_r1_big')
        write(os.path.join(g, 'c_0001.obj'))
        write(os.path.join(g, 'c_0001.obj.part'))
        write(os.path.join(gb, 'g_c_0000_b.obj'))
        write(os.path.join(gb, 'g_c_0008_b-0f0f0f0f.obj.tmp'))
        write(os.path.join(gb, 'g_c_0000_b.parts'))
        check('game: nothing compiled again here', setup.drop_incomplete_units(cx) == {})
        check('  leftovers removed, objects and records kept', sorted(os.listdir(g)) == ['c_0001.obj'] and
              sorted(os.listdir(gb)) == ['g_c_0000_b.obj', 'g_c_0000_b.parts'])

        os.environ['SSBU_BUILD_RESUME_CHECK'] = '0'
        write(os.path.join(big, 'g_c_0002_b-1a2b3c4d.obj.tmp'), 'half')
        check('SSBU_BUILD_RESUME_CHECK=0: nothing done', setup.drop_incomplete_units(cx) == {} and
              os.path.isfile(os.path.join(big, 'g_c_0002_b-1a2b3c4d.obj.tmp')))
    finally:
        os.environ.pop('SSBU_BUILD_RESUME_CHECK', None)
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    test_names()
    test_resume()
    print('all passed' if not fails else '%d FAILED' % fails)
    sys.exit(1 if fails else 0)
