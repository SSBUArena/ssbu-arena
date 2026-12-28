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
gm.MODULES = 2                          # (98 in a real game)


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


MINE = (('userdata', 'save', 'system_data.bin'), ('saves', 'save_0000', 'system_data.bin'), ('replays', 'a.rec'), ('cache', 'vk', 'shaders_v1.pack'),
        ('dump.old_mine', 'x'), ('next2', 'x'), ('old_games', 'x'))      # the player's, and names near to those of the move


def old(root, version='13.0.4'):
    b = os.path.join(root, 'build')
    dump(os.path.join(b, 'dump'), version)
    put(os.path.join(b, 'work', gm.EXE), 'old exe')
    put(os.path.join(b, 'work', gm.DLL), 'old dll')
    put(os.path.join(b, 'work', 'only_old.dll'))
    put(os.path.join(b, 'work', gm.SCRIPTS, 'lua2cpp_a.dll'), 'old module')
    put(os.path.join(b, 'binaries', version, 'main.elf'), 'old elf')
    put(os.path.join(b, 'config', 'arena.ini'), 'mine')
    for f in MINE:
        put(os.path.join(b, *f), 'my ' + f[-1])
    put(os.path.join(b, 'state.json'), json.dumps({'game_version': version, 'dump': {'exefs': os.path.join(b, 'dump', 'exefs'), 'romfs': os.path.join(b, 'dump', 'romfs')}}))
    return b


def new(b):
    gm.begin(b)
    n = gm.next_dir(b)
    put(os.path.join(n, 'work', gm.EXE), 'new exe')
    for m in ('a', 'b'):
        put(os.path.join(n, 'work', gm.SCRIPTS, 'lua2cpp_%s.dll' % m), 'new module')
    put(os.path.join(n, 'work', gm.DLL), 'new dll')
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
    check(all(get(os.path.join(b, *f)) == 'my ' + f[-1] for f in MINE) and get(os.path.join(b, 'config', 'arena.ini')) == 'mine', what + ': save and settings stay')
    check(not [x for x in left if x in (gm.NEXT, gm.OLD_DIR) or x.startswith(('dump.old_13', gm.TO_DELETE))], what + ': nothing of the old one left (%s)' % ', '.join(left))
    check(gm.old_install(b) is None and not gm._reads(state(b), gm.next_dir(b)), what + ': no path of the build beside it left')


def plays(b, what):
    romfs = state(b)['dump']['romfs']
    check(get(os.path.join(b, 'work', gm.EXE)) == 'old exe' and get(os.path.join(b, 'binaries', '13.0.4', 'main.elf')) == 'old elf'
          and state(b)['game_version'] == '13.0.4' and get(os.path.join(romfs, 'data.arc')) == 'arc 13.0.4', what)


OPS = ((os, 'rename'), (os, 'replace'), (os, 'makedirs'), (os, 'unlink'), (os, 'remove'), (os, 'rmdir'), (shutil, 'copy2'))


class Off(BaseException):
    """the PC goes off"""


def cut_at(k, after, run, only=None):
    """run() with the PC going off at its k-th file operation, before it or just after it; the number of operations it did, and whether it was cut"""
    real, n = [getattr(m, f) for m, f in OPS], [0]

    def wrap(fn, name):
        def f(*a, **kw):
            if only and not only(name, a):
                return fn(*a, **kw)
            n[0] += 1
            if n[0] == k and not after:
                raise Off()
            r = fn(*a, **kw)
            if n[0] == k and after:
                raise Off()
            return r
        return f
    for (m, f), fn in zip(OPS, real):
        setattr(m, f, wrap(fn, f))
    try:
        run()
        return n[0], False
    except Off:
        return n[0], True
    finally:
        for (m, f), fn in zip(OPS, real):
            setattr(m, f, fn)


def started_again(b):
    """what install.py's main does first"""
    if gm.half_done(b):
        gm.finish(b, lambda s: None)
    else:
        gm.drop_old(b, lambda s: None)


def ready_install(root):
    b = old(root)
    gm.dump_aside(b, '13.0.4')
    dump(os.path.join(b, 'dump'), '13.0.5')
    new(b)
    gm.ready(b)
    return b


def cuts(tmp):
    """the PC goes off at every file operation of finish(), and again while the next start goes on with it"""
    global bad
    quiet, all_bad, k, tried, two = lambda s: None, [], 0, 0, 0
    while True:
        k += 1
        going = False
        for after in (False, True):
            b = ready_install(os.path.join(tmp, 'k%d%d' % (k, after)))
            _, cut = cut_at(k, after, lambda: gm.finish(b, quiet))
            if not cut:
                continue
            going, tried = True, tried + 1
            if k % 4 == 0:                                           # a second time off, while it goes on
                two += cut_at(k // 2, after, lambda: started_again(b))[1]
            started_again(b)
            keep, bad = bad, []
            real = globals()['check']
            globals()['check'] = lambda ok, what: None if ok else bad.append(what)
            is_new(b, 'cut at operation %d%s' % (k, ' (after it)' if after else ''))
            globals()['check'] = real
            all_bad, bad = all_bad + bad, keep
            shutil.rmtree(b)
        if not going:
            break
    check(not all_bad and tried > 60 and two > 5, 'the PC goes off at each of the %d file operations of the move, before and after it (%d cuts, %d of them twice): %s'
          % (k - 1, tried, two, all_bad[:4] or 'the new game whole, saves and settings there, nothing of the old one left'))

    # the two moments R named: between the two renames of work; while the old folders are deleted
    b = ready_install(os.path.join(tmp, 'w'))
    _, cut = cut_at(1, True, lambda: gm.finish(b, quiet), lambda n, a: n == 'rename' and a[0] == os.path.join(b, 'work'))
    check(cut and not os.path.exists(os.path.join(b, 'work')) and os.path.isdir(os.path.join(gm.next_dir(b), 'work')) and gm.half_done(b), 'cut between the two renames of work: no game in place, and it is seen')
    install.set_build(b)
    started_again(b)
    is_new(b, 'cut between the two renames of work')
    b = ready_install(os.path.join(tmp, 'd'))
    _, cut = cut_at(1, False, lambda: gm.finish(b, quiet), lambda n, a: n in ('unlink', 'rmdir') and gm.OLD_DIR not in str(a[0]) and not os.path.exists(gm.next_dir(b)) and not os.path.exists(os.path.join(b, gm.OLD_DIR)))
    check(cut and not gm.half_done(b) and os.path.isfile(os.path.join(b, gm.TO_DELETE)) and os.path.isdir(os.path.join(b, 'dump.old_13.0.4')), 'cut while the old unpacked game is deleted: next and its mark are gone, the list is there')
    started_again(b)
    is_new(b, 'cut while the old unpacked game is deleted')

    # a file of the old game in use while it is deleted: the next start tries again
    b = ready_install(os.path.join(tmp, 'u'))
    f = open(os.path.join(b, 'dump.old_13.0.4', 'romfs', 'data.arc'))
    try:
        gm.finish(b, quiet)
        held = os.path.isdir(os.path.join(b, 'dump.old_13.0.4')) if os.name == 'nt' else True
    finally:
        f.close()
    started_again(b)
    check(held, 'a file of the old game in use: its folder stays for now')
    is_new(b, 'a file of the old game in use, started again')

    # what may never be deleted
    b = ready_install(os.path.join(tmp, 'n'))
    started_again(b)
    for n in ('old_game', 'next', 'dump.old_13.0.4', 'saves', 'keep'):
        put(os.path.join(b, n, 'x'), n)
    started_again(b)
    check(all(get(os.path.join(b, n, 'x')) == n for n in ('old_game', 'next', 'dump.old_13.0.4')), 'the same names without the list of a move: not touched')
    put(os.path.join(b, gm.TO_DELETE), json.dumps({'delete': ['saves', '..', '../outside', 'dump', 'dump.old_mine', 'old_game/../saves', 'binaries/13.0.5', 'dump.old_13.0.4/../saves', '', 5]}))
    put(os.path.join(tmp, 'n', 'outside', 'x'), 'x')
    started_again(b)
    check(all(get(os.path.join(b, *f)) == 'my ' + f[-1] for f in MINE) and get(os.path.join(b, 'saves', 'x')) == 'saves' and gm.complete(b)
          and os.path.isdir(os.path.join(b, 'dump')) and get(os.path.join(tmp, 'n', 'outside', 'x')) == 'x', 'a list with other names in it: none of them is deleted')
    put(os.path.join(b, gm.TO_DELETE), json.dumps({'delete': ['old_game', 'next', 'dump.old_13.0.4']}))
    os.rename(os.path.join(b, 'work', gm.DLL), os.path.join(b, 'work', 'away'))
    started_again(b)
    check(all(get(os.path.join(b, n, 'x')) == n for n in ('old_game', 'next', 'dump.old_13.0.4')), 'the new game not whole: nothing is deleted')
    os.rename(os.path.join(b, 'work', 'away'), os.path.join(b, 'work', gm.DLL))
    d = state(b)
    d['dump'] = {'romfs': os.path.join(b, 'dump.old_13.0.4', 'romfs')}
    put(os.path.join(b, 'state.json'), json.dumps(d))
    started_again(b)
    check(os.path.isdir(os.path.join(b, 'dump.old_13.0.4')) and not os.path.exists(os.path.join(b, 'old_game')), 'a folder the game reads: kept')


def players_folders(tmp):
    """R, 28/12: a folder of the player's with a name of the move; the list that cannot be deleted; a script module missing"""
    quiet = lambda s: None
    b = ready_install(os.path.join(tmp, 'p'))
    put(os.path.join(b, 'old_game', 'mine.txt'), 'my notes')
    put(os.path.join(b, 'old_game_2', 'work', gm.EXE), 'my other game')
    _, cut = cut_at(1, True, lambda: gm.finish(b, quiet), lambda n, a: n == 'rename' and a[0] == os.path.join(b, 'work'))
    check(cut and os.path.isfile(os.path.join(b, 'old_game_3', gm.MARK)), "an old_game (and _2) of the player's: ours is old_game_3")
    started_again(b)
    check(get(os.path.join(b, 'old_game', 'mine.txt')) == 'my notes' and get(os.path.join(b, 'old_game_2', 'work', gm.EXE)) == 'my other game' and not os.path.exists(os.path.join(b, 'old_game_3')),
          "... after a cut and a new start the player's two stay as they were, ours is gone")
    shutil.rmtree(os.path.join(b, 'old_game'))
    shutil.rmtree(os.path.join(b, 'old_game_2'))
    is_new(b, "an old_game of the player's")

    b = old(os.path.join(tmp, 'q'))
    put(os.path.join(gm.next_dir(b), 'pictures', 'a.png'), 'mine')
    install.set_build(b)
    for argv in (['--dry-run'], []):
        cx = install.Ctx(install.parse(argv + ['--update', 'x.nsp', '--no-gui']), install.State(True))
        try:
            install.step_precheck(cx)
            said = ' '.join(cx.blockers)
        except install.Stop as e:
            said = e.msg
        check('did not make it' in said and os.listdir(gm.next_dir(b)) == ['pictures'], 'a next of the player\'s %s: stops before anything is built, and says it' % argv)
    try:
        gm.begin(b)
        check(False, "a next of the player's: begin() refuses")
    except OSError:
        plays(b, "a next of the player's: begin() refuses, the old game is whole")

    b = ready_install(os.path.join(tmp, 'r'))
    real, lines = os.remove, []

    def remove(p, *a, **kw):
        if str(p).endswith(gm.TO_DELETE):
            raise PermissionError(13, 'in use', p)
        return real(p, *a, **kw)
    os.remove = remove
    try:
        gm.finish(b, lines.append)
        gm.drop_old(b, lines.append)
    finally:
        os.remove = real
    check(sum('could not be deleted' in x for x in lines) == 2 and os.path.isfile(os.path.join(b, gm.TO_DELETE)), 'game_move.json in use: said, no error')
    started_again(b)
    is_new(b, 'game_move.json in use, started again')

    b = ready_install(os.path.join(tmp, 's'))
    m = os.path.join(gm.next_dir(b), 'work', gm.SCRIPTS, 'lua2cpp_b.dll')
    os.rename(m, m + '.away')
    try:
        gm.finish(b, quiet)
        check(False, 'a script module missing in the new game: refused')
    except OSError:
        check(not gm.half_done(b) and get(os.path.join(b, 'work', gm.EXE)) == 'old exe' and os.path.isdir(os.path.join(b, 'dump.old_13.0.4')), 'a script module missing in the new game: refused, the old one stays')
    os.rename(m + '.away', m)
    gm.finish(b, quiet)
    put(os.path.join(b, gm.TO_DELETE), json.dumps({'delete': ['old_game']}))
    put(os.path.join(b, 'old_game', 'x'), 'x')
    m = os.path.join(b, 'work', gm.SCRIPTS, 'lua2cpp_b.dll')
    os.rename(m, m + '.away')
    gm.drop_old(b, quiet)
    check(os.path.isfile(os.path.join(b, 'old_game', 'x')), 'a script module missing in the installed game: the old one is not deleted')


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

        cuts(tmp)
        players_folders(tmp)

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
