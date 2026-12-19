"""Test of the small installer fixes of 0.2.93, without game files, compilers or a build: setup.py is never started (install.stream
is replaced) and the menu's GIF download is never made (urlopen is replaced).

    python tests/install_0293_test.py

Checks: step_build passes the precheck's RAM rule (cx.jobs) to setup.py as --jobs on Windows when the player gave none, and the
player's own --jobs when given. tools/ui/loading_inhale.py --download: offline it prints one line (no traceback) and writes
nothing; with the GIF already there it does not download it again and still makes the atlas.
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

print('%d failed' % fails if fails else 'all passed')
sys.exit(1 if fails else 0)
