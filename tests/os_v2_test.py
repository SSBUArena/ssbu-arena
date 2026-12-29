"""Test of the hand-off protocol v2's commands without a window (feat/os-protocol-v2), on a made-up install in a temporary
folder: a copy of the built launcher beside an empty scripts\\setup.py and a build\\work\\ssbu_native.exe that is not a game.
No game runs, nothing goes on the network, the player's own files are not touched (SSBU_INSTALL_PATH_FILE=0).

    dotnet build tools/launcher/arena -c Release
    python tests/os_v2_test.py [path of SSBU Arena.exe]

Checks:
- a game older than its launcher (an update that stopped): --os-status update_pending, online --play 57 update_needed.
- --os-status: still "v":1, plus "protocol":2, "min_protocol", "commands", "settings_rev", "launcher_open".
- --settings-get: the schema's groups with the values; only region, ping and crash_reports are shared with OpenSmash.
- --settings-set: the values written where Arena's window writes them (launcher.ini, graphics.ini, controllers.ini
  [general]); graphics.ini keeps every line it did not change byte for byte (gfxSeen: a choice of the game's F1 menu is not
  put back); refused ids with their reason; the same request again changes nothing (same bytes); account.txt is not written;
  bad JSON = 2; a window of Arena open (its named lock) = 3 busy.
- --action delete-shaders: build\\cache\\vk removed, launcher.ini shaders emptied.
- bad arguments: 2 with a "v":2 error line.
- --uninstall --dry-run: nothing removed; --uninstall --keep-saves: the install removed, the saves kept, a folder of
  "OpenSmash" linked into it (a junction) left whole, the exe itself removed a few seconds after; an OpenSmash folder is refused.
  (fix/0281) a git checkout and an install inside an OpenSmash folder are refused; an OpenSmash folder inside the install is kept.
- scripts/arena_release.py protocol_info: protocol and min_protocol from OsProtocol.cs, required.
"""
import ctypes
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(REPO, 'tools', 'launcher', 'arena', 'bin', 'Release', 'net48', 'SSBU Arena.exe')

fails = 0


def check(what, ok, extra=''):
    global fails
    print(('ok    ' if ok else 'FAIL  ') + what + ('' if ok or not extra else '   [' + str(extra)[:400] + ']'))
    fails += 0 if ok else 1


def write(path, text, crlf=True):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(text.replace('\n', '\r\n').encode('ascii') if crlf else text.encode('ascii'))


def read(path):
    with open(path, 'rb') as f:
        return f.read()


ENV = dict(os.environ, SSBU_ARENA_UPDATE='off', SSBU_INSTALL_PATH_FILE='0', SSBU_ONLINE_REGION_PROBE='0')
for k in ('SSBU_ONLINE_REGION', 'SSBU_ONLINE_SERVER', 'SSBU_ARENA_TICKET'):
    ENV.pop(k, None)


def run(exe, *args, stdin=None):
    p = subprocess.run([exe] + list(args), input=stdin, capture_output=True, text=True, env=ENV, timeout=120)
    lines = []
    for l in p.stdout.splitlines():
        try:
            lines.append(json.loads(l))
        except ValueError:
            lines.append({'raw': l})
    return p.returncode, lines, p.stdout


def last(lines):
    return lines[-1] if lines else {}


def make_install(root):
    os.makedirs(root)
    write(os.path.join(root, 'scripts', 'setup.py'), '# made-up install for tests/os_v2_test.py\n')
    exe = os.path.join(root, 'SSBU Arena.exe')
    shutil.copy2(EXE, exe)
    b = os.path.join(root, 'build')
    write(os.path.join(b, 'work', 'ssbu_native.exe'), 'not a game\n')
    write(os.path.join(b, 'state.json'), '{"game_version": "13.0.5"}\n', crlf=False)
    # graphics.ini as the game writes it, with a choice of its F1 menu (stats_overlay = on) and spacing of its own
    write(os.path.join(b, 'config', 'graphics.ini'),
          '; SSBU graphics options\nwindow = windowed\nwidth = 1280\nheight = 720\naspect   =   keep\nvolume = 80\n'
          'stats_overlay = on\nping_overlay = on\nshader_wait = auto\nlatency = 1\n')
    write(os.path.join(b, 'config', 'controllers.ini'),
          '[general]\ndeadzone = 0.10\nouter_zone = 0.98\ntrigger_threshold = 0.33\nrumble = on\nrumble_strength = 1.00\n'
          '[players]\nplayer1 = auto\nplayer2 = auto\n')
    # (0.2.89) a fixed input delay saved by 0.2.88 or older: read as Auto and written back to automatic
    write(os.path.join(b, 'config', 'launcher.ini'), '# written by the launcher\ninput_delay = 4\nping = on\n')
    write(os.path.join(b, 'saves', 'save_0000', 'system.bin'), 'save\n')
    write(os.path.join(b, 'saves', 'replays', 'r1.ssbr'), 'replay\n')
    return exe


def ini(path):
    d = {}
    for l in read(path).decode('ascii').splitlines():
        if '=' in l and not l.lstrip().startswith((';', '#', '[')):
            k, v = l.split('=', 1)
            d[k.strip()] = v.strip()
    return d


def items(get_line):
    return {it['id']: it for g in get_line.get('groups', []) for it in g['items']}


def main():
    if not os.path.isfile(EXE):
        sys.exit('build the launcher first: ' + EXE)
    tmp = tempfile.mkdtemp(prefix='os_v2_')
    try:
        root = os.path.join(tmp, 'SSBU Arena')
        exe = make_install(root)
        cfg = os.path.join(root, 'build', 'config')

        # status
        rc, ls, out = run(exe, '--os-status')
        s = last(ls)
        check('os-status: v1 line with protocol 2', rc == 0 and s.get('v') == 1 and s.get('protocol') == 2 and s.get('min_protocol') == 1, out)
        check('os-status: commands, settings_rev, launcher_open false', 'settings-set' in s.get('commands', []) and len(s.get('settings_rev') or '') == 16
              and s.get('launcher_open') is False and s.get('play_running') is False, out)

        # a game older than the launcher (its update stopped): said by --os-status, refused by an online --play; offline it plays
        check('os-status: update_pending false', s.get('update_pending') is False, out)
        proj, pend = os.path.join(root, 'tools', 'launcher', 'arena', 'ArenaLauncher.csproj'), os.path.join(root, 'build', 'update_pending.txt')
        write(os.path.join(root, 'build', 'work', 'ssbu_native.exe'), 'not a game, SSBU_ONLINE\n')
        for what, path, text, old in (('sources of 0.1.0', proj, '<Version>0.1.0</Version>\n', True), ('sources of 99.0.0', proj, '<Version>99.0.0</Version>\n', False),
                                      ('an update that did not end', pend, 'x\n', True)):
            write(path, text)
            s = last(run(exe, '--os-status')[1])
            rc, ls, out = run(exe, '--play', '--no-ui')
            e = last(ls)
            check('%s: update_pending %s, online --play %s' % (what, old, 'refused: update_needed, action setup' if old else 'goes on to the next check'),
                  s.get('update_pending') is old and ((rc == 57 and e.get('error') == 'update_needed' and e.get('action') == 'setup') if old else rc not in (0, 57)), out)
        rc, ls, out = run(exe, '--play', '--no-ui', '--offline')
        check('an update that did not end: offline --play is not refused for it', rc not in (0, 57), out)
        os.remove(pend)

        # get
        rc, ls, out = run(exe, '--settings-get')
        g = last(ls)
        it = items(g)
        check('settings-get: v2 line, ok, groups', rc == 0 and g.get('v') == 2 and g.get('ev') == 'settings' and g.get('ok') is True and len(g.get('groups', [])) == 8, out[:300])
        check('settings-get: values from the files (volume 80, fps on, deadzone 10)', it.get('volume', {}).get('value') == 80 and it.get('fps', {}).get('value') is True and it.get('rooms_relay', {}).get('value') is True and it['rooms_relay'].get('asked') is False
              and it.get('deadzone', {}).get('value') == 10, {k: it.get(k, {}).get('value') for k in ('volume', 'fps', 'deadzone')})
        check('settings-get: shared with OpenSmash = region, ping, crash_reports', sorted(k for k, v in it.items() if v.get('shared_with_opensmash')) == ['crash_reports', 'ping', 'region'])
        check('settings-get: (0.2.89) a saved input_delay = 4 is auto, the only choice', it.get('input_delay', {}).get('value') == 'auto'
              and [c[0] for c in it.get('input_delay', {}).get('choices', [])] == ['auto'], it.get('input_delay'))
        check('launcher.ini: (0.2.89) input_delay = 4 written back to automatic', ini(os.path.join(cfg, 'launcher.ini')).get('input_delay') == 'automatic',
              read(os.path.join(cfg, 'launcher.ini')))
        check('graphics.ini: no rooms_direct before the player answered', 'rooms_direct' not in ini(os.path.join(cfg, 'graphics.ini')))
        rev0 = g.get('rev')
        gfx0 = read(os.path.join(cfg, 'graphics.ini'))

        # set
        req = {'input_delay': 3, 'volume': 55, 'ping': False, 'rooms_relay': True, 'deadzone': 15, 'bogus': 1, 'fps': 'maybe', 'saves_folder': 'C:\\x'}
        rc, ls, out = run(exe, '--settings-set', stdin=json.dumps(req))
        r = last(ls)
        check('settings-set: ok, changed', rc == 0 and r.get('ok') is True and sorted(r.get('changed', [])) == ['deadzone', 'ping', 'rooms_relay', 'volume'], out)
        rej = {x['id']: x['why'] for x in r.get('rejected', [])}
        check('settings-set: refused with a reason (0.2.89: a fixed input delay too)', rej == {'input_delay': 'not_a_choice', 'bogus': 'unknown', 'fps': 'not_a_bool', 'saves_folder': 'read_only'}, rej)
        check('settings-set: applies next_start, rev changed', r.get('applies') == 'next_start' and r.get('rev') and r.get('rev') != rev0, out)
        L = ini(os.path.join(cfg, 'launcher.ini'))
        G = ini(os.path.join(cfg, 'graphics.ini'))
        P = ini(os.path.join(cfg, 'controllers.ini'))
        check('launcher.ini: input_delay = automatic, ping = off', L.get('input_delay') == 'automatic' and L.get('ping') == 'off', L)
        check('graphics.ini: volume = 55, ping_overlay = off', G.get('volume') == '55' and G.get('ping_overlay') == 'off', G)
        check('graphics.ini: always use the relay, the first answer: rooms_direct = off', G.get('rooms_direct') == 'off', G)
        check('controllers.ini: deadzone = 0.15', P.get('deadzone') == '0.15', P)
        gl0 = gfx0.decode().splitlines()
        gl1 = read(os.path.join(cfg, 'graphics.ini')).decode().splitlines()
        kept = [l for l in gl0 if not l.startswith(('volume', 'ping_overlay', 'rooms_direct', 'latency'))]
        check('graphics.ini: every other line byte for byte (F1 menu choice stats_overlay = on kept)', all(l in gl1 for l in kept) and 'stats_overlay = on' in gl1,
              [l for l in kept if l not in gl1])
        check('account.txt not written', not os.path.exists(os.path.join(cfg, 'account.txt')))
        snap = {n: read(os.path.join(cfg, n)) for n in ('launcher.ini', 'graphics.ini', 'controllers.ini')}
        rc, ls, out = run(exe, '--settings-get')
        it = items(last(ls))
        check('settings-get again shows the new values', it['input_delay']['value'] == 'auto' and it['volume']['value'] == 55 and it['ping']['value'] is False
              and it['deadzone']['value'] == 15 and it['rooms_relay']['value'] is True and it['rooms_relay']['asked'] is True, {k: it[k]['value'] for k in ('input_delay', 'volume', 'ping', 'deadzone')})
        rc, ls, out = run(exe, '--settings-set', stdin=json.dumps({'input_delay': 'auto', 'volume': 55}))
        r = last(ls)
        check('the same request again: nothing changed, same bytes', rc == 0 and r.get('changed') == [] and sorted(r.get('applied')) == ['input_delay', 'volume']
              and all(read(os.path.join(cfg, n)) == b for n, b in snap.items()), out)
        rc, ls, out = run(exe, '--settings-set', stdin='{"volume": ')
        check('bad JSON: 2, v2 error', rc == 2 and last(ls).get('v') == 2 and last(ls).get('error') == 'bad_arguments', out)
        rc, ls, out = run(exe, '--settings-set', stdin='{"deadzone": 99}')
        check('out of range refused', rc == 0 and last(ls).get('rejected') == [{'id': 'deadzone', 'why': 'out_of_range'}], out)
        # a window of Arena open (a page for OpenSmash: its named lock)
        k32 = ctypes.WinDLL('kernel32', use_last_error=True)
        k32.CreateMutexW.restype = ctypes.c_void_p
        h = k32.CreateMutexW(None, False, 'Local\\SSBUArena.Page')
        try:
            rc, ls, out = run(exe, '--settings-set', stdin='{"volume": 60}')
            check('window open: 3 busy, nothing written', rc == 3 and last(ls).get('error') == 'busy' and read(os.path.join(cfg, 'graphics.ini')) == snap['graphics.ini'], out)
            rc, ls, out = run(exe, '--os-status')
            check('os-status: launcher_open true while a page is open', last(ls).get('launcher_open') is True, out)
        finally:
            k32.CloseHandle(ctypes.c_void_p(h))

        # actions
        write(os.path.join(root, 'build', 'cache', 'vk', 'pipeline.bin'), 'x')
        rc, ls, out = run(exe, '--action', 'delete-shaders')
        check('delete-shaders: done deleted', rc == 0 and last(ls).get('result') == 'deleted' and ls[0].get('ev') == 'start'
              and not os.path.exists(os.path.join(root, 'build', 'cache', 'vk')), out)
        check('delete-shaders: launcher.ini shaders emptied', ini(os.path.join(cfg, 'launcher.ini')).get('shaders') == '', ini(os.path.join(cfg, 'launcher.ini')).get('shaders'))
        rc, ls, out = run(exe, '--action', 'format-c')
        check('unknown action: 2, v2 error line', rc == 2 and last(ls).get('v') == 2 and last(ls).get('code') == 2, out)
        rc, ls, out = run(exe, '--play', '--keep-saves')
        check('--play --keep-saves: 2', rc == 2 and last(ls).get('ev') == 'error', out)

        # uninstall: a folder of "OpenSmash" linked into the install, a real OpenSmash folder refused
        osd = os.path.join(tmp, 'OpenSmash Ultimate')
        write(os.path.join(osd, 'tools', 'install_windowsmash.ps1'), '# fake\n')
        write(os.path.join(osd, 'dump', 'modules', 'm.txt'), 'module\n')
        write(os.path.join(osd, 'dump', 'romfs', 'data.arc'), 'arc\n')
        link = os.path.join(root, 'build', 'dump_shared')
        subprocess.run(['cmd', '/d', '/c', 'mklink', '/J', link, os.path.join(osd, 'dump')], capture_output=True)
        check('(set-up) junction into the OpenSmash folder', os.path.isfile(os.path.join(link, 'romfs', 'data.arc')))
        rc, ls, out = run(exe, '--uninstall', '--dry-run')
        r = last(ls)
        check('uninstall --dry-run: nothing removed', rc == 0 and r.get('result') == 'dry_run' and os.path.isfile(exe) and os.path.isdir(os.path.join(cfg)), out)
        check('uninstall --dry-run: the install folder listed, files counted', r.get('remove') == [root] and r.get('files', 0) >= 8, out)
        os_exe = os.path.join(osd, 'SSBU Arena.exe')
        write(os.path.join(osd, 'scripts', 'setup.py'), '#\n')
        shutil.copy2(EXE, os_exe)
        write(os.path.join(osd, 'build', 'work', 'ssbu_native.exe'), 'x')
        rc, ls, out = run(os_exe, '--uninstall', '--dry-run')
        check('uninstall of an OpenSmash folder: refused (install_dir_invalid)', rc != 0 and last(ls).get('ev') == 'error' and 'OpenSmash' in last(ls).get('msg', ''), out)
        shutil.rmtree(os.path.join(osd, 'scripts')); shutil.rmtree(os.path.join(osd, 'build')); os.remove(os_exe)
        # (fix/0281) a git checkout refused; an install inside an OpenSmash folder refused (no link to it); an OpenSmash folder
        # found inside the install kept whole
        git_root = os.path.join(tmp, 'checkout')
        git_exe = make_install(git_root)
        os.makedirs(os.path.join(git_root, '.git'))
        rc, ls, out = run(git_exe, '--uninstall')
        check('uninstall of a git checkout: refused, nothing removed', rc == 14 and 'git checkout' in last(ls).get('msg', '')
              and os.path.isfile(os.path.join(git_root, 'scripts', 'setup.py')) and os.path.isfile(git_exe), out)
        in_os = os.path.join(osd, 'SSBU Arena')
        in_os_exe = make_install(in_os)
        rc, ls, out = run(in_os_exe, '--uninstall')
        check('uninstall of an install inside an OpenSmash folder: refused', rc == 14 and 'inside an OpenSmash' in last(ls).get('msg', '')
              and os.path.isfile(os.path.join(in_os, 'scripts', 'setup.py')), out)
        shutil.rmtree(in_os)
        # (fix/uninstall-0281: inside build\, one of SSBU Arena's own folders; a folder of another name at the top is not SSBU Arena's
        # and stays whole anyway: tests/uninstall_0281_test.py)
        nested = os.path.join(root, 'build', 'stuff', 'OpenSmash copy')
        write(os.path.join(nested, 'tools', 'install_windowsmash.ps1'), '# fake\n')
        write(os.path.join(nested, 'dump', 'modules', 'm.txt'), 'module\n')
        rc, ls, out = run(exe, '--uninstall', '--keep-saves')
        check('uninstall: an OpenSmash folder inside the install kept whole and said', os.path.isfile(os.path.join(nested, 'dump', 'modules', 'm.txt'))
              and any('OpenSmash Ultimate install: kept' in x for x in last(ls).get('left', [])), out)
        r = last(ls)
        saves = os.path.join(root, 'build', 'saves')
        check('uninstall --keep-saves: removed', rc == 0 and r.get('result') == 'removed' and r.get('kept') == [saves], out)
        check('uninstall: the saves and replays kept', os.path.isfile(os.path.join(saves, 'save_0000', 'system.bin')) and os.path.isfile(os.path.join(saves, 'replays', 'r1.ssbr')))
        check('uninstall: the rest removed', not os.path.exists(os.path.join(root, 'scripts')) and not os.path.exists(os.path.join(root, 'build', 'work'))
              and not os.path.exists(cfg) and not os.path.lexists(link))
        check('uninstall: OpenSmash\'s files whole (the junction removed as a link)', os.path.isfile(os.path.join(osd, 'dump', 'romfs', 'data.arc'))
              and os.path.isfile(os.path.join(osd, 'dump', 'modules', 'm.txt')) and os.path.isfile(os.path.join(osd, 'tools', 'install_windowsmash.ps1')))
        for _ in range(20):
            if not os.path.exists(exe):
                break
            time.sleep(0.5)
        check('uninstall: the exe itself removed after it ended', not os.path.exists(exe))

        # arena_release.py
        sys.path.insert(0, os.path.join(REPO, 'scripts'))
        import arena_release
        pi = arena_release.protocol_info(True)
        check('arena_release.protocol_info', pi == {'protocol': 2, 'min_protocol': 1, 'required': True}, pi)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print('OK' if fails == 0 else '%d FAILED' % fails)
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
