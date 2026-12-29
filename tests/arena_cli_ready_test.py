#!/usr/bin/env python3
"""SSBU Arena's program ready in the download (tools/arena_cli/ready.py, scripts/make_release_posix.py's checks, scripts/setup.py
--runtime for Linux and macOS, scripts/make_cli_package.py), on every system: no game, no network, no compiler.
python tests/arena_cli_ready_test.py"""
import hashlib
import io
import json
import os
import shutil
import struct
import sys
import tarfile
import tempfile
import time
import types
import unittest
import zipfile

sys.dont_write_bytecode = True
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [os.path.join(REPO, 'tools', 'arena_cli'), os.path.join(REPO, 'scripts')]
if sys.platform == 'win32':
    sys.modules.setdefault('fcntl', types.ModuleType('fcntl'))                      # (proto.Lock's, not used here)

import arena                                                                        # noqa: E402
import host                                                                         # noqa: E402
import inst                                                                         # noqa: E402
import make_cli_package as mcp                                                      # noqa: E402
import make_release_posix as mrp                                                    # noqa: E402
import proto                                                                        # noqa: E402
import ready                                                                        # noqa: E402
import setup                                                                        # noqa: E402
import setup_run                                                                    # noqa: E402

GAME = 'ssbu_game_eh_o1.so'


def sha(b):
    return hashlib.sha256(b).hexdigest()


def put(path, data, mode='wb'):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, mode) as f:
        f.write(data)
    return path


def elf(needed, soname=None, rpath=None, glibc='2.35', more=b''):
    """a 64-bit ELF file with only what a loader is told"""
    names, at = b'\0', {}
    for s in list(needed) + [soname, rpath, 'libc.so.6', 'GLIBC_' + glibc]:
        if s and s not in at:
            at[s] = len(names)
            names += s.encode() + b'\0'
    dyn = b''.join(struct.pack('<2Q', t, at[s]) for t, s in [(1, n) for n in needed] + [(14, soname), (29, rpath)] if s) + bytes(16)
    ver = struct.pack('<2H3I', 1, 1, at['libc.so.6'], 16, 0) + struct.pack('<I2H2I', 0, 0, 2, at['GLIBC_' + glibc], 0)
    body, heads, off = b'', [bytes(64)], 64
    for kind, link, data in ((3, 0, names), (6, 1, dyn), (0x6ffffffe, 1, ver)):
        heads.append(struct.pack('<2I4Q2I2Q', 0, kind, 0, 0, off + len(body), len(data), link, 1, 1, 0))
        body += data
    head = b'\x7fELF\x02\x01\x01' + bytes(9) + struct.pack('<2HI3QI6H', 3, 62, 1, 0, 0, 64 + len(body), 0, 64, 56, 0, 64, len(heads), 0)
    return head + body + b''.join(heads) + more


def macho(needed, name=None, rpaths=(), oldest=(14, 4)):
    def text(cmd, s, head):
        s = s.encode() + b'\0'
        s += bytes(-(head + len(s)) % 8)
        return struct.pack('<3I', cmd, head + len(s), head) + bytes(head - 12) + s
    cmds = [text(0xc, n, 24) for n in needed] + ([text(0xd, name, 24)] if name else []) + [text(0x8000001c, r, 12) for r in rpaths]
    cmds.append(struct.pack('<6I', 0x32, 24, 1, oldest[0] << 16 | oldest[1] << 8, 0, 0))
    return struct.pack('<8I', 0xfeedfacf, 0x100000c, 0, 6, len(cmds), sum(map(len, cmds)), 0, 0) + b''.join(cmds)


class Temp(unittest.TestCase):
    def setUp(self):
        self.d = os.path.realpath(tempfile.mkdtemp(prefix='arena ready '))
        self.addCleanup(shutil.rmtree, self.d)

    def set(self, m, n, v):
        self.addCleanup(setattr, m, n, getattr(m, n))
        setattr(m, n, v)

    def stops(self, code, f, *a):
        with self.assertRaises(proto.Stop) as e:
            f(*a)
        self.assertEqual(e.exception.code, code)
        return str(e.exception)


class SeedList(Temp):
    """the Mac's pipeline list: tools/vk/seed_mac.py check"""
    def record(self, first=0x64 << 16 | 0x32 << 8, **change):
        """a draw's record; change: field name -> value, or (index, value)"""
        f = dict(first=first, has_fs=1, vh=0x1122334455667788, vkey=[0] * 4, vfo=0, vst=0, fh=0x99aabbccddeeff01, fkey=[0] * 4, ffo=0, fst=1, ids=[0, 0], chan=0xffffffff,
                 mask=0xffffffff, cfmt=[64] + [0] * 7, dfmt=130, b=[2, 1, 1, 2, 0, 0, 3, 0, 1, 0, 0, 0], blend=[5, 6, 2, 1, 1, 1, 0, 0] * 8,
                 vl=[16, 2, 2], loc=list(range(16)), fmt=[106] + [109] * 15, bind=[0] + [1] * 15, off=[12] + [0] * 15, div=[0, 1] + [0] * 15)
        for n, v in change.items():
            if isinstance(v, tuple):
                f[n][v[0]] = v[1]
            else:
                f[n] = v
        flat = [x for v in f.values() for x in (v if isinstance(v, list) else [v])]
        return struct.pack('<2I' + 'Q4IIi' * 2 + '4I8ii12B64B84I', *flat)

    def compute(self, first=0x64 << 16 | 0x64 << 8 | 1, st=5, rest=bytes(496)):
        return struct.pack('<2IQ4IIi', first, 0, 7, 0, 0, 0, 0, 0, st) + rest

    def check(self, *records, head=(0x44454553, 1, 464, 0), more=b''):
        return mrp.seed_mac.check(put(os.path.join(self.d, 'pipes_seed_mac.bin'), struct.pack('<4I', *head) + b''.join(records) + more))

    def test_good(self):
        self.assertEqual(len(self.record()), 536)
        plain = self.record(has_fs=0, fh=0, fst=0, dfmt=0, vfo=8, vl=[0, 0, 0], **{n: [0] * 16 for n in ('loc', 'fmt', 'bind', 'off')}, div=[0] * 17)
        self.assertEqual(self.check(self.compute(), self.record(), plain, self.record(0x64 << 16 | 0x46 << 8 | 2, dfmt=126)), [])
        own = os.path.join(REPO, 'tools', 'vk', 'pipes_seed_mac.bin')
        self.assertEqual(mrp.seed_mac.check(own), [])                   # the one that is shipped
        with open(own, 'rb') as f:
            self.assertGreater(len(f.read()), 16 + 536 * 1000)

    def test_bad_file(self):
        r = self.record()
        for bad in (self.check(), self.check(more=b'text'), self.check(r, more=b'\0'), self.check(r[:-1]), self.check(r, head=(0x44454553, 1, 128, 0)), self.check(r, head=(0x44454553, 2, 464, 0)),
                    self.check(r, head=(1, 1, 464, 0)), self.check(r, head=(0x44454553, 1, 464, 12)), mrp.seed_mac.check(put(os.path.join(self.d, 'short'), b'SEED'))):
            self.assertEqual(len(bad), 1, bad)
        for word, records in (('duplicate', (r, r)), ('duplicate', (r, self.record(0x64 << 16 | 0x32 << 8 | 2))), ('order', (self.record(vh=1, first=0x641402), self.record(vh=2))),
                              ('order', (self.record(vh=1), self.record(vh=2, first=0x643300)))):
            bad = self.check(*records)
            self.assertTrue(len(bad) == 1 and word in bad[0], (word, bad))
        self.assertIn('more not listed', self.check(*[bytes(536)] * 100)[-1])

    def test_bad_record(self):
        for change in (dict(first=0x643204), dict(first=0x1643200), dict(first=0x640000), dict(first=0x323300), dict(first=0x653200), dict(has_fs=2), dict(vh=0), dict(vst=1), dict(vkey=(2, 1)),
                       dict(vfo=0x10000), dict(fh=0), dict(fst=0), dict(fst=5), dict(fkey=(0, 7)), dict(ffo=1), dict(has_fs=0), dict(ids=(0, 1)), dict(ids=(1, 9)), dict(chan=0x2fffffff), dict(mask=2),
                       dict(cfmt=(0, 124)), dict(cfmt=(0, -1)), dict(cfmt=(0, 1000054000)), dict(cfmt=(1, 37)), dict(dfmt=64), dict(dfmt=131), dict(b=(0, 3)), dict(b=(1, 9)), dict(b=(2, 0)),
                       dict(b=(2, 3)), dict(b=(3, 3)), dict(b=(4, 2)), dict(b=(5, 2)), dict(b=(6, 16)), dict(b=(7, 2)), dict(b=(9, 1)), dict(b=(10, 1)), dict(b=(11, 1)), dict(blend=(0, 12)),
                       dict(blend=(59, 0x65)), dict(blend=(4, 6)), dict(blend=(6, 1)), dict(blend=(63, 1)), dict(vl=(0, 15)), dict(vl=(0, 0)), dict(vl=(1, 1)), dict(vl=(1, 3)), dict(vl=(1, 18)),
                       dict(vl=(2, 6)), dict(vl=(2, 0)), dict(loc=(3, 4)), dict(fmt=(0, 0)), dict(fmt=(9, 124)), dict(bind=(0, 2)), dict(off=(2, 2048)), dict(off=(5, 6)), dict(div=(0, 1)), dict(div=(1, 0)),
                       dict(div=(1, 17)), dict(div=(16, 1))):
            bad = self.check(self.record(**change))
            self.assertEqual(len(bad), 1, (change, bad))
        for r in (self.compute(st=0), self.compute(rest=bytes(495) + b'x'), self.compute(rest=b'x' + bytes(495)), self.compute(first=0x646405)):
            self.assertEqual(len(self.check(r)), 1)

    def test_no_byte_is_free(self):
        """how many values of each byte are taken: all 256 only in the two hashes and in two masks (16 outputs, 8 targets)"""
        r, free, most = bytearray(self.record()), [], 0
        for i in range(536):
            was, n = r[i], 0
            for v in range(256):
                r[i] = v
                n += not mrp.seed_mac.check_record(bytes(r))
            r[i] = was
            if n == 256:
                free.append(i)
            else:
                most = max(most, n)
        self.assertEqual(free, [*range(8, 16), 32, 33, *range(40, 48), 132])
        self.assertLess(most, 128)


class Audit(Temp):
    """what a package for players may hold"""
    def setUp(self):
        super().setUp()
        self.set(mrp.make_release, 'audit_skip', lambda p: [])
        self.set(mrp.make_release, 'audit_seed', lambda p: ([], ''))

    def package(self, target):
        d = os.path.join(self.d, target)
        os.makedirs(d)
        if target == 'linux':
            files = {mrp.EXE: elf([GAME, 'libGL.so.1', 'libm.so.6', 'libc.so.6'], rpath='$ORIGIN', more=b'/opt/homebrew/lib/'), 'ssbu_glslang.so': elf(['libc.so.6'], 'ssbu_glslang.so'),
                     'libopus.so.0': elf(['libm.so.6'], 'libopus.so.0', glibc='2.29'),
                     'liblz4.so': elf(['libc.so.6'], 'liblz4.so'), 'opt': elf(['libm.so.6', 'libc.so.6']), 'llc': elf(['libm.so.6', 'libc.so.6'])}
        else:
            lib, rp = '/usr/lib/libSystem.B.dylib', '@rpath/'
            files = {mrp.EXE: macho([lib, rp + 'ssbu_game_eh_o1.dylib', rp + 'libopus.0.dylib'], rpaths=['@executable_path']), mrp.ICD: b'{}'}
            files.update({n: macho([lib], rp + n) for n in ('ssbu_glslang.dylib', 'liblz4.dylib', 'libopus.0.dylib', 'libvulkan.1.dylib', 'libMoltenVK.dylib')})
        files.update({n: b'' for n in mrp.LISTS[target]})
        if target == 'macos':
            files[mrp.MAC_SEED] = struct.pack('<4I', 0x44454553, 1, 464, 0) + SeedList.record(self)
        files.update({'LICENSE-%s.txt' % n: b'x' for n in mrp.third_party(target)})
        for n, b in files.items():
            put(os.path.join(d, n), b)
        return d

    def test_good(self):
        for t in ('linux', 'macos'):
            self.assertEqual(mrp.audit(self.package(t), t, mine=('somebody', '/home/somebody')), [])

    def test_bad(self):
        for t, n, data, word in (
                ('linux', mrp.EXE, elf([GAME, 'libSDL3.so.0'], rpath='$ORIGIN'), 'libSDL3.so.0'),
                ('linux', mrp.EXE, elf([GAME], rpath='$ORIGIN', glibc='2.38'), '2.38'),
                ('linux', mrp.EXE, elf([GAME], rpath='/work/lib'), 'looks for its libraries'),
                ('linux', mrp.EXE, elf(['libc.so.6'], rpath='$ORIGIN'), 'does not ask for'),
                ('linux', 'libopus.so.0', elf([], more=b'\0/home/maria/x.c\0'), '/home/maria'),
                ('linux', 'libopus.so.0', elf([], more=b'\0/opt/homebrew/lib\0'), '/opt/homebrew'),
                ('linux', 'libopus.so.0', elf([], more=b'\0by Somebody.\0'), 'word of this computer'),
                ('linux', 'libopus.so.0', b'nothing', 'libopus.so.0'),
                ('linux', 'opt', elf(['libstdc++.so.6']), 'libstdc++.so.6'),
                ('linux', 'notes.bin', b'', 'nobody named'),
                ('macos', mrp.EXE, macho(['/opt/homebrew/lib/libSDL3.0.dylib', '@rpath/ssbu_game_eh_o1.dylib'], rpaths=['@executable_path']), 'libSDL3'),
                ('macos', 'libopus.0.dylib', macho([], '@rpath/libopus.0.dylib', oldest=(15, 0)), 'macOS 15.0'),
                ('macos', 'pipes_seed_mac.bin', b'anything', 'pipes_seed_mac.bin'),
                ('linux', 'pipes_seed_mac.bin', b'', 'nobody named'),
                ('macos', 'ssbu_glslang.dylib', elf([]), 'Mach-O')):
            d = self.package(t)
            put(os.path.join(d, n), data)
            bad = mrp.audit(d, t, mine=('somebody',))
            self.assertTrue(bad and any(word in b for b in bad), (n, word, bad))
            shutil.rmtree(d)
        d = self.package('linux')
        os.remove(os.path.join(d, 'LICENSE-FFmpeg.txt')), os.remove(os.path.join(d, 'libopus.so.0'))
        bad = mrp.audit(d, 'linux')
        self.assertTrue(any('FFmpeg' in b for b in bad) and any('libopus.so.0 is missing' in b for b in bad), bad)
        for t in ('linux', 'macos'):                                    # the shader lists cannot be forgotten
            for n in mrp.LISTS[t]:
                shutil.rmtree(os.path.join(self.d, t), ignore_errors=True)
                d = self.package(t)
                os.remove(os.path.join(d, n))
                self.assertTrue(any(n + ' is missing' in b for b in mrp.audit(d, t)), n)
        d = os.path.join(self.d, 'windows')
        os.makedirs(d)
        bad = mrp.make_release.audit_package(d, [])
        self.assertTrue(all(any(n + ' is missing' in b for b in bad) for n in mrp.make_release.LISTS), bad)

    def test_text(self):
        t = mrp.third_party_text('macos')
        for n in ('FFmpeg 8', 'LGPL-2.1', 'MoltenVK', 'SHA-256'):
            self.assertIn(n, t)
        self.assertNotIn('MoltenVK', mrp.third_party_text('linux'))


class Runtime(Temp):
    """scripts/setup.py --runtime takes the package of its own system and of its own sources only"""
    def setUp(self):
        super().setUp()
        self.files = {'ssbu_native': b'program', 'ssbu_glslang.so': b'shim'}
        self.m = {'target': 'linux', 'source_commit': '', 'game_data_version': setup.game_data_version(), 'tree_files': setup.tree_files(),
                  'files': {n: {'sha256': sha(b), 'size': len(b)} for n, b in self.files.items()}}

    def load(self, linux=True, mac=False, change=None, **manifest):
        d = tempfile.mkdtemp(dir=self.d)
        for n, b in dict(self.files, **(change or {})).items():
            put(os.path.join(d, n), b)
        put(os.path.join(d, 'manifest.json'), json.dumps(dict(self.m, **manifest)).encode())
        cx = types.SimpleNamespace(linux=linux, mac=mac, posix=linux or mac, build=self.d, a=types.SimpleNamespace(runtime_any_tree=False), runtime_dir=None)
        setup.load_runtime(cx, d)
        return cx.runtime_dir == d

    def refused(self, word, **kw):
        with self.assertRaises(setup.Fail) as e:
            self.load(**kw)
        self.assertIn(word, str(e.exception))

    def test_it(self):
        self.assertTrue(self.load())
        self.refused('for linux, this build is for macos', linux=False, mac=True)
        self.refused('for linux, this build is for windows', linux=False)
        self.refused('missing or damaged', change={'ssbu_native': b'other'})
        self.refused('runtime/new.c', tree_files=dict(self.m['tree_files'], **{'runtime/new.c': '0' * 64}))
        self.refused('ssbu_glslang.so is not in it', files={'ssbu_native': self.m['files']['ssbu_native']})


class Loading(Temp):
    """Kirby on the loading screen: made on the player's computer, never a reason to stop, delay or repair an install"""
    def setUp(self):
        super().setUp()
        self.sr, self.said, self.asked = setup_run, [], []
        self.root = os.path.join(self.d, 'SSBU Arena')
        put(os.path.join(self.root, inst.MARK), b'{}')
        self.it = self.version('new')
        self.tools = type('T', (), dict(python='python', env=lambda s: {}))()
        self.set(inst, 'run', self.run_it)
        self.how = 'made'

    def version(self, name):
        tree = os.path.join(self.root, 'versions', name)
        os.makedirs(os.path.join(tree, 'build', 'work'))
        return inst.Install(self.root, tree)

    def run_it(self, cmd, line, env=None, cwd=None, nice=0, until=None):
        self.asked.append(cmd)
        if self.how == 'made':
            put(os.path.join(cmd[cmd.index('--out') + 1], 'loading_kirby.png'), b'picture')
        elif self.how == 'offline':
            line('Kirby loading animation: not made this time')
        elif self.how == 'hangs':
            while not until():
                time.sleep(0.01)
        else:
            raise OSError('no such program')
        return 0

    def make(self, limit=30, fail=None):
        self.set(self.sr.LoadingPicture, 'LIMIT', limit)
        t0 = time.time()
        with self.sr.LoadingPicture(self.it, self.tools, self.said.append, 0):
            if fail:
                raise fail
        self.assertLess(time.time() - t0, 5)
        p = os.path.join(self.it.work, 'loading_kirby.png')
        self.assertEqual(os.listdir(self.it.build), ['work'])                      # nothing half made stays
        return os.path.isfile(p)

    def test_made_once(self):
        self.assertTrue(self.make())
        self.assertTrue(self.make())
        self.assertEqual((len(self.asked), self.said), (1, []))

    def test_not_made(self):
        for how, limit in (('offline', 30), ('hangs', 0.1), ('no program', 30)):
            self.how, self.said = how, []
            self.assertFalse(self.make(limit), how)
            self.assertEqual(len(self.said), 1, how)
            self.assertIn('not made', self.said[0])
        self.how = 'made'                                                          # the next repair or update
        self.assertTrue(self.make())

    def test_a_setup_that_stops(self):
        self.how = 'hangs'
        with self.assertRaises(proto.Stop):
            self.make(fail=proto.Stop(31, 'the build stopped'))

    def test_update_takes_the_played_one(self):
        old = self.version('old')
        put(os.path.join(old.work, 'loading_kirby.png'), b'the old one')
        self.set(inst.Install, 'link', lambda s, name: old.tree)
        self.assertTrue(self.make())
        self.assertEqual(self.asked, [])

    def test_no_fault_of_the_install(self):
        self.assertTrue(self.make())
        self.it.write_list()
        os.remove(os.path.join(self.it.work, 'loading_kirby.png'))
        self.assertEqual(self.it.check_files(full=True), [])
        with open(os.path.join(self.it.build, 'files.sha256'), encoding='utf-8') as f:
            self.assertNotIn('loading_kirby', f.read())

    def test_check_and_repair_makes_it(self):
        """the settings' Check and repair with nothing else to mend: the picture alone is made, the answer stays ok"""
        self.set(setup_run, 'Tools', lambda it, folder: self.tools)
        self.set(inst.Install, 'ready', lambda s: True)
        self.set(inst.Install, 'menu_missing', lambda s: None)
        self.it.write_list()
        out = types.SimpleNamespace(progress=lambda *a, **k: None, info=self.said.append, note=self.said.append)
        a = types.SimpleNamespace(full=False, tools=None)
        p = os.path.join(self.it.work, 'loading_kirby.png')
        for how, there in (('offline', False), ('made', True), ('made', True)):
            self.how = how
            self.assertEqual(arena.repair_files(a, self.it, out), ('ok', {'files': 0}))
            self.assertEqual(os.path.isfile(p), there, how)
        self.assertEqual((len(self.asked), len(self.said)), (2, 1))

    def test_script_leaves_the_sources_alone(self):
        """--out: nothing is written into the sources (a version's name is made from them)"""
        with open(os.path.join(REPO, 'tools', 'ui', 'loading_inhale.py'), encoding='utf-8') as f:
            s = f.read()
        self.assertIn("(a.out or REPO / 'media/sources') / 'KirbyInhale.gif'", s)
        self.assertIn('if not a.out:\n        write_meta(source)', s)


class Ready(Temp):
    def setUp(self):
        super().setUp()
        self.os, self.root, self.said = os.path.join(self.d, 'OpenSmash'), os.path.join(self.d, 'SSBU Arena'), []
        os.makedirs(self.os), os.makedirs(self.root)
        self.tree = os.path.join(self.d, 'src')
        self.set(inst, 'TREE', self.tree), self.set(host, 'TARGET', 'linux'), self.set(host, 'MAC', False), self.set(host, 'LINUX', True)
        self.set(host, 'system_llvm', lambda bundled: None)
        self.set(host, 'clang_major', lambda p: 23 if os.path.isfile(p) else 0)
        self.manifest('linux')
        old = os.environ.pop('SSBU_ARENA_TOOLS', None)
        if old:
            self.addCleanup(os.environ.__setitem__, 'SSBU_ARENA_TOOLS', old)

    def manifest(self, target):
        put(os.path.join(self.tree, 'prebuilt', 'manifest.json'), json.dumps({'target': target, 'llvm': '23.1.8'}).encode())

    def kit(self, root):
        d = os.path.join(root, 'deps', 'linux-kit')
        put(os.path.join(d, 'llvm', 'bin', 'clang'), b''), put(os.path.join(d, 'version.txt'), b'test1')
        return d

    def test_folder(self):
        self.assertEqual(ready.folder(), os.path.join(self.tree, 'prebuilt'))
        self.manifest('macos')
        self.assertIn('for macos', self.stops(21, ready.folder))
        shutil.rmtree(os.path.join(self.tree, 'prebuilt'))
        self.assertIsNone(ready.folder())

    def test_compiler(self):
        find = lambda: ready.compiler(self.os, self.root)                           # noqa: E731
        before = sorted(os.listdir(self.root))
        self.assertEqual(find(), ('download', ready.KIT_FILE))
        self.assertRegex(' '.join(ready.KIT_FILE), r'^https://github\.com/\S+\.tar\.xz [0-9a-f]{64}$')
        ours = self.kit(self.root)
        self.assertEqual(find(), ('kit', ours))
        theirs = self.kit(self.os)
        self.assertEqual(find(), ('kit', theirs))
        host.clang_major = lambda p: 24                                               # a later kit of OpenSmash's: opt and llc would not go with it
        self.assertEqual(find()[0], 'download')
        host.system_llvm = lambda bundled: '/usr/lib/llvm-20/bin' if bundled == 23 else None
        self.assertEqual(find(), ('system', '/usr/lib/llvm-20/bin'))
        self.assertEqual(before, [])
        self.assertEqual(sorted(os.listdir(self.root)), ['deps'])                    # (the test's kit: looking writes nothing)
        host.MAC, why = True, ["Apple's Command Line Tools are not installed"]
        self.set(host, 'mac_compiler_missing', lambda: why[0])
        self.assertIn('xcode-select --install', self.stops(21, find))
        why[0] = None
        self.assertEqual(find(), ('mac', None))

    def test_wrapper(self):
        note = self.said.append
        self.assertIsNone(ready.llvm(('mac', None), self.root, note, None))
        self.assertEqual(ready.llvm(('system', '/usr/lib/llvm-20/bin'), self.root, note, None), '/usr/lib/llvm-20')
        kit = self.kit(self.os)
        d = ready.llvm(('kit', kit), self.root, note, None)
        self.assertEqual(d, os.path.join(self.root, 'deps', 'llvm'))
        with open(os.path.join(d, 'bin', 'clang')) as f:
            t = f.read()
        self.assertTrue(t.startswith('#!/bin/sh\nexec ') and '--sysroot=' in t and '-fuse-ld=lld' in t and t.endswith('"$@"\n'), t)
        if os.name == 'posix':
            self.assertTrue(os.access(os.path.join(d, 'bin', 'clang'), os.X_OK))

    def test_download(self):
        b = io.BytesIO()
        with tarfile.open(fileobj=b, mode='w:xz') as t:
            for n in ('linux-kit/llvm/bin/clang', 'linux-kit/version.txt'):
                e = tarfile.TarInfo(n)
                e.size = 5
                t.addfile(e, io.BytesIO(b'test1'))
        data = b.getvalue()

        class Answer(io.BytesIO):
            headers = {'Content-Length': str(len(data))}
        self.set(ready.urllib.request, 'urlopen', lambda url, timeout: Answer(data))
        self.assertIn('not downloaded whole', self.stops(21, ready.get_kit, ('https://x/k', 'b' * 64), self.root, self.said.append, self.said.append))
        self.assertFalse(os.path.exists(os.path.join(self.root, 'deps', 'linux-kit')))
        self.assertEqual(ready.get_kit(('https://x/k', sha(data)), self.root, self.said.append, self.said.append), os.path.join(self.root, 'deps', 'linux-kit'))
        self.assertEqual(os.listdir(os.path.join(self.root, 'deps')), ['linux-kit'])

        def gone(url, timeout):
            raise OSError('no network')
        ready.urllib.request.urlopen = gone
        self.assertIn('internet', self.stops(21, ready.get_kit, ('https://x/k', sha(data)), self.root, self.said.append, self.said.append))

    def test_no_network(self):
        def gone(rq, timeout):
            raise OSError('no network')
        self.set(ready.urllib.request, 'urlopen', gone)
        self.assertIn('Nothing was written', self.stops(21, ready.kit_reachable, ('https://x/k', 'b' * 64), self.root))
        self.assertFalse(os.path.exists(os.path.join(self.root, 'deps')))

    def test_packages(self):
        it = types.SimpleNamespace(mark={}, path=lambda *p: os.path.join(self.root, *p))
        tools = setup_run.Tools(it, None)
        to = os.path.join(self.root, 'deps', 'python')
        self.assertEqual((tools.python, tools.folder, tools.env()['PYTHONPATH']), (sys.executable, None, to))
        self.assertEqual(tools.options('/v/1'), ['--runtime', os.path.join('/v/1', 'prebuilt')])
        tools.llvm = '/k'
        self.assertEqual(tools.options('/v/1')[2:], ['--llvm', '/k'])
        self.set(ready, 'PACKAGES', (('json', 'numpy'), ('arena_ready_test_a.b', 'zstandard'), ('arena_ready_test_c', 'Pillow')))
        ran, does = [], [True]

        def run(cmd, line, env=None, **_kw):
            with open(cmd[-1]) as f:
                ran.append((cmd, f.read()))
            if does[0]:
                put(os.path.join(to, 'arena_ready_test_a', 'b.py'), b''), put(os.path.join(to, 'arena_ready_test_c.py'), b'')
            return 0 if does[0] else 1
        self.set(inst, 'run', run)
        does[0] = False
        self.assertIn('zstandard, Pillow', self.stops(21, tools.fetch, '/v/1', self.said.append))
        does[0] = True
        tools.fetch('/v/1', self.said.append)
        tools.fetch('/v/1', self.said.append)                                       # they are there: nothing is run
        self.assertEqual(len(ran), 2)
        cmd, text = ran[1]
        self.assertEqual((cmd[0], '--require-hashes' in cmd, cmd[cmd.index('--target') + 1]), (sys.executable, True, to))
        self.assertTrue('zstandard==' in text and 'Pillow==' in text and '--hash=sha256:' in text and 'numpy' not in text and 'pycryptodome' not in text, text)
        self.assertEqual(os.listdir(os.path.dirname(to)), ['python'])

    def test_lz4(self):
        """lz4 is the download's own: never asked of pip, in the place of a half one, and an error that says what is wrong"""
        to = os.path.join(self.root, 'deps', 'python')
        lib = 'liblz4' + host.LIB_EXT
        self.set(inst, 'TREE', self.tree)
        self.set(inst, 'run', lambda *_a, **_k: self.fail('pip was run'))
        block = os.path.join(to, 'lz4', 'block.py')
        self.set(ready, 'missing', lambda _p, _e: [] if os.path.isfile(block) else ['lz4'])
        self.assertIn(lib, self.stops(21, ready.packages, 'py', {}, to, self.said.append))      # a download without it
        put(os.path.join(self.tree, 'prebuilt', lib), b'the library')
        put(os.path.join(to, 'lz4', '_version.so'), b'half of another'), put(os.path.join(to, 'lz4.part', 'x'), b'')
        ready.packages('py', {}, to, self.said.append)
        ready.packages('py', {}, to, self.said.append)
        self.assertEqual((os.listdir(to), sorted(os.listdir(os.path.dirname(block)))), (['lz4'], sorted(['__init__.py', 'block.py', lib])))
        self.set(ready, 'missing', lambda _p, _e: ['lz4', 'numpy'])
        self.assertIn('does not load', self.stops(21, ready.packages, 'py', {}, to, self.said.append))
        self.assertNotIn('lz4', ready.pins([p for _m, p in ready.PACKAGES]))

    def test_pins(self):
        for _m, name in ready.PACKAGES:
            if name == 'lz4':
                continue
            t = ready.pins([name])
            self.assertRegex(t, r'^%s==[\d.]+( ; python_version (<|>=) "3\.\d+")? \\\n' % name)
            for part in t.split(name + '==')[1:]:
                self.assertRegex(part, r'(\\\n    --hash=sha256:[0-9a-f]{64} ?)+\n$')

    def test_tools_given(self):
        kit = os.path.join(self.d, 'tools')
        put(os.path.join(kit, 'kit.json'), b'{"python": "py"}')
        it = types.SimpleNamespace(mark={}, path=lambda *p: os.path.join(self.root, *p))
        t = setup_run.Tools(it, kit)
        self.assertEqual((t.ready, t.python, t.options('/v')), (None, os.path.join(kit, 'py'), []))

    def test_self_tests(self):
        """the game's two self-tests of an install are run, with what the game needs; one that cannot be run is a failure"""
        ran = []

        def game(cmd, line, env, cwd, **how):
            ran.append((cmd[2], cwd, sorted(n for n in env if n.endswith('_SELFTEST')), env.get('VK_DRIVER_FILES')))
            line('=== self-test: 9 passed, 0 failed' if 'SSBU_CXXRT_SELFTEST' in env else 'pad 9/9')
            return 0
        host.MAC = True
        self.set(inst, 'run', game)
        self.set(host, 'open_files', lambda: None)
        icd = put(os.path.join(self.d, 'work', 'MoltenVK_icd.json'), b'{}')
        it = types.SimpleNamespace(build=self.d, dump=self.d, work=os.path.join(self.d, 'work'), exe='exe', main_elf='elf')
        said, env = [], {n: v for n, v in os.environ.items() if not n.startswith('VK_')}
        c = setup_run.DeferredChecks(it, types.SimpleNamespace(env=lambda: dict(env)), said.append)
        c.run()
        self.assertEqual((c.why, len(said)), (None, 2))
        self.assertEqual(ran, [('5', it.work, ['SSBU_PAD_SELFTEST'], icd), ('5', it.work, ['SSBU_CXXRT_SELFTEST'], icd)])
        del it.work
        c.run()
        self.assertIn('could not be run', c.why)

    def test_moltenvk(self):
        host.MAC = True
        icd, env = put(os.path.join(self.d, 'MoltenVK_icd.json'), b'{}'), {}
        host.game_env(env, self.d)
        self.assertEqual(env, {'VK_DRIVER_FILES': icd})


class Shaders(Temp):
    """the preparation before Play: what the launcher is told, and that nothing asks for a game's start"""
    def setUp(self):
        super().setUp()
        self.it = it = inst.Install(self.d, os.path.join(self.d, 'versions', 'a'))
        self.set(host, 'gpu_key', lambda: self.card)
        self.card, self.codes, self.starts = 'card', [], 0
        os.makedirs(it.work, exist_ok=True)
        with open(it.exe, 'w') as f:
            f.write('game')
        it.start = self.game
        it.game_env = lambda show, **more: dict(more)
        self.set(inst.settings.Settings, 'before_play', lambda s: None)

    def game(self, env, line, **how):
        self.starts += 1
        self.assertEqual(env['SSBU_PREPARE_ONLY'], '1')
        line('##prep {"state":"running","phase":"data","pct":4,"eta":3,"done":0,"total":100,"files":0,"nfiles":9}')
        code = self.codes.pop(0)
        if code == 0:
            os.makedirs(self.it.shader_cache(), exist_ok=True)
            open(os.path.join(self.it.shader_cache(), 'prepared_v7.txt'), 'w').close()
        return code

    def prepare(self, *codes):
        self.codes, said = list(codes), []
        return self.it.prepare_shaders(lambda *a: said.append(a), lambda s: None), said

    def test_states(self):
        it = self.it
        self.assertEqual(it.shaders_state(), 'needed')
        done, said = self.prepare(1, 0)                                  # one failure is tried again
        self.assertEqual((done, it.shaders_state(), said[0]), ('prepared', 'ready', (4, 3, '0/9')))
        self.card = 'another driver'
        self.assertEqual(it.shaders_state(), 'needed')
        self.assertIn('exit code 1', self.stops(41, self.prepare, 1, 1))
        self.assertEqual(it.shaders_state(), 'failed')
        self.card = 'a third'                                            # what failed was that driver's
        self.assertEqual((it.shaders_state(), self.prepare(3)[0], it.shaders_state()), ('needed', 'not_supported', 'not_supported'))
        self.assertEqual(self.prepare(0)[0], 'prepared')
        for name in ('pipes_seed_mac.bin' if host.MAC else 'pipes_seed.bin', inst.SKIP_LIST):
            with open(os.path.join(it.work, name), 'w') as f:
                f.write('a new list')
            self.assertEqual(it.shaders_state(), 'needed', name)
            self.prepare(0)
        starts = self.starts
        self.assertEqual((it.shaders_state(), self.prepare()[0], self.starts), ('ready', 'prepared', starts))
        inst.shutil.rmtree(it.shader_cache())
        self.assertEqual(it.shaders_state(), 'needed')

    def test_workers(self):
        """five on Linux with 4 cores or fewer, else one a core, 16 at most; the variable wins"""
        seen, game = [], self.it.start
        self.it.start = lambda env, line, **how: (seen.append(env['SSBU_VK_WORKERS']), game(env, line, **how))[1]
        for mac, cores, given, want in ((False, 2, '', '5'), (False, 4, '', '5'), (False, 6, '', '6'), (False, 32, '', '16'), (True, 4, '', '4'), (False, 4, '3', '3')):
            self.set(host, 'MAC', mac)
            self.set(os, 'cpu_count', lambda: cores)
            self.set(os, 'environ', dict(os.environ, SSBU_VK_WORKERS=given))
            self.card = 'card %d %s %s' % (cores, mac, given)
            self.prepare(0)
            self.assertEqual(seen[-1], want, (mac, cores, given))

    def test_time_left(self):
        def game(env, line, **how):
            os.makedirs(self.it.shader_cache(), exist_ok=True)
            for eta in ('-1', '0', '540', '30'):
                line('##prep {"state":"running","phase":"shaders","pct":50,"eta":%s,"done":5,"total":10}' % eta)
            line('##prep {"state":"running","phase":"shaders","pct":50,"done":5,"total":10}')
            return 0
        self.it.start = game
        self.assertEqual([a[1] for a in self.prepare()[1]], [None, None, 540, 30, None])


class Window(Temp):
    """the name and the icon a desktop shows for the game's window"""
    def setUp(self):
        super().setUp()
        self.root, self.said = os.path.join(self.d, 'SSBU $Arena 100%'), []
        self.tree = os.path.join(self.root, 'versions', 'v1')
        work = os.path.join(self.tree, 'build', 'work')
        self.png = {px: b'\x89PNG' + bytes([px & 255]) * px for px in (16, 32, 64, 128, 256)}
        at, table, body = 6 + 16 * len(self.png), b'', b''
        for px, d in self.png.items():
            table += struct.pack('<BB6xII', px & 255, px & 255, len(d), at + len(body))
            body += d
        put(os.path.join(self.tree, 'media', 'arena.ico'), struct.pack('<3H', 0, 1, len(self.png)) + table + body)
        for n in (host.GAME_EXE, 'libopus.0.dylib', 'prog_skip.bin'):
            put(os.path.join(work, n), b'x')
        self.it = types.SimpleNamespace(tree=self.tree, build=os.path.join(self.tree, 'build'), exe=os.path.join(work, host.GAME_EXE), path=lambda *p: os.path.join(self.root, *p))
        self.set(host, 'data_home', lambda: os.path.join(self.d, 'share'))
        self.set(host, 'LIB_EXT', '.dylib')

    def test_logs(self):
        """the game's logs are reached from SSBU Arena's folder of logs, by a link that is made once"""
        made = []
        it = types.SimpleNamespace(path=lambda *p: os.path.join(self.root, *p))
        self.set(inst.os, 'symlink', lambda to, link: made.append((to, link)))
        inst.Install.show_logs(it)
        self.assertEqual(made, [(os.path.join('..', 'current', 'build', 'logs'), os.path.join(self.root, 'logs', 'game'))])
        put(os.path.join(self.root, 'logs', 'game'), b'')
        inst.Install.show_logs(it)
        self.assertEqual(len(made), 1)

        def no(*_a):
            raise OSError('no links here')
        os.unlink(os.path.join(self.root, 'logs', 'game'))
        self.set(inst.os, 'symlink', no)
        inst.Install.show_logs(it)

    def test_mac(self):
        links = {}
        self.set(host, 'MAC', True)
        self.set(host.os, 'symlink', lambda to, link: links.__setitem__(os.path.basename(link), os.path.normpath(os.path.join(os.path.dirname(link), to))))
        env = {}
        exe = host.window(self.it, '0.2.95', env, self.said.append)
        app = os.path.join(self.tree, 'build', 'SSBU Arena.app', 'Contents')
        self.assertEqual((exe, env, self.said), (os.path.join(app, 'MacOS', host.GAME_EXE), {}, []))
        work = os.path.dirname(self.it.exe)
        self.assertEqual(links, {n: os.path.normpath(os.path.join(work, n)) for n in (host.GAME_EXE, 'libopus.0.dylib')})
        with open(os.path.join(app, 'Info.plist'), 'rb') as f:
            info = host.plistlib.load(f)
        self.assertEqual((info['CFBundleName'], info['CFBundleExecutable'], info['CFBundleShortVersionString'], info['CFBundleIconFile']), ('SSBU Arena', host.GAME_EXE, '0.2.95', 'arena'))
        with open(os.path.join(app, 'Resources', 'arena.icns'), 'rb') as f:
            d = f.read()
        self.assertEqual(struct.unpack_from('>4sI', d), (b'icns', len(d)))
        at, found = 8, []
        while at < len(d):
            kind, size = struct.unpack_from('>4sI', d, at)
            found.append((kind, d[at + 8:at + size]))
            at += size
        self.assertEqual(found, [(b'ic11', self.png[32]), (b'ic12', self.png[64]), (b'ic07', self.png[128]), (b'ic08', self.png[256])])

    def test_linux(self):
        self.set(host, 'MAC', False)
        env = {}
        self.assertEqual(host.window(self.it, '0.2.95', env, self.said.append), self.it.exe)
        self.assertEqual((env['SDL_APP_ID'], self.said), ('ssbu-arena', []))
        with open(host.desktop_file(), encoding='utf-8') as f:
            lines = f.read().splitlines()
        icon = os.path.join(self.root, 'deps', 'ssbu-arena.png')
        self.assertEqual(lines[0], '[Desktop Entry]')
        for want in ('Name=SSBU Arena', 'StartupWMClass=ssbu-arena', 'NoDisplay=true', 'Icon=' + icon.replace('\\', '\\\\')):
            self.assertIn(want, lines)
        self.assertIn('\\\\$Arena 100%%', [x for x in lines if x.startswith('Exec=')][0])
        with open(icon, 'rb') as f:
            self.assertEqual(f.read(), self.png[256])
        when = os.stat(icon).st_mtime_ns
        host.window(self.it, '0.2.95', env, self.said.append)
        self.assertEqual(os.stat(icon).st_mtime_ns, when)                  # (written once)
        host.forget_window(self.root + ' 2')
        self.assertTrue(os.path.isfile(host.desktop_file()))                # another install's
        host.forget_window(self.root)
        self.assertFalse(os.path.exists(host.desktop_file()))
        host.forget_window(self.root)

    def test_without(self):
        """no icon file, no place to write: the game starts all the same"""
        os.remove(os.path.join(self.tree, 'media', 'arena.ico'))
        self.set(host, 'MAC', False)
        self.assertEqual(host.window(self.it, '1', {}, self.said.append), self.it.exe)
        put(os.path.join(self.d, 'file'), b'')
        self.set(host, 'data_home', lambda: os.path.join(self.d, 'file'))
        self.assertEqual(host.window(self.it, '1', {}, self.said.append), self.it.exe)
        self.assertEqual(len(self.said), 1)

    def test_processes(self):
        it = inst.Install(self.root)
        base = it.path('versions') + '/'
        self.set(host, 'processes', lambda: [(1, base + 'v1/build/work/' + host.GAME_EXE), (2, base + 'v1/build/SSBU Arena.app/Contents/MacOS/' + host.GAME_EXE), (3, base + 'v1/prebuilt/' + host.GAME_EXE),
                                             (4, '/elsewhere/versions/v1/build/work/' + host.GAME_EXE), (5, base + 'v1/build/work/other')])
        self.assertEqual(it.game_pids(), [1, 2])


class Package(Temp):
    """scripts/make_cli_package.py: one archive per system"""
    def runtime(self, target, **change):
        files = {'ssbu_native': b'program', 'README.txt': b'x'}
        rel = 'runtime/net_region.h'
        m = {'target': target, 'files': {n: {'sha256': sha(b)} for n, b in files.items()}, 'tree_files': {rel: setup.tree_files()[rel]}}
        m.update(change)
        p = os.path.join(self.d, '%s-%d.zip' % (target, len(os.listdir(self.d))))
        with zipfile.ZipFile(p, 'w') as z:
            for n, b in files.items():
                z.writestr(n, b)
            z.writestr('manifest.json', json.dumps(m))
        return p

    def test_it(self):
        good = {n: d for m, d in mcp.sources('HEAD') for n in [m.name] if n == 'runtime/net_region.h'}
        self.assertEqual(sha(good['runtime/net_region.h'].replace(b'\r\n', b'\n')), setup.tree_files()['runtime/net_region.h'])
        out = os.path.join(self.d, 'out')
        paths, cli = mcp.make(out, 'HEAD', mcp.systems(['linux=' + self.runtime('linux'), 'macos=' + self.runtime('macos')]))
        self.assertEqual((sorted(cli), len(set(paths))), (['linux', 'macos'], 2))
        for p, (system, e) in zip(paths, cli.items()):
            self.assertIn(system, os.path.basename(p))
            with open(p, 'rb') as f:
                self.assertEqual((e['file'], e['sha256']), (os.path.basename(p), sha(f.read())))
            with tarfile.open(p) as t:
                self.assertEqual(json.load(t.extractfile('prebuilt/manifest.json'))['target'], system)
                self.assertEqual((t.getmember('prebuilt/ssbu_native').mode, t.getmember('prebuilt/README.txt').mode), (0o755, 0o644))
                self.assertTrue(t.getmember('tools/arena_cli/ready.py').isfile())
                self.assertIn('commit', json.load(t.extractfile('version.json')))
        self.assertEqual(sorted(mcp.make(out, 'HEAD', {'linux': self.runtime('linux')})[1]), ['linux'])
        for args, word in ((('macos', self.runtime('linux')), 'is for linux'), (('linux', self.runtime('linux', tree_files={'runtime/net_region.h': '0' * 64})), 'other sources'),
                           (('linux', self.runtime('linux', files={'ssbu_native': {'sha256': sha(b'program')}})), 'are not the ones'),
                           (('linux', self.runtime('linux', files={'ssbu_native': {'sha256': sha(b'')}, 'README.txt': {'sha256': sha(b'x')}})), 'not what manifest')):
            with self.assertRaises(SystemExit) as e:
                mcp.make(out, 'HEAD', dict([args]))
            self.assertIn(word, str(e.exception))
        for bad in (['windows=x'], ['macos'], ['macos=/not/there']):
            self.assertRaises(SystemExit, mcp.systems, bad)


if __name__ == '__main__':
    unittest.main()
