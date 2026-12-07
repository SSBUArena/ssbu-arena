"""(0.2.85) install errors 2269fb2c / 2934a69d of 0.2.80 / 0.2.82: DLC packages (title 01006A800016F065 / F04F / F036) were given
as the base game and the update; dump_folder.py took their largest NCA as the "program NCA" and stopped in romfs_extract.py
Nca.section() with a bare StopIteration. Now only the game's title (01006A800016E000, update E800) is accepted, with a message
that says what the file is. Made-up NCAs only (no keys, no packages, nothing read from disk); no game runs.

    python tests/dlc_as_game_test.py

Checks:
  (a) title_note / check_game_title: the game and its update are accepted, a DLC says "is a DLC ... not the game", another title
      says "is not Super Smash Bros. Ultimate"
  (b) Nca.section() of an NCA without an ExeFS raises NoSection (a LookupError, not a StopIteration) naming the title
  (c) dump_folder.main() with a DLC as base and another as update: code 3, a "NOT THE GAME:" line for each, no ExeFS read
  (d) dump_folder.main() with the game + a DLC as update: code 3, one line (the update)
  (e) dump_folder.main() with the game and its update: passes the title check (stops later, in the made-up extract)
  (f) install.py turns the "NOT THE GAME:" lines into its own message and hint (not "Check that prod.keys ...")
"""
import contextlib
import io
import os
import struct
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'tools', 'extract'))
try:
    import romfs_extract as rx  # noqa: E402
except ImportError as e:                                 # pycryptodome missing: the tools need it anyway
    print('SKIP: %s' % e)
    sys.exit(0)
import dump_folder  # noqa: E402

FAILS = []


def check(cond, what):
    print('%s %s' % ('ok  ' if cond else 'FAIL', what))
    if not cond:
        FAILS.append(what)


def fake_nca(tid, types, name='abcd.nca'):
    """An Nca object without __init__ (no keys): header with the title at 0x210, sections of the given fs types."""
    n = rx.Nca.__new__(rx.Nca)
    h = bytearray(0xC00)
    h[0x200:0x204] = b'NCA3'
    h[0x210:0x218] = struct.pack('<Q', tid)
    n.header, n.name, n.nsp = bytes(h), name, None
    n.sections = [{'index': i, 'type': t, 'crypto': 3, 'fs': bytes(0x200), 'offset': 0, 'size': 0, 'ctr': bytes(8)}
                  for i, t in enumerate(types)]
    return n


GAME, UPDATE = 0x01006A800016E000, 0x01006A800016E800
DLC1, DLC2, OTHER = 0x01006A800016F065, 0x01006A800016F04F, 0x0100000000010000

# (a)
check(rx.check_game_title(fake_nca(GAME, [1, 0]), 'base game', 'x.nsp') is None, '(a) the game (E000) accepted')
check(rx.check_game_title(fake_nca(UPDATE, [1, 0]), 'update', 'x.nsp') is None, '(a) the update (E800) accepted')
m = rx.check_game_title(fake_nca(DLC1, [0]), 'base game', r'C:\x\Spirit Board [01006A800016F065][v0].nsp')
check(m and 'is a DLC of Super Smash Bros. Ultimate' in m and '01006A800016F065' in m and 'Spirit Board' in m, '(a) DLC named as a DLC: %s' % m)
m = rx.check_game_title(fake_nca(OTHER, [1, 0]), 'update', 'y.nsp')
check(m and 'is not Super Smash Bros. Ultimate' in m, '(a) another title named: %s' % m)

# (b)
try:
    fake_nca(DLC2, [0]).section(1)
    check(False, '(b) section(1) of a DLC NCA raises')
except rx.NoSection as e:
    check(isinstance(e, LookupError) and not isinstance(e, StopIteration) and 'ExeFS' in str(e) and 'DLC' in str(e),
          '(b) NoSection: %s' % e)
check(fake_nca(GAME, [1, 0]).section(0)['index'] == 1, '(b) section(0) of the game still found')


def run_main(base_tid, upd_tid):
    ncas = {'base.nsp': fake_nca(base_tid, [0] if base_tid not in (GAME, UPDATE) else [1, 0]),
            'upd.nsp': fake_nca(upd_tid, [0] if upd_tid not in (GAME, UPDATE) else [1, 0])}
    calls = []
    saved = rx.open_package, rx.Nca, dump_folder.extract_exefs, sys.argv
    rx.open_package = lambda p: p
    rx.Nca = lambda p: ncas[p]

    def no_exefs(nca, out):
        calls.append(nca.name)
        raise RuntimeError('made-up extract reached')
    dump_folder.extract_exefs = no_exefs
    sys.argv = ['dump_folder.py', 'base.nsp', 'upd.nsp', 'outdir']
    out = io.StringIO()
    try:
        with contextlib.redirect_stdout(out):
            try:
                rc = dump_folder.main()
            except RuntimeError:
                rc = 'extract'
    finally:
        rx.open_package, rx.Nca, dump_folder.extract_exefs, sys.argv = saved
    return rc, out.getvalue(), calls


# (c)
rc, text, calls = run_main(DLC1, DLC2)
lines = [l for l in text.splitlines() if l.startswith('NOT THE GAME: ')]
check(rc == 3 and len(lines) == 2 and not calls, '(c) two DLCs: code %r, %d lines, ExeFS read %d' % (rc, len(lines), len(calls)))
for l in lines:
    print('     ' + l)
# (d)
rc, text, calls = run_main(GAME, DLC2)
lines = [l for l in text.splitlines() if l.startswith('NOT THE GAME: ')]
check(rc == 3 and len(lines) == 1 and 'update file' in lines[0] and not calls, '(d) game + DLC update: code %r, %d line(s)' % (rc, len(lines)))
# (e)
rc, text, calls = run_main(GAME, UPDATE)
check(rc == 'extract' and 'NOT THE GAME' not in text, '(e) game + update: title check passed (rc %r)' % (rc,))

# (f) install.py's handling of the lines (source check: the module needs the launcher's environment to import)
src = open(os.path.join(REPO, 'scripts', 'install.py'), encoding='utf-8').read()
check("startswith('NOT THE GAME: ')" in src and 'these are not the game files' in src and 'The DLC packages are not needed' in src,
      '(f) install.py: own message and hint for "NOT THE GAME:"')

print('FAILED: %d' % len(FAILS) if FAILS else 'OK: all checks passed')
sys.exit(1 if FAILS else 0)
