"""Test of the small installer fixes of 0.2.93, without game files, compilers or a build: setup.py is never started (install.stream
is replaced) and the menu's GIF download is never made (urlopen is replaced).

    python tests/install_0293_test.py

Checks: step_build passes the precheck's RAM rule (cx.jobs) to setup.py as --jobs on Windows when the player gave none, and the
player's own --jobs when given. tools/ui/loading_inhale.py --download: offline it prints one line (no traceback) and writes
nothing; with the GIF already there it does not download it again and still makes the atlas. check_given_update says what an
update's version number means ("v1310720, an older update than 13.0.5") and names 13.0.5; tools/extract/dump_folder.py says a
program NCA with no ExeFS as install.py's "NOT THE GAME" line, not as an AssertionError.
"""
import contextlib
import io
import os
import sys
import tempfile
import types
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'scripts'))
import install  # noqa: E402

fails = 0


def check(what, ok):
    global fails
    print(('ok    ' if ok else 'FAIL  ') + what)
    fails += 0 if ok else 1


# ---------------------------------------------------------------------------------------------- step_build: --jobs to setup.py
class FakeProg:
    def __init__(self):
        self.t0 = {}

    def start(self, s):
        pass

    def end(self, *a, **k):
        pass


def build_cmd(given, rule):
    seen = {}

    def fake_stream(cmd, **kw):
        seen['cmd'] = cmd
        return 0, []
    old_stream, old_late = install.stream, install.late_join
    install.stream, install.late_join = fake_stream, lambda cx: None
    try:
        a = types.SimpleNamespace(dry_run=False, jobs=given, no_inline=False)
        cx = types.SimpleNamespace(a=a, st=None, dump='dump', setup_args=[], rebuild_from=None, jobs=given or rule)
        install.step_build(cx, FakeProg())
    finally:
        install.stream, install.late_join = old_stream, old_late
    cmd = seen.get('cmd', [])
    return cmd[cmd.index('--jobs') + 1] if '--jobs' in cmd else None


if sys.platform == 'win32':
    check('build: no --jobs given -> setup.py gets the RAM rule (10)', build_cmd(None, 10) == '10')
    check('build: --jobs 3 given -> setup.py gets 3', build_cmd(3, 10) == '3')
    check('build: default_jobs follows precheck (16 GB -> 10 on a 12-thread PC)',
          __import__('precheck').suggested_jobs(15.9) == min(10, os.cpu_count() or 2))
else:
    check('build (not Windows): no --jobs given -> none passed (setup.py shares the RAM itself)', build_cmd(None, 10) is None)


# ---------------------------------------------------------------------------------------------- the menu's Kirby GIF
sys.path.insert(0, os.path.join(HERE, '..', 'tools', 'ui'))
try:
    import loading_inhale  # noqa: E402
    from PIL import Image  # noqa: E402
except ImportError as e:                         # numpy / Pillow are the installer's (requirements.txt)
    loading_inhale = None
    print('skip  Kirby GIF checks: %s' % e)
if loading_inhale:
    import urllib.error
    calls = []

    def offline(url, timeout=None):
        calls.append(url)
        raise urllib.error.URLError('[WinError 10061] refused')

    def run_inhale(repo):
        old = (loading_inhale.REPO, loading_inhale.urlopen, sys.argv)
        loading_inhale.REPO, loading_inhale.urlopen, sys.argv = Path(repo), offline, ['loading_inhale.py', '--download']
        out, err = io.StringIO(), None
        try:
            with contextlib.redirect_stdout(out):
                loading_inhale.main()
        except BaseException as e:               # noqa: BLE001
            err = e
        finally:
            loading_inhale.REPO, loading_inhale.urlopen, sys.argv = old
        return out.getvalue(), err

    with tempfile.TemporaryDirectory() as d:
        out, err = run_inhale(d)
        check('kirby offline: no exception', err is None)
        check('kirby offline: one quiet line', out.count('\n') == 1 and 'not made this time' in out and 'Traceback' not in out)
        check('kirby offline: nothing written', not os.path.exists(os.path.join(d, 'media', 'loading_kirby.png'))
              and not os.path.exists(os.path.join(d, 'media', 'sources', 'KirbyInhale.gif')))
        # a whole GIF already there (made up: 18 frames of 687 x 463): no download, the atlas is made
        os.makedirs(os.path.join(d, 'media', 'sources'))
        frames = [Image.new('P', (687, 463), i) for i in range(18)]
        frames[0].save(os.path.join(d, 'media', 'sources', 'KirbyInhale.gif'), save_all=True, append_images=frames[1:])
        del calls[:]
        out, err = run_inhale(d)
        check('kirby GIF there: not downloaded again', not calls and err is None)
        check('kirby GIF there: atlas made', os.path.isfile(os.path.join(d, 'media', 'loading_kirby.png')))
        # a GIF cut short: downloaded again (offline here: the quiet line)
        with open(os.path.join(d, 'media', 'sources', 'KirbyInhale.gif'), 'r+b') as f:
            f.truncate(100)
        out, err = run_inhale(d)
        check('kirby GIF cut short: downloaded again', len(calls) == 1 and err is None and 'not made this time' in out)


# ---------------------------------------------------------------------------------------------- readable install messages
print('update_age: %r' % install.update_age(1310720))
check('update age: v1310720 (index 20) is older than 13.0.5', install.update_age(1310720) == ', an older update than 13.0.5')
check('update age: v1900544 is 13.0.3', install.update_age(1900544) == ', that is 13.0.3')
check('update age: 13.0.2 and 13.0.4 by name, 13.0.5 and junk: nothing added',
      [install.update_age(v) for v in (1835008, 1966080, 2031616, None, 'x', 5)] == [', that is 13.0.2', ', that is 13.0.4', '', '', '', ''])
with tempfile.TemporaryDirectory() as d:
    import find_inputs
    base = os.path.join(d, 'Super Smash Bros Ultimate [01006A800016E000][v0].nsp')
    old = os.path.join(d, 'Super Smash Bros Ultimate [01006A800016E800][v1310720].nsp')
    u3 = os.path.join(d, 'Super Smash Bros. Ultimate v13.0.3 [01006A800016E800].nsp')
    for p in (base, old, u3):
        open(p, 'wb').close()
    items = [find_inputs.classify_game_file(p) for p in (base, old, u3)]
    r = {'base': [i for i in items if i and i['kind'] == 'base'], 'updates': [i for i in items if i and i['kind'] == 'update']}

    def stop(upd):
        try:
            install.check_given_update(upd, base, r)
            return None
        except install.Stop as e:
            return e
    e = stop(old)
    print('message: %s | %s' % (e and e.msg, e and e.hint))
    check('old update: stops, the number explained', e is not None and 'v1310720, an older update than 13.0.5' in e.msg)
    check('old update: the hint names 13.0.5 first', e is not None and e.hint.startswith('Choose the update 13.0.5'))
    e = stop(u3)
    check('13.0.3 by name: no "that is 13.0.3" added', e is not None and 'version 13.0.3 (' in e.msg and 'that is' not in e.msg)

sys.path.insert(0, os.path.join(HERE, '..', 'tools', 'extract'))
try:
    import dump_folder  # noqa: E402
except ImportError as e:                         # pycryptodome (requirements.txt)
    dump_folder = None
    print('skip  dump_folder checks: %s' % e)
if dump_folder:
    class FakeNca:
        def __init__(self, name):
            self.name, self.nsp, self.header = name, self, bytes(0x220)

        def section(self, i):
            return {'fs': bytes(0x48), 'crypto': 4 if 'upd' in self.name else 3}

        def read(self, sec, off, size):
            return b'NOPE' + bytes(size - 4)
    fake = types.SimpleNamespace(open_package=lambda p: p, Nca=lambda p: FakeNca(os.path.basename(p) + '.nca'),
                                 check_game_title=lambda n, what, path: None, extract=lambda *a: None)
    old_rx, old_argv = dump_folder.rx, sys.argv
    dump_folder.rx = fake
    out = io.StringIO()
    with tempfile.TemporaryDirectory() as d:
        sys.argv = ['dump_folder.py', 'base.nsp', 'upd.nsp', d]
        try:
            with contextlib.redirect_stdout(out):
                rc = dump_folder.main()
        except BaseException as e:               # noqa: BLE001
            rc = e
        finally:
            dump_folder.rx, sys.argv = old_rx, old_argv
    lines = [l for l in out.getvalue().splitlines() if l.startswith('NOT THE GAME: ')]
    print(lines and lines[0])
    check('no ExeFS: code 3 and install.py\'s NOT THE GAME line', rc == 3 and len(lines) == 1 and 'upd.nsp' in lines[0]
          and 'no ExeFS' in lines[0])

print('%d failed' % fails if fails else 'all passed')
sys.exit(1 if fails else 0)
