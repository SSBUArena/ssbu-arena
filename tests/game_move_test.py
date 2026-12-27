#!/usr/bin/env python3
"""scripts/game_move.py: an install made from 13.0.2 / 13.0.4 moves to 13.0.5 and the old game stays until the new one is ready.
Made-up folders in a temporary folder; no game file, nothing outside it.   python tests/game_move_test.py"""
import json
import os
import shutil
import struct
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'scripts'))
import find_inputs  # noqa: E402
import game_move as gm  # noqa: E402
import install  # noqa: E402

SIZE = {'13.0.2': 0x39c7a90, '13.0.4': 0x39c7e90, '13.0.5': 0x39c8440}
bad = []


def check(ok, what):
    print('%s %s' % ('ok  ' if ok else 'FAIL', what))
    if not ok:
        bad.append(what)


def put(p, text='x'):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'wb' if isinstance(text, bytes) else 'w') as f:
        f.write(text)


def get(p):
    try:
        with open(p) as f:
            return f.read()
    except OSError:
        return None


def dump(d, version):
    head = bytearray(0x100)
    head[:4] = b'NSO0'
    head[0x18:0x1c] = struct.pack('<I', SIZE[version])
    put(os.path.join(d, 'exefs', 'main'), bytes(head))
    for n in ('rtld', 'sdk', 'subsdk0', 'main.npdm'):
        put(os.path.join(d, 'exefs', n))
    put(os.path.join(d, 'romfs', 'data.arc'), 'arc ' + version)


def old(root, version='13.0.4'):
    b = os.path.join(root, 'build')
    dump(os.path.join(b, 'dump'), version)
    put(os.path.join(b, 'work', gm.EXE), 'old exe')
    put(os.path.join(b, 'work', 'only_old.dll'))
    put(os.path.join(b, 'binaries', version, 'main.elf'), 'old elf')
    put(os.path.join(b, 'config', 'arena.ini'), 'mine')
    put(os.path.join(b, 'userdata', 'save', 'system_data.bin'), 'my save')
    put(os.path.join(b, 'state.json'), json.dumps({'game_version': version, 'dump': {'exefs': os.path.join(b, 'dump', 'exefs'), 'romfs': os.path.join(b, 'dump', 'romfs')}}))
    return b


def new(b):
    n = gm.next_dir(b)
    put(os.path.join(n, 'work', gm.EXE), 'new exe')
    put(os.path.join(n, 'binaries', '13.0.5', 'main.elf'), 'new elf')
    put(os.path.join(n, 'runtime', 'manifest.json'), '{}')
    put(os.path.join(n, 'config', 'arena.ini'), 'not mine')
    put(os.path.join(n, 'state.json'), json.dumps({'game_version': '13.0.5', 'dump': {'romfs': os.path.join(b, 'dump', 'romfs')}, 'tools': {'x': os.path.join(n, 'probe', 'x')}}))


def state(b):
    return json.loads(get(os.path.join(b, 'state.json')))


def is_new(b, what):
    left = sorted(os.listdir(b))
    check(get(os.path.join(b, 'work', gm.EXE)) == 'new exe' and not os.path.exists(os.path.join(b, 'work', 'only_old.dll')), what + ': the new game is in place, whole')
    check(state(b)['game_version'] == '13.0.5' and os.listdir(os.path.join(b, 'binaries')) == ['13.0.5'], what + ': 13.0.5')
    check(get(os.path.join(b, 'userdata', 'save', 'system_data.bin')) == 'my save' and get(os.path.join(b, 'config', 'arena.ini')) == 'mine', what + ': save and settings stay')
    check(not [x for x in left if x in (gm.NEXT, gm.OLD_DIR) or x.startswith('dump.old')], what + ': nothing of the old one left (%s)' % ', '.join(left))
    check(gm.old_install(b) is None and gm.NEXT not in json.dumps(state(b)), what + ': no path of the build beside it left')


def plays(b, what):
    romfs = state(b)['dump']['romfs']
    check(get(os.path.join(b, 'work', gm.EXE)) == 'old exe' and get(os.path.join(b, 'binaries', '13.0.4', 'main.elf')) == 'old elf'
          and state(b)['game_version'] == '13.0.4' and get(os.path.join(romfs, 'data.arc')) == 'arc 13.0.4', what)


def main():
    tmp = tempfile.mkdtemp(prefix='game_move_')
    try:
        quiet = lambda s: None
        b = old(os.path.join(tmp, 'a'))
        check(gm.old_install(b) == '13.0.4', 'a 13.0.4 game is seen')
        gm.dump_aside(b, '13.0.4')
        dump(os.path.join(b, 'dump'), '13.0.5')
        new(b)
        plays(b, 'while the new one is built: the old game is whole and reads its own files')
        gm.ready(b)
        gm.finish(b, quiet)
        is_new(b, 'the move')
        check(get(os.path.join(b, 'dump', 'romfs', 'data.arc')) == 'arc 13.0.5', "the move: the new game's files")

        b = old(os.path.join(tmp, 'b'))
        new(b)
        gm.ready(b)
        f = open(os.path.join(b, 'work', gm.EXE))                # a file in use (Windows: its folder cannot be renamed)
        try:
            if os.name == 'nt':
                try:
                    gm.finish(b, quiet)
                    check(False, 'the game open: refused')
                except OSError:
                    plays(b, 'the game open: nothing changed')
        finally:
            f.close()
        real, n = os.replace, []

        def cut(a, c):
            if a.endswith(os.path.join(gm.NEXT, 'state.json')):
                raise KeyboardInterrupt                          # the PC goes off before the last rename
            real(a, c)
        os.replace = cut
        try:
            gm.finish(b, quiet)
        except KeyboardInterrupt:
            n.append(1)
        finally:
            os.replace = real
        check(n == [1] and gm.half_done(b), 'cut in the middle: seen')
        gm.finish(b, quiet)
        is_new(b, 'cut in the middle, started again')

        # install.py: an update without files stops before anything; the files of 13.0.5 are asked for
        b = old(os.path.join(tmp, 'c'))
        install.set_build(b)
        check(install.work_build() == gm.next_dir(b), 'install.py builds beside the old game')
        check(install.usable_dump(os.path.join(b, 'dump')) is None, "install.py: the old game's files are not used")
        for argv, stop in (([], True), (['--update', 'x.nsp'], False)):
            cx = install.Ctx(install.parse(argv + ['--dry-run', '--no-gui']), install.State(True))
            try:
                install.step_precheck(cx)
            except Exception as e:                               # noqa: BLE001
                check(False, 'precheck: %r' % e)
            hit = any('runs only' in x for x in cx.blockers)
            check(hit == stop, 'install.py %s: %s' % (argv, 'stops with what is needed' if stop else 'goes on'))
        check(not os.path.exists(gm.next_dir(b)) and not os.path.isfile(os.path.join(b, 'install_state.json')), 'and nothing was begun')
        e = install.old_game_stop('13.0.4')
        check('13.0.5' in e.msg and 'v2031616' in e.hint and e.extra == {'installed': '13.0.4', 'needed': '13.0.5'}, 'the message names the update')
        for name, want in (('Game [01006A800016E800][v1966080].nsp', None), ('Game [01006A800016E800][v2031616].nsp', '13.0.5')):
            p = os.path.join(tmp, name)
            put(p)
            it = find_inputs.classify_game_file(p)
            check(it is not None and it['build'] == want and it['supported'] == bool(want), 'find_inputs: %s -> %s' % (name, want))
        it = find_inputs.dump_at(os.path.join(b, 'dump'))
        check(it['build'] == '13.0.4' and not it['complete'], 'find_inputs: a 13.0.4 dump is not taken')
        try:
            install.check_given_update(os.path.join(tmp, 'Game [01006A800016E800][v1966080].nsp'), None, {'updates': [], 'base': []})
            check(False, 'update 13.0.4 chosen: refused')
        except install.Stop as s:
            check('13.0.4' in s.msg and '13.0.5' in s.hint, 'update 13.0.4 chosen: ' + s.msg)
        try:
            install.check_given_update(os.path.join(tmp, 'Smash update 13.0.4.nsp'), None, {'updates': [{'path': os.path.join(tmp, 'Smash update 13.0.4.nsp'), 'kind': 'update', 'build': None, 'version': None}], 'base': []})
            check(False, 'update 13.0.4 by its name: refused')
        except install.Stop as s:
            check('version 13.0.4' in s.msg, 'update 13.0.4 by its name')
        os.environ['SSBU_ARENA_OLD_GAMES'] = '1'
        check(gm.old_install(b) is None and install.work_build() == b, 'SSBU_ARENA_OLD_GAMES=1: as before')
    finally:
        os.environ.pop('SSBU_ARENA_OLD_GAMES', None)
        shutil.rmtree(tmp, ignore_errors=True)
    print('%s' % ('FAILED: %d' % len(bad) if bad else 'all ok'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
