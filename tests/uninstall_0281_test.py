"""(fix/uninstall-0281) the launcher's --uninstall removes only what is SSBU Arena's; --play with damaged OpenSmash game data
answers 15; --page ... --opensmash answers 3 busy while something else of SSBU Arena runs. Made-up folders only, in a scratch
folder of their own (default: a new folder in %TEMP%): the release's sources (git archive of this checkout) with a manifest as
the launcher's first install writes it, a made-up build\\ and deps\\, a copy of the built launcher. No game runs, nothing goes on
the network, the player's own files are not touched (SSBU_INSTALL_PATH_FILE=0, SSBU_ARENA_UPDATE=off).

    python tests/uninstall_0281_test.py [path of SSBU Arena.exe] [scratch folder]

Checks:
  (a) a folder of its own: removed whole (the exe a few seconds after, then the folder)
  (b) right in a "Downloads" with the player's files: only SSBU Arena's entries go; the player's files, byte for byte, and the
      folder itself stay (not_arena lists them)
  (c) a build folder elsewhere (build_location.txt) with other things in it: only SSBU Arena's names go, the rest and the folder stay
  (d) every --dry-run says exactly what the real run then removes (the same entries, counts, not_arena, folders_kept), and the
      files that went are exactly those
  (e) an install right in one of the user's own folders (OneDrive pointed at a made-up folder): its entries go, the folder stays
  (f) --play --offline with OpenSmash's linked game data damaged (the relink says "damaged") -> 15 opensmash_data_damaged,
      action opensmash_files, the details
  (g) --page settings --opensmash while a setup, a --play, the launcher or another page is open (their named locks held here)
      -> 3 busy, no window
"""
import ctypes
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(REPO, 'tools', 'launcher', 'arena', 'bin', 'Release', 'net48', 'SSBU Arena.exe')
BASE = sys.argv[2] if len(sys.argv) > 2 else None

fails = 0
log = []


def check(what, ok, extra=''):
    global fails
    line = ('ok    ' if ok else 'FAIL  ') + what + ('' if ok or extra == '' else '  -> %s' % (extra,))
    print(line)
    log.append(line)
    if not ok:
        fails += 1


ENV = dict(os.environ, SSBU_ARENA_UPDATE='off', SSBU_INSTALL_PATH_FILE='0', SSBU_ONLINE_REGION_PROBE='0')
for k in ('SSBU_ONLINE_REGION', 'SSBU_ONLINE_SERVER', 'SSBU_ARENA_TICKET', 'SSBU_ARENA_HANDOFF_TICKET'):
    ENV.pop(k, None)


def run(exe, *args, env=None, timeout=180):
    p = subprocess.run([exe] + list(args), capture_output=True, text=True, env=env or ENV, timeout=timeout)
    lines = []
    for l in p.stdout.splitlines():
        try:
            lines.append(json.loads(l))
        except ValueError:
            lines.append({'raw': l})
    return p.returncode, lines, p.stdout


def last(lines):
    return lines[-1] if lines else {}


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(data if isinstance(data, bytes) else data.encode('utf-8'))


def sha(path):
    with open(path, 'rb') as f:
        return hashlib.sha256(f.read()).hexdigest()


SOURCES = None


def sources():
    """the release's sources as the launcher's first install unpacks them (git archive of HEAD) and their manifest"""
    global SOURCES
    if SOURCES is None:
        z = subprocess.run(['git', '-C', REPO, 'archive', '--format=zip', '--prefix=ssbu-arena/', 'HEAD'], capture_output=True, check=True).stdout
        SOURCES = zipfile.ZipFile(io.BytesIO(z))
    return SOURCES


def make_install(root, exe_name='SSBU-Arena.exe'):
    files = {}
    for e in sources().infolist():
        rel = e.filename.split('/', 1)[1] if '/' in e.filename else ''
        if not rel or rel.endswith('/'):
            continue
        data = sources().read(e)
        write(os.path.join(root, rel.replace('/', os.sep)), data)
        files[rel] = hashlib.sha256(data).hexdigest()
    b = os.path.join(root, 'build')
    write(os.path.join(b, 'update_manifest.json'), json.dumps({'repo': 'ssbuarena/ssbu-arena', 'branch': 'main', 'commit': '0' * 40,
                                                               'zip_top': 'ssbu-arena', 'files': files}))
    write(os.path.join(b, 'work', 'ssbu_native.exe'), 'not a game\n')
    write(os.path.join(b, 'state.json'), '{"game_version": "13.0.5"}\n')
    write(os.path.join(b, 'saves', 'save_0000', 'system.bin'), 'save\n')
    write(os.path.join(b, 'logs', 'installer.log'), 'log\n')
    write(os.path.join(b, 'launcher_update.log'), 'log\n')
    write(os.path.join(root, 'deps', 'python', 'python.exe'), 'not python\n')
    write(os.path.join(root, 'media', 'loading_kirby.png'), 'generated\n')          # made by the setup (.gitignore)
    write(os.path.join(root, 'media', 'sources', 'KirbyInhale.gif'), 'generated\n')
    write(os.path.join(root, 'launcher_update.log'), 'log\n')
    exe = os.path.join(root, exe_name)
    shutil.copy2(EXE, exe)
    return exe


def snapshot(root):
    out = {}
    for d, ds, fs in os.walk(root):
        for f in fs:
            p = os.path.join(d, f)
            out[p] = sha(p)
    return out


def under(p, roots):
    return any(p == r or p.startswith(r + os.sep) for r in roots)


def wait_gone(p, s=15):
    for _ in range(s * 2):
        if not os.path.exists(p):
            return True
        time.sleep(0.5)
    return not os.path.exists(p)


def same_answer(dry, real):
    keys = ('files', 'gb', 'kept', 'not_arena', 'not_arena_count', 'folders_kept', 'install_path_file', 'saves_outside')
    diff = {k: (dry.get(k), real.get(k)) for k in keys if dry.get(k) != real.get(k)}
    if dry.get('remove') != real.get('removed'):
        diff['remove'] = (dry.get('remove'), real.get('removed'))
    if dry.get('remove_entries') != real.get('removed_entries'):
        diff['entries'] = (dry.get('remove_entries'), real.get('removed_entries'))
    return diff


def uninstall_case(name, exe, root, env=None, extra_roots=()):
    """dry run, then the real run: the same answer; the files that went are those of the plan; returns (dry, real, before, after)"""
    roots = [root] + list(extra_roots)
    run(exe, '--os-status', env=env)          # (the launcher makes its config folder once: before the snapshot)
    before = {}
    for r in roots:
        before.update(snapshot(r))
    rc, ls, out = run(exe, '--uninstall', '--dry-run', env=env)
    dry = last(ls)
    check(name + ': --dry-run ok', rc == 0 and dry.get('result') == 'dry_run', out[-600:])
    mid = {}
    for r in roots:
        mid.update(snapshot(r))
    check(name + ': --dry-run removed nothing', set(mid) == set(before), sorted(set(mid) ^ set(before))[:5])
    rc, ls, out = run(exe, '--uninstall', env=env)
    real = last(ls)
    check(name + ': --uninstall ok', rc == 0 and real.get('result') == 'removed', out[-600:])
    wait_gone(exe)
    time.sleep(1)
    after = {}
    for r in roots:
        if os.path.isdir(r):
            after.update(snapshot(r))
    d = same_answer(dry, real)
    check(name + ': (d) the dry run said exactly what the real run did (entries, files, gb, not_arena, folders_kept)', not d, d)
    gone = set(before) - set(after)
    # every file that went is in an entry of the plan, the exe excepted; every file that stayed is not SSBU Arena's
    entries = real.get('removed_entries', [])
    check(name + ': (d) the files that went: all inside the entries said (the exe after the process)',
          all(under(p, entries) or p == exe for p in gone), sorted(p for p in gone if not (under(p, entries) or p == exe))[:5])
    na = real.get('not_arena', [])
    stay = [p for p in after if not under(p, na)]
    check(name + ': (d) the files that stayed: only the not_arena ones', not stay, stay[:5])
    check(name + ': (d) files counted = files gone (the exe apart)', real.get('files') == len([p for p in gone if p != exe]),
          (real.get('files'), len(gone)))
    check(name + ': not_arena files byte for byte', all(after.get(p) == h for p, h in before.items() if under(p, na)))
    return dry, real, before, after


def main():
    if not os.path.isfile(EXE):
        sys.exit('build the launcher first: ' + EXE)
    tmp = os.path.abspath(BASE) if BASE else tempfile.mkdtemp(prefix='uninst81_')
    os.makedirs(tmp, exist_ok=True)
    print('scratch folder:', tmp)
    try:
        # (a) a folder of its own
        a = os.path.join(tmp, 'a', 'SSBU Arena')
        exe = make_install(a)
        dry, real, before, after = uninstall_case('(a) own folder', exe, a)
        check('(a) own folder: not_arena empty, no folder kept', real.get('not_arena') == [] and real.get('folders_kept') == [], real)
        check('(a) own folder: the folder itself removed (after the exe)', wait_gone(a), os.listdir(a) if os.path.isdir(a) else '')
        check('(a) own folder: files removed = every file', set(before) - set(after) == set(before))

        # (b) right in a "Downloads" with the player's files
        b = os.path.join(tmp, 'b', 'Downloads')
        mine = {
            os.path.join(b, 'holiday.jpg'): b'\xff\xd8 photo',
            os.path.join(b, 'tax return 2025.pdf'): b'%PDF made up',
            os.path.join(b, 'config'): b'a file named config',
            os.path.join(b, 'Other Game', 'game.exe'): b'MZ another game',
            os.path.join(b, 'Other Game', 'saves', 'slot1.sav'): b'save',
            os.path.join(b, 'tools', 'my_tool.exe'): b'MZ the player\'s own tool',
            os.path.join(b, 'README.txt'): b'the player\'s readme',
        }
        for p, data in mine.items():
            write(p, data)
        exe = make_install(b, 'SSBU-Arena (1).exe')
        dry, real, before, after = uninstall_case('(b) Downloads', exe, b)
        check('(b) Downloads: the player\'s files all there, byte for byte', all(os.path.isfile(p) and open(p, 'rb').read() == d for p, d in mine.items()))
        na = set(real.get('not_arena', []))
        want = {os.path.join(b, x) for x in ('holiday.jpg', 'tax return 2025.pdf', 'config', 'Other Game', 'README.txt', os.path.join('tools', 'my_tool.exe'))}
        check('(b) Downloads: not_arena = the player\'s entries', na == want and real.get('not_arena_count') == len(want), sorted(na ^ want))
        check('(b) Downloads: folder kept, SSBU Arena\'s entries gone', os.path.isdir(b) and real.get('folders_kept') == [b]
              and not any(os.path.exists(os.path.join(b, x)) for x in ('build', 'deps', 'scripts', 'runtime', 'docs', 'media', 'launcher_update.log', 'README.md', 'Install SSBU.bat'))
              and os.listdir(os.path.join(b, 'tools')) == ['my_tool.exe'], sorted(os.listdir(b)))
        check('(b) Downloads: what is left in it = the player\'s files only', sorted(os.listdir(b)) == sorted(['holiday.jpg', 'tax return 2025.pdf', 'config', 'Other Game', 'tools', 'README.txt']),
              sorted(os.listdir(b)))

        # (c) a build folder elsewhere with other things in it
        c = os.path.join(tmp, 'c', 'SSBU Arena')
        ext = os.path.join(tmp, 'c', 'Games')
        exe = make_install(c)
        shutil.move(os.path.join(c, 'build', 'work'), os.path.join(ext, 'work'))
        for x in ('state.json',):
            shutil.move(os.path.join(c, 'build', x), os.path.join(ext, x))
        shutil.move(os.path.join(c, 'build', 'saves'), os.path.join(ext, 'saves'))
        write(os.path.join(ext, 'logs', 'installer.log'), 'log\n')
        write(os.path.join(ext, 'game.log'), 'log\n')
        write(os.path.join(ext, 'userdata', 'x.bin'), 'x')
        others = {os.path.join(ext, 'Celeste', 'Celeste.exe'): b'MZ', os.path.join(ext, 'notes.txt'): b'notes'}
        for p, data in others.items():
            write(p, data)
        write(os.path.join(c, 'build_location.txt'), ext + '\r\n')
        dry, real, before, after = uninstall_case('(c) build elsewhere', exe, c, extra_roots=[ext])
        check('(c) build elsewhere: remove = install + build folder', real.get('removed') == [c, ext], real.get('removed'))
        check('(c) build elsewhere: its other things kept, byte for byte', all(os.path.isfile(p) and open(p, 'rb').read() == d for p, d in others.items()))
        check('(c) build elsewhere: SSBU Arena\'s names gone, the folder kept', sorted(os.listdir(ext)) == ['Celeste', 'notes.txt'] and real.get('folders_kept') == [ext], sorted(os.listdir(ext)))
        check('(c) build elsewhere: the install folder removed', wait_gone(c))

        # (e) right in one of the user's own folders (OneDrive pointed here for this run): its entries go, the folder stays
        e = os.path.join(tmp, 'e', 'OneDrive')
        exe = make_install(e)
        env = dict(ENV, OneDrive=e)
        dry, real, before, after = uninstall_case('(e) user folder', exe, e, env=env)
        check('(e) user folder: kept itself (empty)', os.path.isdir(e) and real.get('folders_kept') == [e] and real.get('not_arena') == [], real.get('folders_kept'))
        time.sleep(4)
        check('(e) user folder: still there after the exe went', os.path.isdir(e) and os.listdir(e) == [], os.listdir(e) if os.path.isdir(e) else 'GONE')

        # refusals kept: a git checkout, an OpenSmash folder
        g = os.path.join(tmp, 'g', 'checkout')
        exe = make_install(g)
        os.makedirs(os.path.join(g, '.git'))
        rc, ls, out = run(exe, '--uninstall')
        check('refusal kept: a git checkout -> 14, nothing removed', rc == 14 and os.path.isfile(os.path.join(g, 'scripts', 'setup.py')), out[-300:])

        # (f) --play with OpenSmash's linked game data damaged -> 15
        f = os.path.join(tmp, 'f', 'SSBU Arena')
        exe = make_install(f)
        bd = os.path.join(f, 'build')
        os.remove(os.path.join(f, 'deps', 'python', 'python.exe'))
        write(os.path.join(bd, 'python_path.txt'), sys.executable + '\n')
        write(os.path.join(bd, 'state.json'), json.dumps({'game_version': '13.0.5', 'romfs': os.path.join(bd, 'dump_shared', 'romfs')}))
        os.makedirs(os.path.join(bd, 'dump_shared', 'romfs'))           # no data.arcl: SharedData.Problem -> relink
        osd = os.path.join(tmp, 'f', 'OpenSmash Ultimate')
        dmg = {'opensmash': osd, 'game_version': '13.0.5', 'sha256': 'a' * 64, 'expected_sha256': 'b' * 64, 'unverified_blocks': 2,
               'unverified_list': os.path.join(osd, 'dump', 'modules', 'romfs.unverified.txt')}
        # shared_gamedata.py relink answers as when data.arc read whole is not the build's own (its Damaged)
        write(os.path.join(f, 'scripts', 'shared_gamedata.py'),
              'import json, sys\nD = json.loads(%r)\n'
              'if sys.argv[1] == "relink":\n'
              '    print(json.dumps({"ok": False, "why": D["opensmash"] + ": OpenSmash Ultimate\'s game data is damaged: made up for the test", "damaged": D}))\n'
              '    sys.exit(1)\n'
              'sys.exit(2)\n' % json.dumps(dmg))
        rc, ls, out = run(exe, '--play', '--offline')
        r = last(ls)
        check('(f) --play, damaged shared data: 15 opensmash_data_damaged', rc == 15 and r.get('ev') == 'error' and r.get('code') == 15 and r.get('error') == 'opensmash_data_damaged', out[-700:])
        check('(f) --play, damaged: action opensmash_files and the details', r.get('action') == 'opensmash_files' and r.get('sha256') == 'a' * 64
              and r.get('expected_sha256') == 'b' * 64 and r.get('unverified_blocks') == 2 and r.get('game_version') == '13.0.5', r)
        # not damaged (moved or removed): still 55 setup
        write(os.path.join(f, 'scripts', 'shared_gamedata.py'),
              'import json, sys\nprint(json.dumps({"ok": False, "why": "no OpenSmash Ultimate install found (it was moved or removed)"}))\nsys.exit(1)\n')
        rc, ls, out = run(exe, '--play', '--offline')
        check('(f) --play, shared data gone (not damaged): 55 shared_data, action setup', rc == 55 and last(ls).get('action') == 'setup', out[-500:])

        # (g) --page ... --opensmash while something else holds SSBU Arena -> 3 busy, no window
        k32 = ctypes.WinDLL('kernel32', use_last_error=True)
        k32.CreateMutexW.restype = ctypes.c_void_p
        for lock, word in (('Local\\SSBUArena.OsSetup', 'setup is running'), ('Local\\SSBUArena.Play', 'being played'),
                           ('Local\\SSBUArena.Launcher', 'launcher is open'), ('Local\\SSBUArena.Page', 'page of SSBU Arena')):
            h = k32.CreateMutexW(None, True, lock)
            try:
                p = subprocess.Popen([exe, '--page', 'settings', '--opensmash'], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=ENV)
                try:
                    out, _ = p.communicate(timeout=40)
                    rc = p.returncode
                except subprocess.TimeoutExpired:
                    p.kill()      # (only this process: never by name, another tool's SSBU Arena may run)
                    p.communicate()
                    rc, out = None, 'TIMEOUT: a window opened'
                ls = []
                for l in (out or '').splitlines():
                    try:
                        ls.append(json.loads(l))
                    except ValueError:
                        pass
                r = last(ls)
                check('(g) --page while %s held: 3 busy (%s)' % (lock.split('.')[-1], word), rc == 3 and r.get('error') == 'busy' and word in r.get('msg', ''), out[-400:])
            finally:
                k32.CloseHandle(ctypes.c_void_p(h))
    finally:
        if not BASE:
            shutil.rmtree(tmp, ignore_errors=True)
    print('OK' if fails == 0 else '%d FAILED' % fails)
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
