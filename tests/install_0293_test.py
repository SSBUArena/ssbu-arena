"""Test of the small installer fixes of 0.2.93, without game files, compilers or a build: setup.py is never started (install.stream
is replaced) and the menu's GIF download is never made (urlopen is replaced).

    python tests/install_0293_test.py

Checks: step_build passes the precheck's RAM rule (cx.jobs) to setup.py as --jobs on Windows when the player gave none, and the
player's own --jobs when given.
"""
import os
import sys
import types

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

print('%d failed' % fails if fails else 'all passed')
sys.exit(1 if fails else 0)
