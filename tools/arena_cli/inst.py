"""One install of SSBU Arena on Linux / macOS (tools/arena_cli): its folders, its files' list, its game.

<install>/versions/<version>-<sources id>/   the sources of that version, and build/ (everything made on this computer)
<install>/current                            link to the version that is played; it moves only when a new one is ready
<install>/pending                            link to the version a setup is making (an interrupted setup goes on with it)
<install>/data/                              kept over the versions: dump_shared (OpenSmash's game data, linked), config, saves
<install>/deps/                              private tools of the build (Python packages, headers)
<install>/SSBU-Arena                         starts tools/arena_cli/arena.py of the current version"""
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

import game_language
import host
import save
import settings
from proto import Lock, Stop

HERE = os.path.dirname(os.path.realpath(__file__))                  # (SSBU-Arena starts it through the link "current": own_install)
TREE = os.path.dirname(os.path.dirname(HERE))                        # the sources this program lies in
MARK = 'arena_install.json'
OWN = ('versions', 'data', 'deps', 'logs', 'current', 'pending', 'SSBU-Arena', MARK)
SKIP = {'.git', 'deps', 'build', 'build-linux', 'build-macos', '__pycache__', 'version.json'}
# what a start of the game never takes from the environment (Core.GameEnv)
GAME_ENV_OFF = ('ONLINE ONLINE_CODE ONLINE_NAME ONLINE_DIRECT NICKNAME RB_NET R1_GAMEDLL NRO_BIN NET_PING COMPETITIVE_UI PREPARE_ONLY SHOW '
                'ONLINE_REGION_AUTO ONLINE_TICKET ONLINE_TICKET_FILE RB_NET_DELAY RB_TELEMETRY STAGE_BG MENU ARENA_MENU_WHY MASTERY_FILE ARENA_MY_TAG').split()
RULES = ['characters/competitive/ui/param/database/%s.prc' % n for n in ('ui_stage_db', 'ui_item_db', 'ui_rule_db')]
TREES = ('work/nro_bin_eh_o2', 'work/fonts_open', 'binaries', 'sysdata', 'characters/arena_menu', 'characters/competitive')
TRANSLATOR = 'ssbu_glslang' + host.LIB_EXT
BESIDE = ('libopus.so.0', 'libopus.0.dylib', 'libvulkan.1.dylib', 'libMoltenVK.dylib', 'MoltenVK_icd.json')      # beside a program that was not built here
SKIP_LIST = 'prog_skip.bin'                                                         # the programs the shader preparation leaves out


def read_json(path):
    try:
        with open(path, encoding='utf-8') as f:
            d = json.load(f)
        return d if isinstance(d, dict) else {}
    except (OSError, ValueError):
        return {}


def write_text(path, text):
    """whole or not at all"""
    with open(path + '.tmp', 'w', encoding='utf-8') as f:
        f.write(text)
        f.flush()
        os.fsync(f.fileno())
    os.replace(path + '.tmp', path)


def write_json(path, d):
    write_text(path, json.dumps(d, indent=1) + '\n')


def inside(path, folder):
    p, f = os.path.realpath(path), os.path.realpath(folder)
    return p == f or p.startswith(f.rstrip('/') + '/')


def sha256(path):
    with open(path, 'rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest() if hasattr(hashlib, 'file_digest') else hashlib.sha256(f.read()).hexdigest()


# ------------------------------------------------------------------------------------------------------------ the sources
def version_of(tree):
    try:
        with open(os.path.join(tree, 'tools', 'launcher', 'arena', 'ArenaLauncher.csproj'), encoding='utf-8-sig') as f:
            m = re.search(r'<Version>\s*([0-9.]+)\s*</Version>', f.read())
        return m[1] if m else '0.0.0'
    except OSError:
        return '0.0.0'


def git(tree, *args):
    try:
        r = subprocess.run(['git', '-C', tree] + list(args), capture_output=True, text=True, timeout=60)
        return r.stdout if r.returncode == 0 else None
    except (OSError, subprocess.SubprocessError):
        return None


def commit_of(tree):
    if os.path.exists(os.path.join(tree, '.git')):
        return (git(tree, 'rev-parse', 'HEAD') or '').strip()
    return read_json(os.path.join(tree, 'version.json')).get('commit') or ''


def tree_files(tree):
    """the source files, relative: git's list in a checkout, else every file that is not made by a build"""
    if os.path.exists(os.path.join(tree, '.git')):
        out = git(tree, 'ls-files', '-z', '-c', '-o', '--exclude-standard')
        if out:
            return sorted(p for p in set(out.split('\0')) if p and os.path.isfile(os.path.join(tree, p)))
    found = []
    for d, dirs, files in os.walk(tree):
        top = d == tree
        dirs[:] = [n for n in dirs if n != '__pycache__' and not (top and n in SKIP)]
        found += [os.path.relpath(os.path.join(d, n), tree) for n in files if not (top and n in SKIP)]
    return sorted(found)


def tree_id(tree, files):
    h = hashlib.sha256()
    for p in files:
        h.update(p.encode() + b'\0' + bytes.fromhex(sha256(os.path.join(tree, p))))
    return '%s-%s' % (version_of(tree), h.hexdigest()[:10])


# ----------------------------------------------------------------------------------------------------- processes we start
def run(cmd, line, env=None, cwd=None, nice=0, tied=True, until=None, started=None):
    """runs a program, each line of its output given to line(); until(): true = it is ended (every 0.25 s); started(pid). -> its exit code (128 + n
    for a signal). Ended with this program (Ctrl+C, the caller's Cancel)."""
    import threading
    try:
        p = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, cwd=cwd,
                             preexec_fn=host.child_setup(nice, tied))
    except OSError as e:
        line('%s: %s' % (cmd[0], e))
        return 127

    def pump():
        for raw in p.stdout:
            line(raw.decode('utf-8', 'replace').rstrip('\r\n'))
    t = threading.Thread(target=pump, daemon=True)
    t.start()
    try:
        if started:
            started(p.pid)
        while p.poll() is None:
            if until and until():
                end(p)
                break
            time.sleep(0.25) if until else p.wait()
    except BaseException:
        end(p)
        raise
    t.join(10)
    return p.returncode if p.returncode >= 0 else 128 - p.returncode


def end(p):
    """the program and what it started: asked to end, then ended (a shader preparation saves what it made first)"""
    for sig, secs in ((signal.SIGTERM, 30), (signal.SIGKILL, 10)):
        try:
            os.killpg(p.pid, sig)
        except OSError:
            pass
        try:
            p.wait(secs)
            break
        except subprocess.TimeoutExpired:
            pass


# ------------------------------------------------------------------------------------------------------------ the install
def remembered_file():
    return os.path.join(host.data_home(), 'SSBU Arena', 'install_path.txt')


def lock(name):
    return Lock(os.path.dirname(remembered_file()), name)


def is_install(root):
    return bool(root) and os.path.isfile(os.path.join(root, MARK))


def own_install():
    """the install this program is part of, or None"""
    root = os.path.dirname(os.path.dirname(TREE))
    return root if os.path.basename(os.path.dirname(TREE)) == 'versions' and is_install(root) else None


CHOSEN = None                                                  # --install-dir


def find():
    """the install to work on: the one named with --install-dir (never another one instead of it), else the one this program lies in,
    else the one this computer remembers"""
    root = CHOSEN or own_install()
    if not root:
        try:
            with open(remembered_file(), encoding='utf-8') as f:
                root = f.readline().strip()
        except OSError:
            root = None
    return Install(root) if is_install(root) else None


class Install:
    def __init__(self, root, tree=None):
        """tree: another version than the one played (a setup)"""
        self.root = os.path.realpath(root)
        self.data = os.path.join(self.root, 'data')
        self.dump = os.path.join(self.data, 'dump_shared')
        self.mark = read_json(os.path.join(self.root, MARK))
        self.tree = tree or self.link('current')
        self.build = os.path.join(self.tree, 'build') if self.tree else None
        self.work = os.path.join(self.build, 'work') if self.tree else None
        self.settings = settings.Settings(os.path.join(self.data, 'config'), os.path.join(self.data, 'saves'))
        self.info = read_json(os.path.join(self.tree, 'version.json')) if self.tree else {}

    def path(self, *p):
        return os.path.join(self.root, *p)

    def link(self, name):
        """the version folder a link names, or None"""
        p = os.path.join(self.root, name)
        if not os.path.islink(p):
            return None
        d = os.path.realpath(p)
        return d if os.path.isdir(d) and os.path.dirname(d) == os.path.join(self.root, 'versions') else None

    def set_link(self, name, tree):
        p = self.path(name)
        if tree is None:
            if os.path.islink(p):
                os.unlink(p)
            return
        if os.path.islink(p + '.new'):
            os.unlink(p + '.new')
        os.symlink(os.path.relpath(tree, self.root), p + '.new')
        os.replace(p + '.new', p)

    def save_mark(self, **kv):
        self.mark.update(kv)
        write_json(self.path(MARK), self.mark)

    def save_info(self, **kv):
        self.info.update(kv)
        write_json(os.path.join(self.tree, 'version.json'), self.info)

    @property
    def exe(self):
        return os.path.join(self.work, host.GAME_EXE)

    @property
    def main_elf(self):
        v = read_json(os.path.join(self.build, 'state.json')).get('game_version') or '13.0.5'
        return os.path.join(self.build, 'binaries', v, 'main.elf')

    def ready(self):
        return bool(self.tree and self.info.get('built') and os.path.isfile(self.exe) and os.path.isfile(self.main_elf))

    def has_online(self):
        """this build of the game can go online (runtime/net_relay.c is in it)"""
        try:
            with open(self.exe, 'rb') as f:
                return b'SSBU_ONLINE_TICKET_FILE' in f.read()
        except OSError:
            return False

    def game_pids(self):
        base = self.path('versions') + '/'
        folders = '/build/work/', '/build/%s.app/Contents/MacOS/' % host.NAME            # (a Mac says the path it was started by)
        return [pid for pid, exe in host.processes() if exe.startswith(base) and exe.endswith(tuple(f + host.GAME_EXE for f in folders))]

    # -------------------------------------------------------------------------------------------------- the files' list
    def write_list(self):
        """<build>/files.sha256 as scripts/verify.py writes it on Windows: '<sha256> <size> <path>'; how many"""
        rels = ['work/' + n for n in (host.GAME_EXE, host.GAME_LIB, TRANSLATOR, SKIP_LIST) + BESIDE if os.path.isfile(os.path.join(self.work, n))]
        for t in TREES:
            for d, dirs, files in os.walk(os.path.join(self.build, t)):
                dirs.sort()
                rels += [os.path.relpath(os.path.join(d, n), self.build) for n in sorted(files)
                         if not t.startswith('work/nro') or n.endswith(host.LIB_EXT)]
        lines = ['# SSBU Arena: the files of this install (tools/arena_cli). <sha256> <size> <path>']
        for rel in rels:
            p = os.path.join(self.build, rel)
            lines.append('%s %d %s' % (sha256(p), os.path.getsize(p), rel))
        write_text(os.path.join(self.build, 'files.sha256'), '\n'.join(lines) + '\n')
        return len(rels)

    def check_files(self, full=False, step=None):
        """the files missing or changed: [(path, 'missing' | 'damaged')]; None without a list. Sizes only unless full"""
        try:
            with open(os.path.join(self.build, 'files.sha256'), encoding='utf-8') as f:
                want = [x.rstrip('\n').split(' ', 2) for x in f if x.strip() and x[0] != '#']
        except OSError:
            return None
        bad = []
        for i, (h, size, rel) in enumerate(want):
            p = os.path.join(self.build, rel)
            if step:
                step(i, len(want))
            if not os.path.isfile(p):
                bad.append((rel, 'missing'))
            elif os.path.getsize(p) != int(size) or (full and sha256(p) != h):
                bad.append((rel, 'damaged'))
        return bad

    def mark_bad(self, bad):
        """the bad files removed and the setup steps that make them marked as not done (scripts/verify.py repair)"""
        path = os.path.join(self.build, 'state.json')
        state = read_json(path)
        done = state.get('done') or {}
        for rel, _why in bad:
            p = os.path.join(self.build, rel)
            if os.path.isfile(p):
                os.remove(p)
            if rel.startswith('work/nro_bin'):
                redo = ['nro', 'check']
            elif rel == 'work/' + host.GAME_LIB:
                redo = ['compile', 'link', 'check']
            elif rel.startswith('work/fonts_open/'):
                redo = ['stage', 'link']
            elif rel.startswith('work/'):
                redo = ['link', 'check']
            elif rel.startswith(('binaries/', 'sysdata/')):
                redo = ['convert', 'check']
                if rel.startswith('sysdata/'):
                    shutil.rmtree(os.path.join(self.build, *rel.split('/')[:2]), ignore_errors=True)
            else:
                redo = []                                       # the menu and the rules are made at every setup
            for s in redo:
                done.pop(s, None)
        if state:
            write_json(path, state)

    # --------------------------------------------------------------------------------------------------------- the game
    def game_env(self, show, **more):
        """Core.GameEnv: what every start of the game gets"""
        s, env = self.settings, dict(os.environ)
        for n in GAME_ENV_OFF:
            env.pop('SSBU_' + n, None)
        env.update(SSBU_ROMFS=os.path.join(self.dump, 'romfs'), SSBU_LAUNCHER=version_of(self.tree), SSBU_USERDATA=s.saves(),
                   SSBU_LOOSE_FILES='1', SSBU_COMPETITIVE='1', SSBU_RB_NET_DELAY='auto', SSBU_LATENCY='low', SSBU_RB_TELEMETRY='0',
                   SSBU_ONLINE='off', SSBU_SHOW='1' if show else '0')
        fonts = os.path.join(self.build, 'sysdata', 'fonts')
        if os.path.isdir(fonts):
            env['SSBU_FONTS'] = fonts
        if s.get('gc_switch') == 'true':
            env['SSBU_GC_SWITCH'] = '1'
        bg = s.get('stage_bg')
        if bg != 'original' and self.stages_ready():
            env['SSBU_STAGE_BG'] = 'off' if bg == 'black' else 'custom'
        modes = [m for m, k in (('local', 'record_local'), ('mm', 'record_ranked'), ('ldn', 'record_rooms'), ('arena', 'record_arena')) if s.get(k) == 'true']
        env.update(SSBU_REPLAY_MODES=','.join(modes), SSBU_REPLAY_STATE='1' if modes else '0')
        lang = self.opensmash_language()
        if lang and not env.get('SSBU_LANGUAGE'):
            env['SSBU_LANGUAGE'] = lang                                # (0.2.95) game_language.py; also for the start that makes the save
        env.update(more)
        host.game_env(env, self.work)
        return env

    def own_language(self):
        """the language chosen in the game's own menu, None = auto"""
        return game_language.known(settings.ini_get(os.path.join(self.data, 'config', settings.GFX), None, 'language'))

    def opensmash_language(self):
        """the language chosen in OpenSmash Ultimate, None when one is chosen in Arena or none there"""
        return None if self.own_language() else game_language.of_opensmash(self.mark.get('shared_from'))

    def menu_region(self):
        """the message file the Arena menu must be made from"""
        tag = next((v for v in map(os.environ.get, ('LANGUAGE', 'LC_ALL', 'LC_MESSAGES', 'LANG')) if v and v not in ('C', 'POSIX')), '')
        return game_language.region(self.own_language() or self.opensmash_language(), game_language.in_save(self.settings.saves()),
                                    re.split('[.:@]', tag)[0].replace('_', '-'))                      # (as runtime/plat_posix.c locale_tag)

    def menu_other_language(self):
        """the menu that is there has the texts of another language than the one the game will show (its marker's region)"""
        made = read_json(os.path.join(self.build, 'characters', 'arena_menu', 'arena_menu.json')).get('region')
        return made is not None and made != self.menu_region()

    def relist(self, folder):
        """the files' list after this folder's files were made again (write_list, for them alone)"""
        path = os.path.join(self.build, 'files.sha256')
        try:
            with open(path, encoding='utf-8') as f:
                lines = [x for x in f.read().splitlines() if not x.split(' ', 2)[-1].startswith(folder + '/')]
        except OSError:
            return
        for d, dirs, files in os.walk(os.path.join(self.build, folder)):
            dirs.sort()
            for n in sorted(files):
                p = os.path.join(d, n)
                lines.append('%s %d %s' % (sha256(p), os.path.getsize(p), os.path.relpath(p, self.build)))
        write_text(path, '\n'.join(lines) + '\n')

    def start(self, env, line, **how):
        """the game run to its end; -> its exit code"""
        os.makedirs(os.path.join(self.build, 'cache'), exist_ok=True)
        os.makedirs(self.settings.saves(), exist_ok=True)
        host.open_files()
        self.show_logs()
        exe = self.exe if env.get('SSBU_SHOW') == '0' else host.window(self, version_of(self.tree), env, line)     # hidden: no .app, no .desktop entry
        return run([exe, self.main_elf, '0'], line, env=env, cwd=self.work, **how)

    def show_logs(self):
        """the game's own logs too in the folder a player opens: a link logs/game that follows the version played"""
        p = self.path('logs', 'game')
        try:
            os.makedirs(os.path.dirname(p), exist_ok=True)
            if not os.path.lexists(p):
                os.symlink(os.path.join('..', 'current', 'build', 'logs'), p)
        except OSError:
            pass        # (only a convenience)

    def menu_missing(self):
        return not os.path.isdir(os.path.join(self.build, 'characters', 'arena_menu', 'ui'))

    def stages_ready(self):
        return os.path.isfile(os.path.join(self.build, 'stages', 'done_v4.txt'))

    # ------------------------------------------------------------------------------------------------------ the shaders
    def shader_cache(self):
        return os.path.join(self.build, 'cache', 'vk')

    def shader_key(self):
        """what a preparation is valid for: the game's program, its lists (what is left out, the pipelines that come with it), the game's
        data, the picture's size (1 or not) and the graphics card with its driver"""
        def one(p):
            try:
                st = os.stat(p)
                return '%d-%d' % (st.st_size, st.st_mtime_ns)
            except OSError:
                return '0'
        lists = [os.path.join(self.work, n) for n in (SKIP_LIST, 'pipes_seed_mac.bin' if host.MAC else 'pipes_seed.bin')]
        try:
            scale = float(settings.ini_get(self.settings.path(settings.GFX), None, 'resolution_scale') or 1) == 1
        except ValueError:
            scale = True
        return '_'.join([one(self.exe)] + [sha256(p)[:8] if os.path.isfile(p) else 'none' for p in lists] +
                        [one(os.path.join(self.dump, 'romfs', 'data.arc')), 'x1' if scale else 'scaled', host.gpu_key()])

    # shader_state.txt beside the prepared shaders: "<failed | not_supported> <key>", of the last preparation that did not end well
    def shaders_state(self):
        """'ready', 'needed', 'failed' (twice, as this computer is now: the player may play all the same) or 'not_supported' (this graphics
        card makes them while playing). Only files are looked at, no game is started"""
        if self.shaders_ready():
            return 'ready'
        try:
            with open(os.path.join(self.shader_cache(), 'shader_state.txt'), encoding='utf-8') as f:
                state, _, key = f.read().strip().partition(' ')
            return state if state in ('failed', 'not_supported') and key == self.shader_key() else 'needed'
        except OSError:
            return 'needed'

    def shaders_not_made(self, state):
        os.makedirs(self.shader_cache(), exist_ok=True)
        write_text(os.path.join(self.shader_cache(), 'shader_state.txt'), '%s %s\n' % (state, self.shader_key()))

    def shaders_ready(self):
        try:
            with open(os.path.join(self.shader_cache(), 'prepared_for.txt'), encoding='utf-8') as f:
                same = f.read().strip() == self.shader_key()
            return same and any(re.match(r'prepared_.*\.txt$', n) and n != 'prepared_for.txt' for n in os.listdir(self.shader_cache()))
        except OSError:
            return False

    def prepare_shaders(self, progress, note, nice=0):
        """every shader of the game made now, hidden (SSBU_PREPARE_ONLY; an interrupted preparation goes on where it was).
        progress(percent, seconds left, detail): the time left is the game's own, None until it knows one.
        -> 'prepared', 'not_supported' (this graphics card makes them while playing)"""
        if self.shaders_ready():
            return 'prepared'
        self.settings.before_play()
        tail = []

        def line(s):
            if s.startswith('##prep '):
                try:
                    d = json.loads(s[7:])
                    if d.get('state') == 'running':
                        eta = d.get('eta') or 0                               # (-1: not known yet)
                        progress(d.get('pct'), eta if eta > 0 else None, '%s/%s' % (d.get('files'), d.get('nfiles')) if d.get('nfiles') else None)
                except ValueError:
                    pass
            elif s.strip():
                note(s)
                tail[:] = tail[-7:] + [s.strip()[:200]]
        # nobody plays meanwhile: every core works (the game alone would leave two of them free). One worker more on Linux with 4 cores or
        # fewer: 0.4 of a core stood idle while the driver wrote (i5-7400, 4 cores: 345 s with 5, 363 to 367 with 4). More cores: not measured
        cores = os.cpu_count() or 2
        workers = os.environ.get('SSBU_VK_WORKERS') or str(5 if cores <= 4 and not host.MAC else min(16, cores))
        stuck = 0
        tries = 0
        while tries < 2:                                               # it goes on from where it was
            code = self.start(self.game_env(False, SSBU_PREPARE_ONLY='1', SSBU_VK_WORKERS=workers), line, nice=nice)
            if code == 0:
                write_text(os.path.join(self.shader_cache(), 'prepared_for.txt'), self.shader_key() + '\n')
                return 'prepared'
            if code == 3:
                self.shaders_not_made('not_supported')
                return 'not_supported'
            stuck = stuck + 1 if code == 5 else 0
            tries += not 0 < stuck <= 8                                # 5: the driver never came back from one pipeline, left out from now on
        self.shaders_not_made('failed')
        raise Stop(41, 'The shaders could not be prepared (exit code %d); last lines: %s' % (code, ' | '.join(tail)), hint='graphics')

    # --------------------------------------------------------------------------------------------------------- the save
    def make_save(self, note, limit=240):
        """no save yet: the game makes one, hidden (about a minute, Core.MakeSave), and it is made ready; else what is missing in the
        save is added. The game must be closed. False: the game will make it at its start"""
        saves, new = self.settings.saves(), False
        if not save.exists(saves):
            os.makedirs(saves, exist_ok=True)
            tmp = tempfile.mkdtemp(prefix='makesave_', dir=self.build)
            env = self.game_env(False, SSBU_SKIP_MOVIES='1', SSBU_AUDIO_MUTE='1', SSBU_VK_LOAD_AT_START='0', SSBU_REPLAY_MODES='', SSBU_REPLAY_STATE='0')
            if not os.path.isfile(os.path.join(self.shader_cache(), 'shaders_v1.pack')):       # not made by a start that is ended; one that is there is read
                env['SSBU_VK_PACK'] = '0'
            if not self.shaders_ready():                               # its own throwaway cache: this start prepares nothing
                env.update(SSBU_VK_PREP='0', SSBU_VK_PREWARM='0', SSBU_VK_CACHE=os.path.join(tmp, 'vk'))
            env.pop('SSBU_SEQ', None)
            try:
                for _run in range(2):                                  # a commit cut in its second half is finished by the next start
                    t0 = time.time()
                    self.start(env, note, until=lambda: save.made(saves) or time.time() - t0 > limit)
                    if save.made(saves):
                        new = True
                        break
                    if time.time() - t0 > limit:
                        break
            finally:
                shutil.rmtree(tmp, ignore_errors=True)
                for n in os.listdir(saves):                            # the journal's working folders of the game just ended
                    if re.match(r'(save|cache)\.work\.\d+$', n):
                        shutil.rmtree(os.path.join(saves, n), ignore_errors=True)
                sc = self.shader_cache()
                for n in os.listdir(sc) if os.path.isdir(sc) else (): # never leave a half-written shaders_v1.pack.tmp* behind
                    if n.startswith('shaders_v1.pack.tmp'):
                        try:
                            os.remove(os.path.join(sc, n))
                        except OSError:
                            pass
            if not new:
                return False
        done = save.prepare(saves, new, self.settings.get('complete_save') == 'true')
        if done:
            note(done)
        return True
