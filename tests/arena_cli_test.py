#!/usr/bin/env python3
"""tools/arena_cli (SSBU Arena's command line on Linux and macOS): the same settings, codes and save masks as the C# launcher, and
the setup's folders with a stand-in for the build (seconds, no game files). python3 tests/arena_cli_test.py"""
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import types
import unittest

sys.dont_write_bytecode = True
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLI = os.path.join(REPO, 'tools', 'arena_cli')
sys.path.insert(0, CLI)
if sys.platform == 'win32':
    sys.exit('tools/arena_cli is for Linux and macOS')

import arena                                                                        # noqa: E402
import host                                                                         # noqa: E402
import inst                                                                         # noqa: E402
import proto                                                                        # noqa: E402
import save                                                                         # noqa: E402
import settings                                                                     # noqa: E402
import setup_run                                                                    # noqa: E402


def cs(name):
    with open(os.path.join(REPO, 'tools', 'launcher', 'arena', name), encoding='utf-8-sig') as f:
        return f.read()


class SameAsTheLauncher(unittest.TestCase):
    def test_settings(self):
        t = cs('OsSettingsSchema.cs')
        sizes = re.findall(r'"([^"]+)"', re.search(r'WindowSizes = \{(.*?)\}', t)[1])
        rows = re.split(r'\n            (?=(?:Ch|B|Sl|Act|Pg)\(|new SettingDef)', t[t.index('All = new List'):t.index('public static SettingDef Find')])[1:]
        kinds = {'Ch': 'choice', 'B': 'bool', 'Sl': 'slider', 'Act': 'action'}
        want = []
        for r in rows:
            k = re.match(r'\w+', r)[0]
            r = re.sub(r'\s*//.*', '', r)
            s = [x.replace('\\"', '"') for x in re.findall(r'"((?:[^"\\]|\\.)*)"', r)]
            if k in kinds and s[1] != 'install_codecs':                                # (Windows only)
                want.append((kinds[k], s[0], s[1], s[2]))
                d = settings.BY_ID[s[1]]
                if k == 'Ch':
                    c = re.findall(r'"([^"]*)"', re.search(r'\sC\((.*?"\))[,)]', r, re.S)[1]) if 'WindowSizes' not in r else [x for w in sizes for x in (w, w)]
                    self.assertEqual([x for pair in d['choices'] for x in pair], c, s[1])
                if k == 'Sl':
                    self.assertEqual([d['min'], d['max'], d['step']], [int(x) for x in re.search(r', (\d+), (\d+), (\d+), "%"', r).groups()], s[1])
                if len(s) > 3 and k != 'Act' and s[3] not in ('live', 'next_start') and ', null' not in r:
                    self.assertEqual(d['help'], s[3], s[1])
        have = [(d['type'], d['group'], d['id'], d['label']) for d in settings.SCHEMA if d['id'] != 'saves_folder']
        self.assertEqual(have, [w for w in want if w[2] in settings.BY_ID])
        self.assertEqual({w[2] for w in want} - set(settings.BY_ID), set())

    def test_codes(self):
        t = cs('OsProtocol.cs')
        numbers = {m[1]: int(m[2]) for m in re.finditer(r'^        (\w+) = (\d+),', t[t.index('enum OsCode'):t.index('enum OsMode')], re.M)}
        names = {numbers[m[1]]: m[2] for m in re.finditer(r'\{ OsCode\.(\w+), "(\w+)" \}', t)}
        self.assertEqual(proto.CODES, names)

    def test_save(self):
        t = cs('BaseSave.cs')
        for name, value in (('Size', save.SIZE), ('Format', save.FORMAT), ('Flags', save.FLAGS), ('BaseFighters', save.BASE_FIGHTERS),
                            ('Challenges', save.CHALLENGES), ('ChallengeCount', save.CHALLENGE_COUNT), ('Milestones', save.MILESTONES),
                            ('BgmOwned', save.MASKS[0][0]), ('BgmKnown', save.MASKS[1][0]), ('Hats', save.MASKS[2][0]), ('Bodies', save.MASKS[3][0]),
                            ('Movies', save.MASKS[4][0]), ('Help', save.MASKS[5][0])):
            self.assertEqual(int(re.search(r'\b%s = (0x[0-9A-Fa-f]+|\d+)' % name, t)[1], 0), value, name)
        flat = re.sub(r'"\s*\+\s*"', '', t).lower()
        for _off, mask in save.MASKS:
            if len(mask) > 20:
                self.assertIn(mask.hex(), flat)


class Folders(unittest.TestCase):
    def setUp(self):
        self.tmp = os.path.realpath(tempfile.mkdtemp(prefix='arena cli '))           # (a space: it is in the default folder's name)
        self.addCleanup(shutil.rmtree, self.tmp)
        os.environ['XDG_DATA_HOME'] = self.tmp + '/home'
        for m, n, v in ((host, 'data_home', lambda: self.tmp + '/home'), (setup_run, 'bad_folder', lambda d, o: None), (setup_run, 'want_space', lambda r, n: None),
                        (setup_run, 'look_opensmash', lambda f: None), (setup_run, 'can_decrypt', lambda: True), (inst, 'TREE', self.tree('a')),
                        (setup_run, 'check_opensmash', lambda f: {'root': f, 'version': '13.0.5'}), (setup_run, 'link_data', self.link),
                        (setup_run, 'unread', lambda it: False), (setup_run, 'build', self.build), (setup_run, 'make_menu', self.menu),
                        (setup_run, 'Tools', lambda it, f: types.SimpleNamespace(folder=None, fetch=lambda *a: None)),
                        (inst.Install, 'start', self.game), (inst, 'own_install', lambda: None)):
            self.addCleanup(setattr, m, n, getattr(m, n))
            setattr(m, n, v)
        self.fail_at, self.built, self.lines = None, [], []
        self.root = self.tmp + '/SSBU Arena'

    def tree(self, text):
        d = '%s/src_%s' % (self.tmp, text)
        os.makedirs(d + '/tools/launcher/arena'), os.makedirs(d + '/tools/arena_cli')
        for p, t in (('/tools/launcher/arena/ArenaLauncher.csproj', '<Version>1.0</Version>'), ('/tools/arena_cli/arena.py', 'pass'), ('/x.txt', text)):
            with open(d + p, 'w') as f:
                f.write(t)
        return d

    def link(self, it, folder, note):
        os.makedirs(it.dump, exist_ok=True)
        return False

    def build(self, it, tools, out, bar, jobs, nice):
        if self.fail_at == 'build':
            raise proto.Stop(31, 'the build stopped', step='compile')
        with open(it.tree + '/x.txt') as f:
            text = f.read()
        self.built.append(text)
        for p in (it.exe, os.path.join(it.work, host.GAME_LIB), os.path.join(it.build, 'binaries', '13.0.5', 'main.elf')):
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'w') as f:
                f.write(text)

    def menu(self, it, tools, note, nice=0):
        os.makedirs(it.build + '/characters/arena_menu/ui', exist_ok=True)

    def game(self, env, line, **how):
        it = inst.Install(self.root)
        if env.get('SSBU_PREPARE_ONLY'):
            if self.fail_at == 'shaders':
                raise KeyboardInterrupt
            line('##prep {"state":"running","pct":50,"eta":9,"files":1,"nfiles":2}')
            folder = os.path.join(it.link('pending') or it.tree, 'build', 'cache', 'vk')
            os.makedirs(folder, exist_ok=True)
            with open(folder + '/prepared_v7.txt', 'w') as f:
                f.write('ok')
            return 0
        if env['SSBU_SHOW'] == '0':
            p = save.save_file(it.settings.saves())
            os.makedirs(os.path.dirname(p), exist_ok=True)
            d = bytearray(save.SIZE)
            save.struct.pack_into('<2I', d, 0, save.SIZE, save.FORMAT)
            for n in save.STARTERS:
                d[save.FLAGS + 8 * n] = 1
            with open(p, 'wb') as f:
                f.write(d)
            return 137
        how['started'](1)
        return 0

    def cli(self, *args, stdin=None):
        """-> (exit code, the last line)"""
        import io
        old = sys.stdout, sys.stdin
        sys.stdout, sys.stdin = io.StringIO(), io.StringIO(stdin or '')
        try:
            code = arena.main(list(args))
            self.lines = [json.loads(x) for x in sys.stdout.getvalue().splitlines()]
        finally:
            sys.stdout, sys.stdin = old
        for s in (arena.signal.SIGTERM, arena.signal.SIGHUP):
            arena.signal.signal(s, arena.signal.SIG_DFL)
        return code, self.lines[-1]

    def install(self):
        return self.cli('--setup-from-opensmash', self.tmp + '/OpenSmash', '--install-dir', self.root)

    def played(self):
        with open(self.root + '/current/build/work/' + host.GAME_EXE) as f:
            return f.read()

    def test_install_update_interrupted(self):
        self.assertEqual(self.cli('--os-status')[0], 40)
        code, last = self.install()
        self.assertEqual((code, last['result'], last['shaders_state'], self.played()), (0, 'installed', 'needed', 'a'), last)
        percents = [x['percent'] for x in self.lines if x['ev'] == 'progress' and x['percent'] is not None]
        self.assertEqual(percents, sorted(percents))
        # the shaders are a step of their own: stopped, then done; the save comes with them
        self.fail_at = 'shaders'
        self.assertEqual(self.cli('--action', 'prepare-shaders')[0], 130)
        self.assertEqual(self.cli('--os-status')[1]['shaders_state'], 'needed')
        self.fail_at = None
        self.assertEqual(self.cli('--action', 'prepare-shaders')[1]['result'], 'prepared')
        self.assertEqual(self.cli('--os-status')[1]['shaders_state'], 'ready')
        with open(save.save_file(self.root + '/data/saves'), 'rb') as f:
            d = f.read()
        self.assertTrue(all(d[save.FLAGS + 8 * n] == 1 for n in range(save.BASE_FIGHTERS)))
        self.assertEqual(self.install()[1]['result'], 'up_to_date')
        self.assertEqual(self.built, ['a'])
        inst.TREE = self.tree('b')
        self.fail_at = 'build'
        self.assertEqual(self.install()[0], 31)
        st = self.cli('--os-status')[1]
        self.assertTrue(st['ready'] and st['update_pending'] and st['shaders'], st)
        self.assertEqual(self.played(), 'a')
        os.makedirs(self.tmp + '/OpenSmash/dump/modules')       # DLC: a line the player wrote in the version's folder, one from OpenSmash Ultimate
        with open(self.tmp + '/OpenSmash/dump/modules/aoc.cfg', 'w') as f:
            f.write('1 01006A800016F001 v1\n2 01006A800016F002 v1\n')
        with open(self.root + '/current/build/config/dlc.txt', 'w') as f:
            f.write('01006A800016F001\n')
        self.assertEqual((self.cli('--play', '--offline')[1]['result']), 'played')
        inst.TREE = self.tree('c')                              # the interrupted one is of other sources: its space comes back at the start
        self.assertEqual(self.install()[0], 31)
        self.assertEqual((len(os.listdir(self.root + '/versions')), self.played()), (2, 'a'))
        self.fail_at = None
        code, last = self.install()
        self.assertEqual((code, last['result'], self.played()), (0, 'updated', 'c'), last)
        self.assertEqual(len(os.listdir(self.root + '/versions')), 1)
        self.assertFalse(os.path.lexists(self.root + '/pending'))
        for p in ('/current/build/config/dlc.txt', '/data/config/dlc.txt'):     # one file, for every version (the game reads the first)
            with open(self.root + p) as f:
                self.assertEqual(f.read(), '01006A800016F001\n0x002   # from OpenSmash Ultimate (01006A800016F002)\n')
        self.assertEqual(self.cli('--play')[1]['code'], 50)

    def test_repair_settings_uninstall(self):
        self.install()
        self.assertEqual(self.cli('--action', 'prepare-shaders')[1]['result'], 'prepared')      # (the first save is made with the shaders: --keep-saves below)
        os.remove(self.root + '/current/build/work/' + host.GAME_LIB)
        self.assertEqual(self.cli('--play', '--offline')[1]['action'], 'repair-files')
        self.assertEqual(self.cli('--action', 'repair-files')[1]['result'], 'repaired')
        self.assertEqual(self.cli('--action', 'repair-files')[1]['result'], 'ok')
        self.assertEqual(self.cli('--action', 'delete-shaders')[1]['result'], 'deleted')
        self.assertFalse(self.cli('--os-status')[1]['shaders'])
        with open(self.root + '/data/config/graphics.ini', 'wb') as f:
            f.write(b'; mine\r\nvolume = auto\r\nother = 1\r\n')
        last = self.cli('--settings-set', stdin='{"volume": 55, "fps": "maybe", "stage_bg": "black"}')[1]
        self.assertEqual((last['changed'], last['rejected'], last['follow_up']), (['volume', 'stage_bg'], [{'id': 'fps', 'why': 'not_a_bool'}], ['make-stages']))
        with open(self.root + '/data/config/graphics.ini', 'rb') as f:
            self.assertEqual(f.read(), b'; mine\r\nvolume = 55\r\nother = 1\r\n')
        self.assertEqual(self.cli('--settings-set', stdin='[]')[0], 2)
        with open(self.root + '/mine.txt', 'w') as f:
            f.write('x')
        self.assertEqual(self.cli('--uninstall', '--dry-run')[1]['not_arena_count'], 1)
        other = self.tmp + '/other place'                       # --install-dir: that one, never the remembered one instead
        self.assertEqual(self.cli('--uninstall', '--install-dir', other)[0], 40)
        shutil.copytree(self.root, other, symlinks=True)
        os.remove(other + '/mine.txt')
        self.assertEqual(self.cli('--os-status', '--install-dir', other)[1]['install_dir'], os.path.realpath(other))
        self.assertEqual(self.cli('--uninstall', '--install-dir', other)[0], 0)
        self.assertFalse(os.path.exists(other))
        self.assertTrue(self.cli('--os-status')[1]['installed'])
        self.assertTrue(os.path.isdir(self.root + '/versions'))
        self.assertEqual(self.cli('--uninstall', '--keep-saves')[0], 0)
        self.assertEqual(sorted(os.listdir(self.root)), ['data', 'mine.txt'])
        self.assertTrue(save.exists(self.root + '/data/saves'))
        self.assertEqual(self.cli('--os-status')[0], 40)

    def test_locks(self):
        self.install()
        other = subprocess.Popen([sys.executable, '-c', 'import fcntl,sys\nf=open(%r,"w")\nfcntl.flock(f,fcntl.LOCK_EX)\nprint(1,flush=True)\nsys.stdin.read()'
                                  % inst.lock('setup').path], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        other.stdout.readline()
        try:
            self.assertTrue(self.cli('--os-status')[1]['setup_running'])
            self.assertEqual([self.install()[0], self.cli('--play', '--offline')[0], self.cli('--uninstall')[0]], [3, 3, 3])
        finally:
            other.communicate()


class Moved(unittest.TestCase):
    def test_a_copy_works_on_itself(self):
        """SSBU-Arena of a copied or moved install, started as a program: its own folder, not the one install_path.txt remembers"""
        tmp = os.path.realpath(tempfile.mkdtemp(prefix='arena cli '))
        self.addCleanup(shutil.rmtree, tmp)
        first, copy, home = tmp + '/first', tmp + '/copy', tmp + '/home'
        tree = first + '/versions/v1'
        shutil.copytree(CLI, tree + '/tools/arena_cli', ignore=shutil.ignore_patterns('__pycache__'))
        shutil.copytree(os.path.join(REPO, 'scripts'), tree + '/scripts', ignore=shutil.ignore_patterns('__pycache__'))
        os.makedirs(tree + '/tools/nro')
        shutil.copy2(os.path.join(REPO, 'tools', 'nro', 'arc_file.py'), tree + '/tools/nro')          # (scripts/shared_gamedata.py's)
        inst.write_json(os.path.join(first, inst.MARK), {'format': 1})
        inst.Install(first).set_link('current', tree)
        inst.write_text(first + '/SSBU-Arena', setup_run.START.replace('%s', shlex.quote(sys.executable)))
        os.chmod(first + '/SSBU-Arena', 0o755)
        for d in (home + '/.local/share', home + '/Library/Application Support'):                  # (host.data_home, Linux and macOS)
            os.makedirs(d + '/SSBU Arena')
            with open(d + '/SSBU Arena/install_path.txt', 'w', encoding='utf-8') as f:
                f.write(first + '\n')
        shutil.copytree(first, copy, symlinks=True)
        env = dict(os.environ, HOME=home, XDG_DATA_HOME=home + '/.local/share')
        for root in (first, copy):
            r = subprocess.run([root + '/SSBU-Arena', '--os-status'], env=env, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)
            self.assertEqual((r.returncode, json.loads(r.stdout.splitlines()[-1])['install_dir']), (0, root), r.stderr)


class Refused(unittest.TestCase):
    def test_folders(self):
        d = os.path.join(REPO, 'tests')
        self.assertIn('inside OpenSmash', setup_run.bad_folder(d + '/x', d))
        self.assertIn('inside it', setup_run.bad_folder(REPO, d))
        self.assertIn('temporary', setup_run.bad_folder(tempfile.gettempdir() + '/x', d))
        self.assertIn('not empty', setup_run.bad_folder(CLI, d))
        self.assertIn('of its own', setup_run.bad_folder(os.path.expanduser('~'), d))


if __name__ == '__main__':
    unittest.main()
