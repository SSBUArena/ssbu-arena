"""(fix/0281) Tests of the repair fallbacks and of OpenSmash's damaged game data, without game files, compilers or a build:
made-up files in a temporary folder only.

    python tests/repair_0281_test.py

Checks:
- scripts/verify.py: a changed ssbu_glslang.dll / ssbu_native.exe / SDL3.dll is made again by the link step only (it used to mark
  the compile: a light install recompiled the game, ~50 min); the game DLL still by the compile.
- scripts/setup.py host_headers: quad_tests.h / sdktest_data.h made when missing before a build of everything here (the tables step
  skips them with a prebuilt runtime, so the fallback stopped at the link); nothing when they are there. gen_quad_tests.py run for
  real in the temporary folder (it needs nothing else).
- scripts/install.py find_runtime: the release's package cannot be downloaded (an unpublished version, no internet) -> the package
  this install was linked with (build\\runtime) instead of building everything here.
- scripts/update.py: the latest release older than this copy -> nothing changed (never back to an older version).
- scripts/shared_gamedata.py Damaged: the text names the damage, OpenSmash's own unconfirmed blocks and the two SHA-256s; relink's
  JSON line carries the details; install.py's error line has action "opensmash_data_damaged" and the details.
"""
import contextlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(REPO, 'scripts'))
import verify  # noqa: E402
import setup  # noqa: E402
import install  # noqa: E402
import update  # noqa: E402
import shared_gamedata as sg  # noqa: E402

fails = 0


def check(what, ok):
    global fails
    print(('ok    ' if ok else 'FAIL  ') + what)
    fails += 0 if ok else 1


tmp = tempfile.mkdtemp(prefix='repair0281_')
try:
    # --- verify.py: which step makes a work file again
    check('verify: ssbu_glslang.dll -> link', verify.remade_by('work/ssbu_glslang.dll') == 'link')
    check('verify: ssbu_native.exe -> link', verify.remade_by('work/ssbu_native.exe') == 'link')
    check('verify: SDL3.dll -> link', verify.remade_by('work/SDL3.dll') == 'link')
    check('verify: the game DLL -> compile', verify.remade_by('work/ssbu_game_r1.dll') == 'compile')

    # a made-up build: ssbu_glslang.dll changed -> link and check to run again, the compile stays done
    b = os.path.join(tmp, 'build')
    os.makedirs(os.path.join(b, 'work'))
    with open(os.path.join(b, 'work', 'ssbu_glslang.dll'), 'wb') as f:
        f.write(b'old dll')
    with contextlib.redirect_stdout(io.StringIO()):
        verify.write(b)
    with open(os.path.join(b, 'work', 'ssbu_glslang.dll'), 'wb') as f:
        f.write(b'a dll built here')
    done = {s: {'secs': 1, 'at': 'x'} for s in setup.STEPS}
    with open(os.path.join(b, 'state.json'), 'w') as f:
        json.dump({'done': done, 'mode': 'package'}, f)
    with contextlib.redirect_stdout(io.StringIO()) as out:
        verify.repair(b, quick=False)
    st = json.load(open(os.path.join(b, 'state.json')))['done']
    check('verify repair: a changed ssbu_glslang.dll -> link and check again, compile kept (%s)' % out.getvalue().strip().splitlines()[-1],
          'compile' in st and 'link' not in st and 'check' not in st and 'lift' in st)

    # --- setup.py host_headers
    class Cx:
        def __init__(self, work):
            self.work, self.calls = work, []

        def run(self, step, argv, **k):
            self.calls.append(os.path.basename(argv[-1]))
            subprocess.run(argv, cwd=self.work, check=True, stdout=subprocess.DEVNULL)
    w = os.path.join(tmp, 'work')
    os.makedirs(w)
    shutil.copy2(os.path.join(REPO, 'tools', 'lifter', 'gen_quad_tests.py'), w)
    with open(os.path.join(w, 'sdktest_data.h'), 'w') as f:      # (gen_sdktest.py needs suyu's sources: there already here)
        f.write('/* made-up */\n')
    cx = Cx(w)
    with contextlib.redirect_stdout(io.StringIO()):
        setup.host_headers(cx)
    check('setup host_headers: the missing quad_tests.h made (gen_quad_tests.py, %d bytes), sdktest_data.h left'
          % (os.path.getsize(os.path.join(w, 'quad_tests.h')) if os.path.isfile(os.path.join(w, 'quad_tests.h')) else 0),
          cx.calls == ['gen_quad_tests.py'] and os.path.getsize(os.path.join(w, 'quad_tests.h')) > 1000)
    cx.calls = []
    with contextlib.redirect_stdout(io.StringIO()):
        setup.host_headers(cx)
    check('setup host_headers: both there -> nothing run', cx.calls == [])
    check('setup host_headers: called by the link step without a runtime package',
          'host_headers(cx)' in open(os.path.join(REPO, 'scripts', 'setup.py'), encoding='utf-8').read().split('def step_link', 1)[1].split('def link_linux', 1)[0])

    # --- install.py find_runtime: no download -> this install's own package
    class A:
        no_runtime = False
        runtime = None
    old = (install.RUNTIME_RELEASE, install.BUILD, install.DEPS)
    try:
        install.RUNTIME_RELEASE = ('http://127.0.0.1:9/ssbu-runtime-test.zip', '0' * 64)
        install.BUILD = os.path.join(tmp, 'ib')
        install.DEPS = os.path.join(tmp, 'deps')
        why = []
        with contextlib.redirect_stdout(io.StringIO()):
            got = install.find_runtime(A(), why)
        check('install find_runtime: no download and no package here -> build here (None, a reason)', got is None and why)
        os.makedirs(os.path.join(install.BUILD, 'runtime'))
        with open(os.path.join(install.BUILD, 'runtime', 'manifest.json'), 'w') as f:
            f.write('{}')
        with contextlib.redirect_stdout(io.StringIO()) as out:
            got = install.find_runtime(A(), [])
        check('install find_runtime: no download -> the package this install has (build\\runtime)',
              got == os.path.join(install.BUILD, 'runtime') and 'already has is used' in out.getvalue())
    finally:
        install.RUNTIME_RELEASE, install.BUILD, install.DEPS = old

    # --- update.py: never back to an older release
    check('update: v0.2.80 older than 0.2.81', update.older('v0.2.80', '0.2.81'))
    check('update: v0.2.81 / v0.2.82 not older than 0.2.81', not update.older('v0.2.81', '0.2.81') and not update.older('v0.2.82', '0.2.81'))
    check('update: unknown versions -> the commit decides', not update.older(None, '0.2.81') and not update.older('v0.2.80', None) and not update.older('main', '0.2.81'))
    check('update: this copy\'s version read from ArenaLauncher.csproj (%s)' % update.copy_version(), bool(update.copy_version()))

    # --- shared_gamedata.py Damaged
    os_root = os.path.join(tmp, 'OpenSmash')
    os.makedirs(os.path.join(os_root, 'dump', 'modules'))
    with open(os.path.join(os_root, 'dump', 'modules', 'romfs.unverified.txt'), 'w') as f:
        f.write('# made-up\n1234\n5678\n')
    e = sg.Damaged(os_root, '13.0.5', 'a' * 64, sg.ARC_SHA256['13.0.5'])
    t = str(e)
    # (fix/0292-arc7) with OpenSmash's own list the text says the cause (blocks its installer could not confirm, a game file with an
    # earlier update merged in) and why OpenSmash starts anyway, not "damaged"; the hint says which file to set it up from
    check('damaged: the text says the 2 blocks OpenSmash could not confirm, the merged-in update and both SHA-256s',
          'not exactly game update 13.0.5' in t and '2 block(s)' in t and 'merged in' in t and 'best guess' in t and
          'a' * 64 in t and sg.ARC_SHA256['13.0.5'] in t and 'romfs.unverified.txt' in t and 'damaged' not in t)
    check('damaged: the blocks come first (the reports keep 400 characters)', t.index('2 block(s)') < 200 and len(t) < 900)
    check('damaged: the hint names the original release / a 13.0.5 merged dump', e.hint == sg.UNCONFIRMED_HINT and
          '1.0.0' in e.hint and '13.0.5 merged in' in e.hint)
    check('damaged: a NotUsable (never used), details for OpenSmash',
          isinstance(e, sg.NotUsable) and e.details['unverified_blocks'] == 2 and e.details['sha256'] == 'a' * 64 and
          e.details['expected_sha256'] == sg.ARC_SHA256['13.0.5'] and e.details['game_version'] == '13.0.5' and
          e.details['unverified_loaded'] is None and e.details['unverified_offsets'] == ['', ''])
    # OpenSmash's real format (tools/update.py report_unverified): 7 blocks, what each holds indented, loaded / listed
    rep = ('# 16 KB blocks of the updated RomFS whose bytes are unconfirmed: <block> <image offset>, then what\n'
           '# each holds, indented: "loaded" (the game reads it) or "listed" (music, movies, padding)\n'
           '# 7 blocks, 5 inside files the game loads\n')
    for k in range(7):
        b = 613780 + 3 * k
        rep += '%d %#x\n' % (b, b * 0x4000)
        rep += ('  loaded file data.arc+0x%x (0x8000 bytes): path hash40 0x%010x\n' % (0x1000000 * k, 0x1234 + k) if k < 5
                else '  listed no file: padding between files\n')
        if k == 0:
            rep += '  listed stream data.arc+0x10 (0x20 bytes): hash40 0x0000001234, music or a movie\n'
    with open(os.path.join(os_root, 'dump', 'modules', 'romfs.unverified.txt'), 'w', newline='\n') as f:
        f.write(rep)
    e7 = sg.Damaged(os_root, '13.0.5', 'c' * 64, sg.ARC_SHA256['13.0.5'])
    t7 = str(e7)
    check('7 blocks: counted, 5 of them in files the game loads, their offsets in the details',
          e7.details['unverified_blocks'] == 7 and e7.details['unverified_loaded'] == 5 and
          e7.details['unverified_offsets'][0] == '%#x' % (613780 * 0x4000) and len(e7.details['unverified_offsets']) == 7 and
          '7 block(s)' in t7 and '5 of them in files the game loads' in t7)
    check('7 blocks: the list for the log has the block lines and what they hold, no comments',
          len(e7.listing) == 15 and e7.listing[0].startswith('613780 ') and not any(l.startswith('#') for l in e7.listing))
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        install.say_unverified(e7)
    check('7 blocks: install.py says the list in its log', 'romfs.unverified.txt' in buf.getvalue() and
          buf.getvalue().count('path hash40') == 5)
    shutil.rmtree(os.path.join(os_root, 'dump', 'modules'))
    e2 = sg.Damaged(os_root, '13.0.5', 'b' * 64, sg.ARC_SHA256['13.0.5'])
    check('damaged: without OpenSmash\'s list the text has no blocks', 'block' not in str(e2) and e2.details['unverified_list'] is None)
    check('damaged: without OpenSmash\'s list it is said as damaged, with the old hint and an empty list',
          "game data is damaged" in str(e2) and e2.hint == sg.DAMAGED_HINT and e2.listing == [] and
          e2.details['unverified_offsets'] == [] and e2.details['unverified_loaded'] is None)
    # relink's JSON line
    orig = sg.relink
    try:
        def bad_relink(build, folder, say=None):
            raise e
        sg.relink = bad_relink
        with contextlib.redirect_stdout(io.StringIO()) as out:
            rc = sg.main(['relink', tmp])
        j = json.loads(out.getvalue().strip().splitlines()[-1])
        check('damaged: relink -> ok false, why, damaged details (rc %d)' % rc, rc == 1 and not j['ok'] and j['damaged']['unverified_blocks'] == 2)
    finally:
        sg.relink = orig
    # the test aid: SSBU_SHARED_TEST_ARC_SHA256 makes a good data.arc read as damaged (verify_late with a made-up read)
    out_l = os.path.join(tmp, 'dump_shared')
    os.makedirs(os.path.join(out_l, 'romfs'))
    with open(os.path.join(out_l, 'shared_from.json'), 'w') as f:
        json.dump({'root': os_root, 'version': '13.0.5', 'arc_size': 1}, f)
    orig_sha = sg.arc_sha256
    try:
        sg.arc_sha256 = lambda arcl, size: sg.ARC_SHA256['13.0.5']       # the read gives the good SHA-256
        os.environ['SSBU_SHARED_TEST_ARC_SHA256'] = '0' * 64
        try:
            sg.verify_late(out_l)
            got = None
        except sg.Damaged as x:
            got = x
        check('test aid: SSBU_SHARED_TEST_ARC_SHA256 -> a good read is Damaged', got is not None and got.details['expected_sha256'] == '0' * 64)
        del os.environ['SSBU_SHARED_TEST_ARC_SHA256']
        rec = sg.verify_late(out_l)
        check('test aid unset: the good read is accepted', rec.get('sha256') == sg.ARC_SHA256['13.0.5'])
    finally:
        sg.arc_sha256 = orig_sha
        os.environ.pop('SSBU_SHARED_TEST_ARC_SHA256', None)
    # find_inputs: SSBU_INPUTS_SCAN=0 looks at nothing on the PC
    import find_inputs
    os.environ['SSBU_INPUTS_SCAN'] = '0'
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            r = find_inputs.scan([])
        check('test aid: SSBU_INPUTS_SCAN=0 -> no base game, update or dump found', not r['base'] and not r['updates'] and not r['best'].get('dump'))
    finally:
        del os.environ['SSBU_INPUTS_SCAN']
    # install.py's error line
    st = install.Stop('m', sg.DAMAGED_HINT, sg.DAMAGED_ACTION, e.details)
    check('damaged: install.py Stop carries the action and the details', st.action == 'opensmash_data_damaged' and st.extra['sha256'] == 'a' * 64)
    src = open(os.path.join(REPO, 'scripts', 'install.py'), encoding='utf-8').read()
    check('damaged: the error line is emitted with the extra fields', "P.emit(ev='error', msg=e.msg, hint=e.hint, action=e.action, **" in src)
finally:
    shutil.rmtree(tmp, ignore_errors=True)

print('all passed' if not fails else '%d FAILED' % fails)
sys.exit(1 if fails else 0)
