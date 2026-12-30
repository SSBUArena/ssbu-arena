#!/usr/bin/env python3
"""SSBU Arena on Linux and macOS from the command line: the commands SSBU-Arena.exe has for OpenSmash Ultimate's Ranked card on
Windows (docs_for_opensmash/ARENA.md, protocol 2), with the same JSON lines and exit codes.

    arena.py --setup-from-opensmash <OpenSmash folder> [--install-dir <folder>] [--jobs N] [--priority low|idle|normal]
             [--tools <folder>] [--dry-run]      installs, updates or resumes SSBU Arena; uses OpenSmash's own game files (13.0.5)
    arena.py --play --ticket-stdin               plays online, with the pass from OpenSmash's launcher on standard input (online.py)
    arena.py --play --offline                    plays without the lobby
    arena.py --os-status                         what is installed, one line
    arena.py --settings-get | --settings-set     the settings, one line (set: a JSON object on standard input)
    arena.py --action repair-files|repair-code [--full] | prepare-shaders | delete-shaders | make-stages
    arena.py --uninstall [--keep-saves] [--dry-run]
every command: [--status-file <file>] [--no-ui]. After the setup <install folder>/SSBU-Arena takes the same commands.

Only Python's standard library. What differs between the two systems is in host.py. Nothing of OpenSmash is ever written."""
import argparse
import json
import os
import re
import shutil
import signal
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import host                                                                        # noqa: E402
import inst                                                                        # noqa: E402
import online                                                                      # noqa: E402
import settings                                                                    # noqa: E402
import setup_run                                                                   # noqa: E402
import shared_dlc                                                                   # noqa: E402
from proto import COMMANDS, MIN_PROTOCOL, PROTOCOL, Out, Stop                      # noqa: E402

ACTION_NAMES = ('repair-files', 'repair-code', 'prepare-shaders', 'delete-shaders', 'make-stages', 'install-codecs')


class Args(argparse.ArgumentParser):
    def error(self, message):
        raise Stop(2, message)


def parse(argv):
    ap = Args(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter, allow_abbrev=False)
    one = ap.add_mutually_exclusive_group(required=True)
    one.add_argument('--setup-from-opensmash', dest='folder', metavar='FOLDER')
    for c in ('--play', '--os-status', '--settings-get', '--settings-set', '--uninstall'):
        one.add_argument(c, action='store_true')
    one.add_argument('--action', choices=ACTION_NAMES)
    ap.add_argument('--install-dir'), ap.add_argument('--tools', help='a folder with the build tools (kit.json)')
    ap.add_argument('--jobs', type=int, choices=range(1, 65), metavar='1-64')
    ap.add_argument('--priority', choices=('low', 'idle', 'normal'), default='low')
    ap.add_argument('--status-file')
    for c in ('--dry-run', '--offline', '--ticket-stdin', '--allow-original-menu', '--full', '--keep-saves', '--no-ui', '--quiet', '--shortcuts'):
        ap.add_argument(c, action='store_true')
    ap.add_argument('--cleanup', choices=('A', 'none'), default='A')
    return ap.parse_args(argv)


def installed(ready=True):
    it = inst.find()
    if not it or not it.tree or (ready and not it.ready()):
        raise Stop(40, 'SSBU Arena is not installed here yet: --setup-from-opensmash "<OpenSmash Ultimate folder>"')
    return it


def hold(name, busy):
    """the lock of this name until the program ends"""
    k = inst.lock(name)
    if not k.take():
        raise Stop(3, busy)
    return k


def alone(it, setup=True):
    """no setup, no game, no --play: this command has the install to itself"""
    held = []
    if setup:
        held.append(hold('setup', 'Another SSBU Arena setup is running: wait for it, then retry'))
    held.append(hold('play', 'SSBU Arena is being played: close it, then retry'))
    if it and it.game_pids():
        raise Stop(4, "SSBU Arena's game is running: close it, then retry")
    return held


# ------------------------------------------------------------------------------------------------------ status, settings
def os_status(a, out):
    it = inst.find()
    if not it or not it.tree:
        return out.error(40, 'SSBU Arena is not installed here') if not it else status_line(it, out, 40)
    return status_line(it, out, 0)


def status_line(it, out, code):
    out.emit('status', installed=code == 0, ready=code == 0 and it.ready(), version=it.info.get('version'), commit=it.info.get('commit'), install_dir=it.root,
             build_dir=it.build, exe=it.path('SSBU-Arena'), game_version='13.0.5', shared_from=it.mark.get('shared_from'), cleanup='A',
             update_pending=it.link('pending') is not None, protocol=PROTOCOL, min_protocol=MIN_PROTOCOL, commands=COMMANDS,
             online=bool(it.ready() and it.has_online()), shaders=bool(it.ready() and it.shaders_ready()),
             shaders_state=it.shaders_state() if it.ready() else None,
             game_running=bool(it.game_pids()), launcher_open=False, setup_running=inst.lock('setup').held(), play_running=inst.lock('play').held(),
             settings_rev=it.settings.rev())
    return code


def settings_get(a, out):
    it = installed(False)
    out.emit('settings', ok=True, version=it.info.get('version'), install_dir=it.root, rev=it.settings.rev(), game_running=bool(it.game_pids()),
             launcher_open=False, groups=it.settings.groups())
    return 0


def settings_set(a, out):
    it = installed(False)
    try:
        want = json.load(sys.stdin)
        if not isinstance(want, dict):
            raise ValueError
    except (ValueError, RecursionError):
        raise Stop(2, 'standard input is not a JSON object of settings')
    s, playing = it.settings, bool(it.game_pids())
    applied, changed, rejected, applies = [], [], [], None
    for sid, raw in want.items():
        d = settings.BY_ID.get(sid)
        value, why = settings.normalize(d, raw)
        if not why and playing and d.get('applies') == 'next_start' and value != s.get(sid):
            why = 'game_running'
        if why:
            rejected.append({'id': sid, 'why': why})
            continue
        applied.append(sid)
        if value != s.get(sid) or s.unasked(sid):
            s.set(sid, value)
            changed.append(sid)
            applies = 'next_start' if d.get('applies') == 'next_start' else applies or d.get('applies')
    follow = ['make-stages'] if 'stage_bg' in changed and s.get('stage_bg') != 'original' and not it.stages_ready() else []
    out.emit('settings', ok=True, applied=applied, changed=changed, rejected=rejected, applies=applies, follow_up=follow, rev=s.rev())
    return 0


# ----------------------------------------------------------------------------------------------------------------- play
def crash_report(it, out, code, crash, before, log):
    """docs_for_opensmash/ARENA.md 7: what the game wrote about its crash, kept in <build>/crash_reports (the 10 newest)"""
    text = ''
    try:
        with open(crash, 'rb') as f:
            f.seek(before)
            text = f.read().decode('utf-8', 'replace')
    except OSError:
        pass
    home = os.path.expanduser('~')
    clean = lambda s: online.scrub(s.replace(os.path.realpath(home), '~').replace(home, '~'))                   # noqa: E731
    lines = clean(text).splitlines()
    kv = dict(kind='crash' if text else 'exit', send=it.settings.get('crash_reports') == 'true', product='arena', stamp=time.strftime('%Y%m%d-%H%M%S'),
              crash_file=None, log_file=None, exception=next((x for x in lines if x.startswith('===')), None),
              stack='\n'.join([x for x in lines if re.match(r'\s+(f_|\S+\+0x)', x)][:12]) or None, version=it.info.get('version'), commit=it.info.get('commit'),
              windows='%s %s' % (host.TARGET, os.uname().release), exit_code=code)         # (the field's name in the contract: the system)
    if kv['send']:
        folder = os.path.join(it.build, 'crash_reports')
        os.makedirs(folder, exist_ok=True)
        base = os.path.join(folder, kv['stamp'])
        # (a game that died without a word, a signal: the report says that much, for without a crash file OpenSmash sends nothing)
        kv['crash_file'] = base + '-crash.txt'
        inst.write_text(kv['crash_file'], clean(text) or '=== %s  the game ended with exit code %d and wrote no crash report\n%s, SSBU Arena %s %s\n'
                        % (kv['stamp'], code, kv['windows'], kv['version'], kv['commit']))
        try:
            with open(log, 'rb') as f:
                f.seek(max(0, os.path.getsize(log) - (4 << 20)))
                inst.write_text(base + '-game.log', clean(f.read().decode('utf-8', 'replace')))
            kv['log_file'] = base + '-game.log'
        except OSError:
            pass
        for stamp in sorted({n[:15] for n in os.listdir(folder)})[:-10]:
            for end in ('-crash.txt', '-game.log'):
                if os.path.isfile(os.path.join(folder, stamp + end)):
                    os.remove(os.path.join(folder, stamp + end))
    out.emit('crash_report', **kv)


def prepare_shaders(it, out):
    out.progress('shaders', 'Preparing the shaders', 0)
    return it.prepare_shaders(lambda pct, eta, detail: out.progress('shaders', 'Preparing the shaders', pct or 0, eta, detail), out.note)


def play(a, out):
    it = installed()
    held = alone(it, False)                                                         # noqa: F841  (held to the end)
    if inst.lock('setup').held():
        raise Stop(3, 'An SSBU Arena setup is running: wait for it, then retry')
    out.open_log(it.path('logs', 'os_play.log'))
    out.emit('start', op='play', arena=it.info.get('version'), pid=os.getpid())
    if not a.offline and not it.has_online():
        raise Stop(50, 'SSBU Arena on %s has no online play yet: start it with --offline' % ('Linux' if host.LINUX else 'macOS'), action=None)
    out.progress('check', 'Checking the game files')
    bad = it.check_files() or []
    menu = [b for b in bad if b[0].startswith('characters/')]
    if len(bad) > len(menu):
        raise Stop(51, '%d game file(s) missing or changed: repair them' % len(bad), problems=['%s: %s' % (why, p) for p, why in bad[:20]])
    if (menu or it.menu_missing()) and not a.allow_original_menu:
        raise Stop(53, "SSBU Arena's menu files are missing: repair them")
    if setup_run.shared.status(it.dump):
        out.progress('relink', "OpenSmash Ultimate's game files changed: linking them again")
        if not setup_run.can_decrypt():
            setup_run.again_with(setup_run.Tools(it, a.tools))
        try:
            setup_run.link_data(it, it.mark.get('shared_from') or '', out.note)
        except Stop as e:
            raise e if e.code == 15 else Stop(55, "OpenSmash Ultimate's game files cannot be used any more (moved or removed?): %s" % e)
        except OSError as e:
            raise Stop(55, "OpenSmash Ultimate's game files cannot be used any more: %s" % e)
    pipe = online.Pipe(out.note)                                                    # (not before: the link above may start this program again)
    if a.offline:
        os.environ.pop(online.ENV, None)
    else:
        pipe.from_environment()
    if a.ticket_stdin:
        pipe.read()
    if not a.offline:
        if a.ticket_stdin:
            pipe.first.wait(10)
        pipe.current()
    # Kirby of the loading screen, when no setup could make it (no internet then) or it was taken away: made beside what follows, never a reason not to play
    with setup_run.LoadingPicture(it, setup_run.Tools(it, a.tools), out.note, 0, play=True):
        # the launcher has them prepared before it offers Play; another caller, or a driver changed since: now, hidden. Never a reason not to play
        if it.shaders_state() == 'needed':
            try:
                if prepare_shaders(it, out) == 'not_supported':
                    out.info('this graphics card prepares its shaders while playing: nothing to do here')
            except Stop as e:
                out.info('%s. The game makes them while it is played' % e)
        out.progress('launch', 'Starting SSBU Arena')
        it.settings.before_play()
        shared_dlc.before_play(it.settings.path('dlc.txt'), it.mark.get('shared_from'), out.note)       # DLC given to OpenSmash Ultimate
        if not it.make_save(out.note):
            out.info('the save file could not be made before the start: the game makes it now')
        setup_run.menu_language(it, setup_run.Tools(it, a.tools), out.note)
    ui = {} if menu or it.menu_missing() else {'SSBU_COMPETITIVE_UI': '1', 'SSBU_MENU': '1'}
    if not it.shaders_ready():
        ui['SSBU_VK_PREPARE'] = 'background'                                        # no preparation in the game's window: they are made behind the menus
    passes = online.PassFile(os.path.join(it.build, 'cache', 'online_pass.txt'), pipe, out)
    passes.remove()
    if not a.offline:
        out.progress('ticket', 'Getting your online pass')
        online.write_mastery(it, pipe.mastery, out.note)
        where, auto, name = online.server(it.tree, it.settings, out.note)
        out.note('online: ' + name)
    if pipe.avatar:
        online.profile_icon(it, pipe.avatar, setup_run.Tools(it, a.tools), out.note)
    crash, log = it.exe + '_crash.txt', os.path.join(it.build, 'game.log')
    before = os.path.getsize(crash) if os.path.exists(crash) else 0
    t0 = time.time()
    with open(log, 'w', encoding='utf-8', errors='replace') as f:
        def line(s):
            f.write(s + '\n')
            f.flush()
        try:
            if not a.offline:
                ui.update(online.game_env(it, pipe, passes, where, auto))
            code = it.start(it.game_env(True, **ui), line, tied=False, until=None if a.offline else passes.renew,
                            started=lambda pid: out.emit('play', state='game_started', online=not a.offline, pid=pid))
        finally:
            passes.remove()
    if code == 127:
        raise Stop(41, 'the game could not be started (see %s)' % log)
    out.emit('play', state='game_exited', exit_code=code)
    if code != 0 or (os.path.exists(crash) and os.path.getsize(crash) > before):
        crash_report(it, out, code, crash, before, log)
    out.emit('done', ok=True, code=0, result='played', exit_code=code, secs=round(time.time() - t0))
    return 0


# ------------------------------------------------------------------------------------------------------- setup, actions
def setup(a, out):
    why = host.unsupported()
    if why:
        raise Stop(60, why)
    held = alone(None)                                                              # noqa: F841
    out.emit('start', op='setup-from-opensmash', arena=inst.version_of(inst.TREE), pid=os.getpid())
    kv = setup_run.setup(a, out)
    out.emit('done', ok=True, code=0, **kv)
    return 0


def action(a, out):
    it = installed(a.action not in ('repair-files', 'repair-code'))
    held = alone(it)                                                                # noqa: F841
    out.open_log(it.path('logs', 'os_action.log'))
    out.emit('start', op=a.action, arena=it.info.get('version'), pid=os.getpid())
    kv = {}
    if a.action == 'repair-files':
        result, kv = repair_files(a, it, out)
    elif a.action == 'repair-code':
        code = ('work/' + host.GAME_LIB, 'work/' + host.GAME_EXE, 'work/nro_bin')
        bad = [b for b in it.check_files(True) or [] if b[0].startswith(code)]
        if not bad and it.ready() and not a.full:
            result = 'up_to_date'
        else:
            it.mark_bad(bad + [('work/' + host.GAME_LIB, 'made again'), ('work/' + host.GAME_EXE, 'made again')])
            again(a, it, out)
            result = 'repaired'
    elif a.action == 'prepare-shaders':
        result = prepare_shaders(it, out)
        out.progress('finish', 'Preparing the save file')                           # (in seconds now that the shaders are there)
        if not it.make_save(out.note):
            out.info('the save file could not be made now: the game makes it at its first start')
        setup_run.menu_language(it, setup_run.Tools(it, a.tools), out.note)
    elif a.action == 'delete-shaders':
        out.progress('shaders', 'Deleting the prepared shaders')
        shutil.rmtree(it.shader_cache(), ignore_errors=True)
        result = 'deleted'
    elif a.action == 'make-stages':
        result = 'up_to_date'
        if not it.stages_ready():
            out.progress('stages', 'Making the stage backgrounds')
            stages, tools = os.path.join(it.build, 'stages'), setup_run.Tools(it, a.tools)
            if inst.run([tools.python, 'tools/stages/extract_backgrounds.py', '--arc', os.path.join(it.dump, 'romfs', 'data.arc'), '--out', stages],
                        out.note, env=tools.env(), cwd=it.tree) != 0:
                raise Stop(30, 'The stage backgrounds could not be made (see logs/os_action.log)')
            inst.write_text(os.path.join(stages, 'done_v4.txt'), 'ok')
            result = 'made'
    else:
        result = 'up_to_date'                                                       # the opening movie needs nothing here
    out.emit('done', ok=True, code=0, result=result, **kv)
    return 0


def again(a, it, out):
    a.folder, a.install_dir, a.dry_run = it.mark.get('shared_from') or '', None, False
    setup_run.setup(a, out, repair=True)


def repair_files(a, it, out):
    bad = it.check_files(a.full, lambda i, n: out.progress('check', 'Checking the game files', 5 * i / n, None, '%d/%d' % (i, n)) if i % 25 == 0 else None)
    if bad is None and it.ready():
        return 'list_made', {'files': it.write_list()}
    if not bad and it.ready() and not it.menu_missing():
        with setup_run.LoadingPicture(it, setup_run.Tools(it, a.tools), out.note, 0):     # (Kirby is not in the files' list: a missing one is made here)
            pass
        return 'ok', {'files': 0}
    bad = bad or []
    out.info('%d file(s) to repair' % len(bad), problems=['%s: %s' % (why, p) for p, why in bad[:20]])
    out.progress('repair', 'Marking the files to make again', 5)
    it.mark_bad(bad)
    again(a, it, out)
    return 'repaired', {'files': len(bad)}


# ----------------------------------------------------------------------------------------------------------- uninstall
def measure(paths):
    files = size = 0
    for p in paths:
        for d, _dirs, names in os.walk(p) if os.path.isdir(p) and not os.path.islink(p) else [(os.path.dirname(p), [], [os.path.basename(p)])]:
            for n in names:
                files += 1
                size += os.lstat(os.path.join(d, n)).st_size
    return files, round(size / 1e9, 2)


def uninstall(a, out):
    """only the entries SSBU Arena made in its folder; links are removed as links, never followed"""
    it = inst.find()
    if not it:
        raise Stop(40, 'SSBU Arena is not installed here')
    held = alone(it)                                                                # noqa: F841
    out.emit('start', op='uninstall', arena=it.info.get('version'), pid=os.getpid())
    game = it.mark.get('shared_from')
    if game and (inst.inside(game, it.root) or inst.inside(it.root, game)):
        raise Stop(14, "SSBU Arena's folder %s is not removed: OpenSmash Ultimate's folder is in it or around it" % it.root)
    saves, mine = it.settings.saves(), [it.path(n) for n in inst.OWN if os.path.lexists(it.path(n))]
    keep = a.keep_saves and inst.inside(saves, it.root) and os.path.isdir(saves)
    if keep:
        data = [os.path.join(it.data, n) for n in os.listdir(it.data)]
        mine = [p for p in mine if p != it.data] + [p for p in data if os.path.realpath(p) != os.path.realpath(saves)]
    others = [it.path(n) for n in sorted(os.listdir(it.root)) if n not in inst.OWN]
    names = inst.remembered_file()
    try:
        with open(names, encoding='utf-8') as f:
            remembered = inst.inside(f.readline().strip() or '/', it.root)
    except OSError:
        remembered = False
    out.progress('uninstall', 'Measuring what would be removed' if a.dry_run else 'Removing SSBU Arena', 0)
    files, gb = measure(mine)
    kv = dict(files=files, gb=gb, kept=[saves] if keep else [], install_path_file=remembered, saves_outside=None if inst.inside(saves, it.root) else saves,
              not_arena=others[:50], not_arena_count=len(others), folders_kept=[it.root] if keep or others else [])
    if a.dry_run:
        out.emit('done', ok=True, code=0, result='dry_run', remove=[it.root], remove_entries=mine, **kv)
        return 0
    os.chdir('/')
    left = []
    for p in mine:
        try:
            shutil.rmtree(p) if os.path.isdir(p) and not os.path.islink(p) else os.unlink(p)
        except OSError as e:
            left.append('%s: %s' % (p, e.strerror))
    if not keep and not others and not left:
        os.rmdir(it.root)
    if remembered and not left:
        os.unlink(names)
    if host.LINUX:
        host.forget_window(it.root)
    out.emit('done', ok=True, code=0, result='removed', removed=[it.root], removed_entries=mine, left=left, **kv)
    return 0


# ---------------------------------------------------------------------------------------------------------------- main
def main(argv):
    v1 = any(x in ('--setup-from-opensmash', '--os-status') or x.startswith('--setup-from-opensmash=') for x in argv)
    out = Out(1 if v1 else 2)
    try:
        a = parse(argv)
        out.status = a.status_file and os.path.abspath(a.status_file)
        if not a.play:
            os.environ.pop(online.ENV, None)
        inst.CHOSEN = os.path.abspath(a.install_dir) if a.install_dir and a.folder is None else None      # a setup chooses by itself (setup_run)

        def stop(sig, _frame):
            raise KeyboardInterrupt
        for s in (signal.SIGTERM, signal.SIGHUP):
            signal.signal(s, stop)
        return (setup if a.folder is not None else play if a.play else os_status if a.os_status else settings_get if a.settings_get else
                settings_set if a.settings_set else uninstall if a.uninstall else action)(a, out)
    except Stop as e:
        return out.error(e.code, str(e), **e.kv)
    except KeyboardInterrupt:
        out.note('stopped')
        return 130
    except Exception as e:                                                          # noqa: BLE001
        import traceback
        out.note(traceback.format_exc())
        return out.error(70, '%s: %s' % (type(e).__name__, e))
    finally:
        out.close()


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
