#!/usr/bin/env python3
"""The one game version this SSBU Arena is made from (13.0.5), and the move of an install made from an older one (13.0.2,
13.0.4) to it.

The move never touches the game that is there until the new one is ready:
  <build>\\next        the new game is built here (setup.py --build), a stopped build goes on from there
  <build>\\dump        an unpacked old game (17 GB) is set aside as dump.old_13.0.4 when the new one takes its name; the old
                      install's state.json follows it, so the old game still starts
  finish()            when every step of the new build ended well: the old work folder and state.json go to <build>\\old_game,
                      the new ones take their place (renames on the same drive), then the old ones are deleted
Everything else of <build> (saves, config, replays, mods, the graphics cache) stays where it is.

SSBU_ARENA_OLD_GAMES=1: 13.0.2 and 13.0.4 are taken as before (the engine still knows them), nothing here is used.
Only the standard library.
"""
import json
import os
import shutil

WANTED = '13.0.5'
OLD = ('13.0.2', '13.0.4')
UPDATE_NUMBER = 2031616                 # the title version of update 13.0.5, as file names have it: [v2031616]
NEXT, OLD_DIR, READY = 'next', 'old_game', 'ready.txt'
EXE = 'ssbu_native.exe'
SKIP = ('logs', 'probe', 'selftest_userdata', 'selftest_userdata_pad', READY)      # of <next>: not carried over
KEEP = ('sysdata', 'config')                                                      # the install's own one wins


def refused(version):
    """an old game version this SSBU Arena is not made from any more"""
    return version in OLD and os.environ.get('SSBU_ARENA_OLD_GAMES') != '1'


def _state(folder):
    try:
        with open(os.path.join(folder, 'state.json'), encoding='utf-8') as f:
            d = json.load(f)
        return d if isinstance(d, dict) else {}
    except (OSError, ValueError):
        return {}


def installed(build):
    """the game version the install in this build folder was made from, None = not known"""
    return _state(build).get('game_version')


def old_install(build):
    """'13.0.4' when a game that can start is there and was made from a version refused now, else None"""
    v = installed(build)
    return v if refused(v) and os.path.isfile(os.path.join(build, 'work', EXE)) else None


def next_dir(build):
    return os.path.join(build, NEXT)


def _moved(value, src, dst):
    """every path below src in a JSON value, below dst"""
    if isinstance(value, dict):
        return {k: _moved(v, src, dst) for k, v in value.items()}
    if isinstance(value, list):
        return [_moved(v, src, dst) for v in value]
    if isinstance(value, str) and os.path.isabs(value):
        p, s = os.path.normcase(os.path.normpath(value)), os.path.normcase(os.path.normpath(src))
        if p == s or p.startswith(s + os.sep):
            return os.path.normpath(dst) + os.path.normpath(value)[len(os.path.normpath(src)):]
    return value


def _write_state(folder, d):
    p = os.path.join(folder, 'state.json')
    with open(p + '.tmp', 'w', encoding='utf-8') as f:
        json.dump(d, f, indent=1)
    os.replace(p + '.tmp', p)


def _free_name(p):
    n, q = 2, p
    while os.path.lexists(q):
        q, n = '%s_%d' % (p, n), n + 1
    return q


def dump_aside(build, version):
    """<build>\\dump (the unpacked old game) -> dump.old_<version>; the old install reads it there from now on"""
    src = os.path.join(build, 'dump')
    dst = _free_name(os.path.join(build, 'dump.old_' + version))
    os.rename(src, dst)
    try:
        d = _state(build)
        if d:
            _write_state(build, _moved(d, src, dst))
    except OSError:
        os.rename(dst, src)
        raise
    return dst


def ready(build):
    """the new build ended well: finish() may take it"""
    with open(os.path.join(next_dir(build), READY), 'w', encoding='utf-8') as f:
        f.write(WANTED + '\n')


def half_done(build):
    """finish() was cut (the PC went off) after it had begun to move folders: it only has to go on"""
    n = next_dir(build)
    return os.path.isfile(os.path.join(n, READY)) and not os.path.isdir(os.path.join(n, 'work'))


def _is_link(p):
    return os.path.islink(p) or bool(getattr(os.path, 'isjunction', lambda q: False)(p))


def _drop(p, say):
    """delete a folder or file of the old game; a link itself, never what it leads to"""
    try:
        if _is_link(p):
            os.rmdir(p) if os.path.isdir(p) else os.remove(p)
        elif os.path.isdir(p):
            shutil.rmtree(p)
        elif os.path.lexists(p):
            os.remove(p)
    except OSError as e:
        say('   not all of %s could be deleted (%s): it is not needed any more, you can delete it' % (p, e))


def finish(build, say=print):
    """the new game takes the old one's place, then the old one is deleted. Raises OSError (with everything put back) when a
    file is in use; cut in the middle, the next call goes on."""
    nxt, old = next_dir(build), os.path.join(build, OLD_DIR)
    was = installed(build)
    undo = []

    def mv(a, b):
        os.rename(a, b)
        undo.append((a, b))

    def take(src, dst, aside):
        if os.path.lexists(dst):
            mv(dst, _free_name(aside))
        mv(src, dst)
    os.makedirs(old, exist_ok=True)
    try:
        for n in sorted(os.listdir(nxt)):
            src, dst = os.path.join(nxt, n), os.path.join(build, n)
            if n in SKIP or n.startswith('state.json'):
                continue
            if n == 'binaries':
                os.makedirs(dst, exist_ok=True)
                for v in sorted(os.listdir(src)):
                    take(os.path.join(src, v), os.path.join(dst, v), os.path.join(old, 'binaries_' + v))
            elif not (n in KEEP and os.path.lexists(dst)):
                take(src, dst, os.path.join(old, n))
        if os.path.isfile(os.path.join(nxt, 'state.json')):          # last: with it the install is the new one
            if os.path.isfile(os.path.join(build, 'state.json')):
                shutil.copy2(os.path.join(build, 'state.json'), _free_name(os.path.join(old, 'state.json')))
            _write_state(nxt, _moved(_state(nxt), nxt, build))
            os.replace(os.path.join(nxt, 'state.json'), os.path.join(build, 'state.json'))
    except OSError:
        for a, b in reversed(undo):
            try:
                os.rename(b, a)
            except OSError:
                pass
        raise
    say('   the game made from %s takes the place of the old one%s' % (installed(build), ' (%s)' % was if refused(was) else ''))
    _drop(nxt, say)
    _drop(old, say)
    for n in sorted(os.listdir(build)):                              # the unpacked old game set aside by dump_aside
        if n.startswith('dump.old_13.0.'):
            _drop(os.path.join(build, n), say)
    for v in OLD:
        if os.path.isdir(os.path.join(build, 'binaries', v)):
            _drop(os.path.join(build, 'binaries', v), say)
