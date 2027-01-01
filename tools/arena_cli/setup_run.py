"""--setup-from-opensmash of tools/arena_cli: SSBU Arena installed, updated, resumed or repaired from an OpenSmash Ultimate install.

A new version is made beside the one played (inst.py says the folders); the link `current` moves to it only when it is built
and its shaders are prepared. A setup that stops anywhere leaves the old version as it was, and the next one goes on."""
import os
import re
import shlex
import shutil
import sys
import tempfile
import threading
import time

import host
import inst
import ready
import save
from proto import Stop

sys.path.insert(0, os.path.join(inst.TREE, 'scripts'))
import shared_gamedata as shared                                                    # noqa: E402

GB = 1000 ** 3
NEED_NEW, NEED_UPDATE, NEED_AGAIN = 9, 6, 3                                         # free space wanted (docs_for_opensmash/ARENA.md 4)
# (step, title, about how many seconds): scripts/setup.py's steps, then ours; only for the bar and the time left
STEPS = [('deps', 'Check the tools', 3), ('stage', 'Copy the sources', 1), ('convert', 'Convert the game code', 2), ('modules', 'Extract the script modules', 3),
         ('tables', 'Read the game code tables', 2), ('lift', 'Translate the game code', 31), ('sdk', 'Translate the system library', 2),
         ('compile', 'Compile the game', 130), ('nro', 'Compile the script modules', 60), ('link', 'Link the game', 5),
         ('rollback', 'Rollback', 0), ('check', 'Self-tests', 6),
         ('menu', 'SSBU Arena menu', 15), ('verify', "Check OpenSmash Ultimate's game data", 5),
         ('files', 'Record the files (for Check and repair)', 5)]


# ---------------------------------------------------------------------------------------------------------- where it goes
def bad_folder(d, opensmash):
    """why SSBU Arena cannot be installed in d, or None"""
    home = os.path.expanduser('~')
    if os.path.realpath(d) == os.path.realpath(home) or os.path.ismount(d):
        return 'choose a folder of its own'
    if inst.inside(d, opensmash):
        return "it is inside OpenSmash Ultimate's folder"
    if inst.inside(opensmash, d):
        return "OpenSmash Ultimate's folder is inside it"
    for t in {tempfile.gettempdir(), '/tmp', '/var/tmp', '/private/tmp'}:
        if inst.inside(d, t):
            return 'it is a temporary folder'
    if os.path.isdir(d) and not inst.is_install(d) and any(n != '.DS_Store' for n in os.listdir(d)):
        return 'it is not empty and is not an SSBU Arena install'
    p = d
    while not os.path.isdir(p):
        if os.path.lexists(p):
            return '%s is not a folder' % p
        p = os.path.dirname(p)
    if not os.access(p, os.W_OK | os.X_OK):
        return '%s cannot be written' % p
    return None


def choose_folder(opensmash, wanted):
    """-> (folder, why this one)"""
    have = inst.find()
    if inst.own_install():
        return have.root, 'this install'
    if wanted:
        d = os.path.abspath(os.path.expanduser(wanted))
        why = bad_folder(d, opensmash)
        if why:
            raise Stop(14, 'SSBU Arena cannot be installed in %s: %s. Choose another folder (--install-dir)' % (d, why))
        return d, '--install-dir'
    if have:
        return have.root, 'the install on this computer'
    beside, docs = os.path.join(os.path.dirname(opensmash), 'SSBU Arena'), os.path.join(host.documents(), 'SSBU Arena')
    for d, why in ((beside, 'beside OpenSmash Ultimate'), (docs, 'in Documents: beside OpenSmash Ultimate it cannot be used')):
        if not bad_folder(d, opensmash):
            return d, why
    raise Stop(14, 'SSBU Arena cannot be installed in %s: %s. Choose another folder (--install-dir)' % (beside, bad_folder(beside, opensmash)))


def free_bytes(d):
    while not os.path.isdir(d):
        d = os.path.dirname(d)
    s = os.statvfs(d)
    return s.f_bavail * s.f_frsize


def want_space(root, need):
    free = free_bytes(root)
    if free < need * GB:
        drive = root
        while not os.path.ismount(drive):
            drive = os.path.dirname(drive)
        raise Stop(13, 'Not enough free space on %s: %.1f GB free, %g GB needed' % (drive, free / GB, need), need_gb=need, free_gb=round(free / GB, 1), drive=drive)


# ----------------------------------------------------------------------------------------------------- OpenSmash's game data
def damaged(e):
    kv = {k: v for k, v in (getattr(e, 'details', None) or {}).items() if k not in ('code', 'msg', 'action')}
    return Stop(15, str(e), hint=e.hint, **kv)


def can_decrypt():
    """OpenSmash's "Save disk space" keeps the game data encrypted: reading it needs the package pycryptodome, which this Python has"""
    try:
        from Crypto.Cipher import AES                                               # noqa: F401
        return True
    except ImportError:
        return False


def again_with(tools):
    """this program started again (the same process) with the Python of the build tools, which has the packages"""
    if os.environ.get('SSBU_ARENA_CLI_AGAIN'):
        raise Stop(21, "SSBU Arena's private Python (%s) has not the packages the build needs" % tools.python)
    env = dict(os.environ, SSBU_ARENA_CLI_AGAIN='1')
    if tools.dirs('pythonpath'):
        env['PYTHONPATH'] = os.pathsep.join(tools.dirs('pythonpath'))
    sys.stdout.flush()
    try:
        os.execve(tools.python, [tools.python, '-B', os.path.join(inst.HERE, 'arena.py')] + sys.argv[1:], env)
    except OSError as e:
        raise Stop(21, "SSBU Arena's private Python could not be started: %s" % e)


def look_opensmash(folder):
    """an OpenSmash install with the game's update 13.0.5, as far as its folders say"""
    if not os.path.isdir(folder) or not shared.is_opensmash(folder):
        raise Stop(10, '%s is not an OpenSmash Ultimate install, or its game files are not set up yet' % folder)
    main = os.path.join(folder, 'dump', 'exefs', 'main')
    if os.path.isfile(main):
        try:
            version = shared.GAME_BUILDS.get(shared.nso_text_size(main))
        except Exception:                                                           # noqa: BLE001  (not a program of the game: check() says it)
            version = '13.0.5'
        if version != '13.0.5':
            raise Stop(12, 'SSBU Arena needs the game with the update 13.0.5; the one in OpenSmash Ultimate is %s' % (version or 'another one'))


def check_opensmash(folder):
    """its game data can be shared: -> what shared_gamedata.check says"""
    try:
        return shared.check(folder)
    except shared.Damaged as e:
        raise damaged(e)
    except shared.NotUsable as e:
        raise Stop(11, "OpenSmash Ultimate's game data cannot be shared: %s" % e)


def link_data(it, folder, note):
    """data/dump_shared made for this OpenSmash folder, when it is not there or something changed; whether it was made"""
    rec = inst.read_json(os.path.join(it.dump, 'shared_from.json'))
    if rec and rec.get('root') == os.path.abspath(folder) and not shared.status(it.dump):
        return False
    os.makedirs(it.data, exist_ok=True)
    try:
        shared.make(folder, it.dump, say=note)
        shared.mark_late(it.dump)
    except shared.Damaged as e:
        raise damaged(e)
    except (shared.NotUsable, OSError) as e:
        raise Stop(11, "OpenSmash Ultimate's game data cannot be shared: %s" % e)
    return True


def unread(it):
    """the whole of data.arc has not been read and checked once yet"""
    return not inst.read_json(os.path.join(it.dump, 'shared_from.json')).get('sha256')


class Verify(threading.Thread):
    """every byte of data.arc read once, beside the build (shared_gamedata.verify_late)"""
    def __init__(self, it):
        super().__init__(daemon=True)
        self.it, self.why = it, None

    def run(self):
        try:
            shared.verify_late(self.it.dump)
        except Exception as e:                                                      # noqa: BLE001  (said by the setup)
            self.why = e


# ------------------------------------------------------------------------------------------------------------- the tools
class Tools:
    """the build's programs: a tools folder with kit.json (its paths may be relative to it), else this system's own and
    <install>/deps, filled by scripts/linux/install_deps.sh --no-system or scripts/macos/install_mac.sh.
    With SSBU Arena's program in the download (ready.py) and no --tools: the Python that runs this and the few packages it lacks"""
    def __init__(self, it, folder):
        self.it, self.kit, self.folder, self.ready, self.llvm = it, {}, None, None, None
        given = folder or os.environ.get('SSBU_ARENA_TOOLS')
        if not given:
            self.ready = ready.folder()
        if self.ready:
            self.python, self.folder_py = sys.executable, it.path('deps', 'python')
            return
        for d in (given, it.mark.get('tools'), it.path('deps', 'kit')):
            if d and os.path.isfile(os.path.join(d, 'kit.json')):
                self.folder, self.kit = os.path.abspath(d), inst.read_json(os.path.join(d, 'kit.json'))
                break
        if folder and not self.folder:
            raise Stop(21, 'no kit.json in the tools folder %s' % folder)
        self.python = self.at('python') or it.path('deps', 'venv', 'bin', 'python')

    def at(self, key):
        v = self.kit.get(key)
        return os.path.join(self.folder, v) if v else None

    def dirs(self, key):
        if self.ready:
            return [self.folder_py] if key == 'pythonpath' else []
        return [os.path.join(self.folder, p) for p in self.kit.get(key) or []]

    def env(self):
        env = {k: v for k, v in os.environ.items() if not k.startswith(('SSBU_', 'RECOMP_', 'OPENSMASH_', 'PYTHON', 'LLVM'))}
        env.update(PYTHONDONTWRITEBYTECODE='1', PYTHONUNBUFFERED='1')
        for var, key in (('PATH', 'path'), ('PKG_CONFIG_PATH', 'pkg_config_path'), ('LIBRARY_PATH', 'library_path'), ('PYTHONPATH', 'pythonpath')):
            d = self.dirs(key) + ([os.path.dirname(self.python)] if var == 'PATH' else [])
            if d:
                env[var] = os.pathsep.join(d + [env[var]] if env.get(var) else d)
        return env

    def fetch(self, tree, note):
        """(without a kit) the private parts, once; they are kept over the versions"""
        if self.ready:
            return ready.packages(self.python, self.env(), self.folder_py, note)
        link = os.path.join(tree, 'deps')
        if not os.path.lexists(link):
            os.makedirs(self.it.path('deps'), exist_ok=True)
            os.symlink(os.path.relpath(self.it.path('deps'), tree), link)
        if self.kit or os.path.isfile(self.it.path('deps', 'ready.txt')):
            return
        if inst.run(host.fetch_deps(tree), note, env=dict(self.env(), PYTHON=sys.executable), cwd=tree) != 0:
            raise Stop(21, "SSBU Arena's private build tools could not be prepared (see logs/os_setup.log)")
        inst.write_text(self.it.path('deps', 'ready.txt'), 'ok\n')

    def options(self, tree):
        if self.ready:
            return ['--runtime', os.path.join(tree, ready.FOLDER)] + (['--llvm', self.llvm] if self.llvm else [])
        out = []
        for opt in ('llvm', 'llvm19', 'vulkan_headers', 'suyu', 'imgui'):
            if self.at(opt):
                out += ['--' + opt.replace('_', '-'), self.at(opt)]
        return out


# ------------------------------------------------------------------------------------------------------------- the build
class Bar:
    """the percent and the time left over the steps of a run (STEPS: the seconds each takes on a 4-core computer)"""
    def __init__(self, out, first=5.0):
        self.out, self.first, self.names = out, first, [s[0] for s in STEPS]
        self.todo = set(self.names)
        self.begin('deps')

    def begin(self, name):
        self.step, self.t0 = name, time.time()

    def skip(self, *names):
        self.todo -= set(names)

    def show(self, part=0.0, eta=None, detail=None, phase=None):
        i = self.names.index(self.step)
        total = sum(s[2] for s in STEPS if s[0] in self.todo) or 1
        before, here = sum(s[2] for s in STEPS[:i] if s[0] in self.todo), STEPS[i][2]
        after = sum(s[2] for s in STEPS[i + 1:] if s[0] in self.todo)
        left = (eta if eta is not None else here * (1 - part)) + after
        phase = phase or ('build' if i < self.names.index('menu') else 'finish')
        self.out.progress(phase, STEPS[i][1], self.first + (99 - self.first) * (before + here * part) / total, int(left), detail, self.step)


LOGS = {'compile': 'compile.log', 'nro': 'nro.log'}


def progress_of(log):
    """the last '  120/1162   35s elapsed' of a compile log -> (120, 1162)"""
    try:
        with open(log, 'rb') as f:
            f.seek(max(0, os.path.getsize(log) - 4096))
            n = re.findall(rb'^\s+(\d+)/(\d+)\s+\d+s elapsed', f.read(), re.M)
        return (int(n[-1][0]), int(n[-1][1])) if n else (0, 0)
    except OSError:
        return 0, 0


class LoadingPicture(threading.Thread):
    """build/work/loading_kirby.png, Kirby on the loading screen (runtime/loading_anim.c): made on this computer from Ultimate Frame Data's
    GIF (tools/ui/loading_inhale.py), never in the repository or the download. It goes on beside the build and is never waited for longer
    than LIMIT seconds from its start; without it the loading screen has only the bar and the text, and the next Play, repair or update tries
    again. It is not in the files' list, so a missing one is no fault of the install. (16 s on a fast computer: 30 could be too few on a slow one,
    and it would never be there. Without internet the script ends by itself, after 10 s at most for each address)
    play: before a Play the site has ANSWER seconds to answer, and a day it was not made is not tried again by Play"""
    NAME, LIMIT, ANSWER = 'loading_kirby.png', 90, 5

    def __init__(self, it, tools, note, nice, play=False):
        super().__init__(daemon=True)
        self.it, self.tools, self.note, self.nice, self.play = it, tools, note, nice, play
        self.tried, self.asked = os.path.join(it.build, 'cache', 'loading_tried.txt'), None
        self.over, self.t0, self.stopped = threading.Event(), time.time(), False

    def __enter__(self):
        if not os.path.isfile(os.path.join(self.it.work, self.NAME)) and not (self.play and self.tried_today()):
            self.start()
        return self

    def __exit__(self, kind, *_):
        if self.ident:
            self.stopped = kind is not None
            self.join(0 if kind else max(0, self.t0 + self.LIMIT - time.time()))
            self.over.set()
            self.join(15)

    def tried_today(self):
        try:
            with open(self.tried, encoding='utf-8') as f:
                return f.read().strip() == time.strftime('%Y-%m-%d')
        except (OSError, ValueError):
            return False

    def line(self, s):
        if s.endswith(': asking'):
            self.asked = time.time()
        elif s.endswith(': answered'):
            self.asked = None
        else:
            self.note(s)

    def no_answer(self):
        return self.play and self.asked is not None and time.time() - self.asked > self.ANSWER

    def run(self):
        part, played = os.path.join(self.it.build, 'loading_part'), self.it.link('current')
        made = os.path.join(part, self.NAME)
        try:
            shutil.rmtree(part, ignore_errors=True)
            os.makedirs(part)
            before = os.path.join(played, 'build', 'work', self.NAME) if played else ''
            if os.path.isfile(before):                                              # (an update: the one of the version played)
                shutil.copyfile(before, made)
            else:
                env = self.tools.env()
                host.certificates(env)
                inst.run([self.tools.python, 'tools/ui/loading_inhale.py', '--download', '--timeout', '5' if self.play else '10', '--out', part], self.line,
                         env=env, cwd=self.it.tree, nice=self.nice, until=lambda: self.over.is_set() or self.no_answer())
            if os.path.isfile(made) and not self.over.is_set():
                os.makedirs(self.it.work, exist_ok=True)
                os.replace(made, os.path.join(self.it.work, self.NAME))
            elif self.no_answer():
                self.note('Kirby loading animation: not made (no answer in %d s)' % self.ANSWER)
            elif self.over.is_set():
                self.note('Kirby loading animation: not made in time; the loading screen goes without it, the next Play, repair or update tries again')
        except Exception as e:                                                      # noqa: BLE001  (only a picture: never a reason to stop a setup)
            self.note('Kirby loading animation: not made (%s: %s)' % (type(e).__name__, e))
        finally:
            shutil.rmtree(part, ignore_errors=True)
            if self.play and not self.stopped and not os.path.isfile(os.path.join(self.it.work, self.NAME)):
                try:
                    os.makedirs(os.path.dirname(self.tried), exist_ok=True)
                    inst.write_text(self.tried, time.strftime('%Y-%m-%d') + '\n')
                except OSError:
                    pass


class DeferredChecks(threading.Thread):
    """(POSIX only) pad and cxxrt self-tests run at low priority beside menu/shader preparation instead of blocking build."""
    def __init__(self, it, tools, note):
        super().__init__(daemon=True)
        self.it, self.tools, self.note = it, tools, note
        self.stop_ev = threading.Event()
        self.why = None
        self.secs = 0.0

    def stop(self):
        self.stop_ev.set()

    def _env(self, var, scratch):
        e = self.tools.env()
        e.update(SSBU_ROMFS=os.path.join(self.it.dump, 'romfs'), SSBU_ONLINE='off', SSBU_USERDATA=scratch, **{var: '1'})
        fonts = os.path.join(self.it.build, 'sysdata', 'fonts')
        if os.path.isdir(fonts):
            e['SSBU_FONTS'] = fonts
        tz = os.path.join(self.it.build, 'sysdata', 'zoneinfo')
        if os.path.isdir(tz):
            e['SSBU_TZDIR'] = tz
        host.game_env(e, self.it.work)
        return e

    def run(self):
        try:
            self.checks()
        except Exception as e:                                                      # noqa: BLE001  (never a check that quietly did not run)
            self.why = 'they could not be run: %s: %s' % (type(e).__name__, e)

    def checks(self):
        t_all = time.time()
        logs = os.path.join(self.it.build, 'logs')
        os.makedirs(logs, exist_ok=True)
        shutil.rmtree(os.path.join(self.it.build, 'selftest_userdata_pad'), ignore_errors=True)       # an earlier version's
        scratch = tempfile.mkdtemp(prefix='selftest_userdata_', dir=self.it.build)       # (0.2.96) a new name each time (scripts/setup.py selftest_folder)
        try:
            self._checks(t_all, scratch, logs)
        finally:
            shutil.rmtree(scratch, ignore_errors=True)

    def _checks(self, t_all, scratch, logs):
        host.open_files()
        for name, var, pick in (('pad', 'SSBU_PAD_SELFTEST', None), ('cxxrt', 'SSBU_CXXRT_SELFTEST', '=== self-test:')):
            if self.stop_ev.is_set():
                return
            lines = []
            limit = int(os.environ.get('SSBU_PAD_CHECK_LIMIT') or 240) if name == 'pad' else 600
            t0 = time.time()
            log_path = os.path.join(logs, 'check_' + name + '.log')
            with open(log_path, 'w', encoding='utf-8', errors='replace') as f:
                def emit(s):
                    lines.append(s)
                    f.write(s + '\n')
                code = inst.run([self.it.exe, self.it.main_elf, '5'], emit, env=self._env(var, scratch), cwd=self.it.work,
                                nice=19, until=lambda: self.stop_ev.is_set() or time.time() - t0 > limit)
            if self.stop_ev.is_set():
                return
            if name == 'pad' and (code != 0 or time.time() - t0 > limit):
                # (31/12) it tries only the reading of controllers, with made-up ones: never a reason to stop an install (a Steam Deck closed here with
                # signal 11 at every try). scripts/setup.py pad_warning says the same
                self.note('  WARNING: the self-test of the controllers %s. The install goes on: the game was built. If a controller does not work in the '
                          'game, send logs/check_pad.log' % ('hung and was stopped' if time.time() - t0 > limit else 'did not pass (exit code %d)' % code))
                continue
            if time.time() - t0 > limit:
                self.why = '%s timed out after 600 s (logs/check_%s.log)' % (var, name)
                break
            if code != 0:
                self.why = '%s failed with exit code %d (logs/check_%s.log)' % (var, code, name)
                break
            if pick is None:
                line = next((x for x in reversed(lines) if 'pad' in x.lower() and '/' in x), lines[-1] if lines else '')
                self.note('  %s: %s (deferred, %.1fs)' % (var, line.strip(), time.time() - t0))
            else:
                line = next((x for x in reversed(lines) if x.startswith(pick)), '')
                self.note('  %s: %s (deferred, %.1fs)' % (var, line.strip() or 'no result line (logs/check_cxxrt.log)', time.time() - t0))
                if not line.rstrip().endswith(' 0 failed'):
                    self.why = '%s reported failures (logs/check_cxxrt.log)' % var
                    break
        self.secs = time.time() - t_all


def build(it, tools, out, bar, jobs, nice):
    """scripts/setup.py on the version's sources: only what is missing or changed is made.
    Returns whether pad/cxxrt checks were deferred to run beside shader preparation."""
    tree = it.tree
    os.makedirs(it.work, exist_ok=True)
    inst.write_text(os.path.join(it.work, 'gen_cleanup.txt'), 'A\n(tools/arena_cli: the lifted C is removed after each build, the objects are kept)\n')
    cmd = [tools.python, '-u', 'scripts/setup.py', '--target', host.TARGET, '--build', it.build, '--dump', it.dump,
           '--sdk-roots', os.path.join(tree, 'tools', 'lifter', 'sdklift_roots.txt')] + tools.options(tree)
    if jobs:
        cmd += ['--jobs', str(jobs)]
    state = {'step': 'deps', 'said': 0.0, 'why': '', 'deferred': False}

    def line(s):
        out.note(s)
        if 'SSBU_PAD_SELFTEST / SSBU_CXXRT_SELFTEST: deferred' in s:
            state['deferred'] = True
        m = re.match(r'\[\d+/\d+\] (\w+)( \.\.\.|: ok|: done earlier)?', s)
        if m and m[1] in bar.names and m[2]:
            if m[2] == ' ...':
                state['step'] = m[1]
                bar.begin(m[1])
                bar.show()
            elif m[2] == ': done earlier':
                bar.skip(m[1])
            return
        if s.startswith('FAILED at step'):
            state['why'] = s

    def tick():
        """every 5 s in the long steps: how many of the compiler's units are done (its log says it), or the time that went by"""
        if state['step'] not in LOGS or time.time() - state['said'] < 5:
            return False
        state['said'] = time.time()
        done, of = progress_of(os.path.join(it.build, 'logs', LOGS[state['step']]))
        part = min(0.95, (time.time() - bar.t0) / dict((n, x) for n, _t, x in STEPS)[state['step']])
        bar.show(max(done / of, part) if of else part, detail='%d/%d' % (done, of) if of else None)
        return False
    env = tools.env()
    env['SSBU_CHECK_DEFER_OTHERS'] = '1'
    code = inst.run(cmd, line, env=env, cwd=tree, nice=nice, until=tick)
    if code != 0:
        why = state['why'] or 'scripts/setup.py ended with code %d' % code
        if state['step'] == 'deps':
            raise Stop(21, 'The build tools are not complete: %s (logs/os_setup.log says what is missing)' % why, step='deps')
        raise Stop(31, 'The build stopped: %s. Install again: it goes on from there' % why, step=state['step'])
    if not (os.path.isfile(it.exe) and os.path.isfile(os.path.join(it.work, host.GAME_LIB))):
        raise Stop(31, 'The build ended without the game (see logs/os_setup.log)', step='link')
    return state['deferred']


def menu_language(it, tools, note):
    """the menu made again when the language of the game changed (in OpenSmash Ultimate, or in the game's own menu): a few seconds.
    One that cannot be made again is used as it is"""
    if it.menu_missing() or not it.menu_other_language():
        return
    out, region = os.path.join(it.build, 'characters', 'arena_menu'), it.menu_region()
    if inst.run([tools.python, 'tools/ui/prepare_menu_classic.py', '--arc', os.path.join(it.dump, 'romfs', 'data.arc'), '--out', out,
                 '--build', it.build, '--region', str(region)], note, env=tools.env(), cwd=it.tree) != 0:
        return note("the menu could not be made again for the game's language: used as it is")
    it.relist('characters/arena_menu')
    note("the menu was made again for the game's language (message file %d)" % region)


def make_menu(it, tools, note, nice=0):
    """SSBU Arena's rules and its menu, from the player's own game files"""
    chars, arc = os.path.join(it.build, 'characters'), os.path.join(it.dump, 'romfs', 'data.arc')
    for cmd in (['tools/competitive/make_competitive.py', '--arc', arc, '--out', chars],
                ['tools/ui/prepare_menu_classic.py', '--arc', arc, '--out', os.path.join(chars, 'arena_menu'), '--build', it.build, '--region', str(it.menu_region())]):
        if inst.run([tools.python] + cmd, note, env=tools.env(), cwd=it.tree, nice=nice) != 0:
            raise Stop(31, "SSBU Arena's menu could not be made (%s; see the log)" % cmd[0], step='menu')


# ------------------------------------------------------------------------------------------------------------- the setup
def new_version(it, tree_id, files, note):
    """the version's folder with its sources; its build folder starts as a copy of the played one where the drive can share the
    blocks (only what changed is then compiled)"""
    tree = it.path('versions', tree_id)
    if not os.path.isfile(os.path.join(tree, 'version.json')):
        part = tree + '.part'
        shutil.rmtree(part, ignore_errors=True)
        for p in files:
            d = os.path.join(part, p)
            os.makedirs(os.path.dirname(d), exist_ok=True)
            shutil.copy2(os.path.join(inst.TREE, p), d)
        old = it.link('current')
        if old and os.path.isdir(os.path.join(old, 'build')):
            if host.clone_tree(os.path.join(old, 'build'), os.path.join(part, 'build')):
                note('the new version starts from a copy of the one played')
                for n in ('files.sha256', 'game.log'):
                    if os.path.exists(os.path.join(part, 'build', n)):
                        os.remove(os.path.join(part, 'build', n))
            elif os.path.isdir(os.path.join(old, 'build', 'cache')):
                shutil.copytree(os.path.join(old, 'build', 'cache'), os.path.join(part, 'build', 'cache'), symlinks=True)
        os.makedirs(os.path.join(part, 'build'), exist_ok=True)
        inst.write_json(os.path.join(part, 'version.json'), {'id': tree_id, 'version': inst.version_of(inst.TREE), 'commit': inst.commit_of(inst.TREE)})
        if os.path.isdir(tree):                                                     # sources only half there
            shutil.rmtree(tree)
        os.replace(part, tree)
    cfg = os.path.join(tree, 'build', 'config')
    if not os.path.islink(cfg):
        os.makedirs(it.settings.cfg, exist_ok=True)
        if os.path.isdir(cfg):
            shutil.rmtree(cfg)
        os.symlink(os.path.relpath(it.settings.cfg, os.path.dirname(cfg)), cfg)
    return tree


START = '''#!/bin/sh
# starts SSBU Arena's command line program (tools/arena_cli/arena.py, --help) of the version installed here
here=$(cd "$(dirname "$0")" && pwd -P)
python="$here/deps/venv/bin/python"
[ -x "$python" ] || python=%s
[ -x "$python" ] || python=${SSBU_ARENA_PYTHON:-python3}
for v in current pending; do
    [ -f "$here/$v/tools/arena_cli/arena.py" ] && exec "$python" -B "$here/$v/tools/arena_cli/arena.py" "$@"
done
echo "SSBU Arena is not installed in $here" >&2
exit 40
'''


def drop_old_versions(it, *keep):
    """the other versions removed (never one whose game runs)"""
    if it.game_pids():
        return
    folder, keep = it.path('versions'), [os.path.basename(k) for k in keep if k]
    for n in os.listdir(folder) if os.path.isdir(folder) else ():
        if n not in keep:
            shutil.rmtree(os.path.join(folder, n), ignore_errors=True)


def setup(a, out, repair=False):
    """--setup-from-opensmash; repair: the version played is made whole again where it is. -> the fields of the done line"""
    t0 = time.time()
    folder = os.path.realpath(os.path.expanduser(a.folder))
    out.progress('prepare', "Checking OpenSmash Ultimate's game files", 1)
    look_opensmash(folder)
    info = check_opensmash(folder) if can_decrypt() else None
    root, why = choose_folder(folder, a.install_dir)
    fresh = not inst.is_install(root)
    out.info('install folder: %s (%s)' % (root, why), install_dir=root)
    files = inst.tree_files(inst.TREE)
    tree_id = inst.tree_id(inst.TREE, files)
    how = ready.compiler(folder, root) if not a.tools and not os.environ.get('SSBU_ARENA_TOOLS') and ready.folder() else None
    more = ready.KIT_GB if how and how[0] == 'download' else 0
    if not fresh:
        old = inst.Install(root)
        if old.game_pids():
            raise Stop(4, "SSBU Arena's game is running: close it, then retry")
        if not a.dry_run:                                       # an interrupted setup of other sources: never played, nothing goes on with it
            drop_old_versions(old, old.link('current'), old.path('versions', tree_id))
        want_space(root, (NEED_AGAIN if repair or os.path.isdir(old.path('versions', tree_id)) else NEED_UPDATE) + more)
    else:
        want_space(root, NEED_NEW + more + (1 if host.MAC else 0))                 # macOS: about 6 GB stay free after it, 5 of them the game never counts as swap (runtime/plat_posix.c)
    if how and how[0] == 'download':
        ready.kit_reachable(how[1], root)
    if a.dry_run:
        if not info and not how:                                # (how: the packages come with the setup, which then looks at the game data)
            again_with(Tools(inst.Install(root), a.tools))
        return dict(result='dry_run', install_dir=root, version=inst.version_of(inst.TREE))
    os.makedirs(root, exist_ok=True)
    it = inst.Install(root)
    out.open_log(it.path('logs', 'os_setup.log'))
    if how:
        out.note('compiler: %s; the program in the download: %s' % (how, ready.describe(ready.folder())))
    it.save_mark(format=1, shared_from=folder)
    tools = Tools(it, a.tools)
    it.save_mark(tools=tools.folder)
    tree = it.tree if repair else new_version(it, tree_id, files, out.note)
    played, it = it.tree, inst.Install(root, tree)
    if tree != played:
        it.set_link('pending', tree)
    start = it.path('SSBU-Arena')
    inst.write_text(start, START.replace('%s', shlex.quote(sys.executable)))            # (OpenSmash's own Python: a Mac may have no other)
    os.chmod(start, 0o755)

    if not info:
        out.progress('tools', 'Preparing the build tools', 2)
        tools.fetch(tree, out.note)
        again_with(tools)
    linked = link_data(it, folder, out.note)
    whole = it.ready() and tree == played and not linked and not it.check_files()
    if whole:
        with LoadingPicture(it, tools, out.note, 0):
            result = 'up_to_date'
    else:
        nice = {'low': 10, 'idle': 19, 'normal': 0}[a.priority]
        out.progress('tools', 'Preparing the build tools', 4)
        tools.fetch(tree, out.note)
        if how:
            tools.llvm = ready.llvm(how, root, out.note, lambda detail: out.progress('tools', 'Preparing the build tools', 4, detail=detail))
        bar = Bar(out)
        verify = Verify(it) if unread(it) else None
        if verify:
            verify.start()
        else:
            bar.skip('verify')
        it.save_info(built=False)
        with LoadingPicture(it, tools, out.note, nice):
            deferred = build(it, tools, out, bar, a.jobs, nice)
        checks = DeferredChecks(it, tools, out.note) if deferred else None
        if checks:
            checks.start()
        try:
            bar.begin('menu')
            bar.show()
            make_menu(it, tools, out.note, nice)
            if verify:
                bar.begin('verify')
                bar.show()
                verify.join()
                if isinstance(verify.why, shared.Damaged):
                    raise damaged(verify.why)
                if verify.why:
                    raise Stop(11, "OpenSmash Ultimate's game data cannot be shared: %s" % verify.why)
            if checks:
                t_wait = time.time()
                checks.join()
                if time.time() - t_wait >= 0.5:
                    out.note('deferred self-tests waited %.1fs' % (time.time() - t_wait))
                if checks.why:
                    sp = os.path.join(it.build, 'state.json')
                    st = inst.read_json(sp)
                    if st.get('done'):
                        st['done'].pop('check', None)
                        inst.write_json(sp, st)
                    raise Stop(31, 'The self-tests failed: %s. Install again to retry them' % checks.why, step='check')
        except BaseException:
            if checks:
                checks.stop()
                checks.join(15)
            raise
        bar.begin('files')
        bar.show()
        it.write_list()
        it.save_info(built=True, built_at=time.strftime('%Y-%m-%d %H:%M:%S'))
        result = 'repaired' if repair else 'installed' if not played else 'updated' if tree != played else 'repaired'
    # from here the new version is the one played
    it.set_link('current', tree)
    it.set_link('pending', None)
    drop_old_versions(it, tree)
    os.makedirs(os.path.dirname(inst.remembered_file()), exist_ok=True)
    inst.write_text(inst.remembered_file(), root + '\n')
    return dict(result=result, percent=100, install_dir=root, exe=start, version=it.info.get('version'), game_version=info['version'],
                shared_from=info['root'], cleanup='A', shaders_state=it.shaders_state(), secs=round(time.time() - t0))
