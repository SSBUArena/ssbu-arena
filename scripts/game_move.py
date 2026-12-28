#!/usr/bin/env python3
"""The one game version this SSBU Arena is made from (13.0.5), and the move of an install made from an older one (13.0.2,
13.0.4) to it.

The move never touches the game that is there until the new one is ready:
  <build>\\next        the new game is built here (setup.py --build), a stopped build goes on from there
  <build>\\dump        an unpacked old game (17 GB) is set aside as dump.old_13.0.4 when the new one takes its name; the old
                      install's state.json follows it, so the old game still starts
  finish()            when every step of the new build ended well: the old work folder and state.json go to <build>\\old_game,
                      the new ones take their place (renames on the same drive), then the old ones are deleted
  <build>\\game_move.json   the names finish() is deleting, until all of them are gone: drop_old() goes on from it at the next
                      start of the installer (the PC went off, a file was in use)
Everything else of <build> (saves, config, replays, mods, the graphics cache) stays where it is.

SSBU_ARENA_OLD_GAMES=1: 13.0.2 and 13.0.4 are taken as before (the engine still knows them), nothing here is used.
Only the standard library.
"""
import json
import os
import re
import shutil

WANTED = '13.0.5'
OLD = ('13.0.2', '13.0.4')
UPDATE_NUMBER = 2031616                 # the title version of update 13.0.5, as file names have it: [v2031616]
NEXT, OLD_DIR, READY = 'next', 'old_game', 'ready.txt'
TO_DELETE = 'game_move.json'
EXE, DLL = 'ssbu_native.exe', 'ssbu_game_r1.dll'
OURS = re.compile(r'(?:next|old_game|dump\.old_13\.0\.[24](?:_\d+)?|binaries[\\/]13\.0\.[24])')      # what drop_old() may delete, never another name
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


def _new_whole(build):
    """the new game is there, in <next> or already (its work folder, its state.json) in <build>"""
    n = next_dir(build)
    work = os.path.join(n if os.path.isdir(os.path.join(n, 'work')) else build, 'work')
    return all(os.path.isfile(os.path.join(work, f)) for f in (EXE, DLL)) and \
        installed(n if os.path.isfile(os.path.join(n, 'state.json')) else build) == WANTED


def half_done(build):
    """the new game was ready and has not taken the old one's place yet: finish() was cut (the PC went off) before, between or after
    its renames, or a file was in use. It only has to go on"""
    return os.path.isfile(os.path.join(next_dir(build), READY)) and _new_whole(build)


def complete(build):
    """the game of WANTED is in this build folder, whole"""
    return installed(build) == WANTED and all(os.path.isfile(os.path.join(build, *f)) for f in
                                              (('work', EXE), ('work', DLL), ('binaries', WANTED, 'main.elf')))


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
        say('   not all of %s could be deleted (%s): the next update or setup tries again' % (p, e))


def _reads(value, folder):
    """a path in this JSON value lies in the folder"""
    if isinstance(value, (dict, list)):
        return any(_reads(v, folder) for v in (value.values() if isinstance(value, dict) else value))
    if not (isinstance(value, str) and os.path.isabs(value)):
        return False
    p, f = os.path.normcase(os.path.normpath(value)), os.path.normcase(os.path.normpath(folder))
    return p == f or p.startswith(f + os.sep)


def drop_old(build, say=print):
    """deletes what finish() named in <build>\\game_move.json: only these exact names of the old game, only when the new game is there
    whole and reads none of them. The list goes when all of it is gone."""
    note = os.path.join(build, TO_DELETE)
    try:
        with open(note, encoding='utf-8') as f:
            names = json.load(f)['delete']
    except (OSError, ValueError, KeyError, TypeError):
        return
    if not complete(build):
        say('   the old game is kept: the new one is not whole')
        return
    left = []
    for n in names if isinstance(names, list) else []:
        p = os.path.join(build, n) if isinstance(n, str) and OURS.fullmatch(n) else None
        if p and os.path.lexists(p):
            if _reads(_state(build), p):
                say('   %s is kept: the game reads it' % p)
            else:
                _drop(p, say)
            if os.path.lexists(p):
                left.append(n)
    if not left:
        os.remove(note)


def finish(build, say=print):
    """the new game takes the old one's place, then the old one is deleted. Raises OSError (with everything put back) when a
    file is in use; cut in the middle, the next call goes on."""
    nxt, old = next_dir(build), os.path.join(build, OLD_DIR)
    was = installed(build)
    undo = []
    if not _new_whole(build):
        raise OSError('%s or %s is missing in the new game' % (EXE, DLL))

    def mv(a, b):
        os.rename(a, b)
        undo.append((a, b))

    def take(src, dst, aside):
        if os.path.lexists(dst):
            mv(dst, _free_name(aside))
        mv(src, dst)
    try:
        # state.json goes last: while it is in <next> there may be folders to move, with it in <build> the install is the new one
        if os.path.isfile(os.path.join(nxt, 'state.json')):
            os.makedirs(old, exist_ok=True)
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
    names = [NEXT, OLD_DIR] + [n for n in sorted(os.listdir(build)) if OURS.fullmatch(n) and n.startswith('dump.old_')] + ['binaries/' + v for v in OLD]
    note = os.path.join(build, TO_DELETE)                            # written whole before the first one goes: a cut deletion is gone on with
    with open(note + '.tmp', 'w', encoding='utf-8') as f:
        json.dump({'delete': names}, f)
    os.replace(note + '.tmp', note)
    drop_old(build, say)
