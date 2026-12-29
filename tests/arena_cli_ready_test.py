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
import types
import unittest
import zipfile

sys.dont_write_bytecode = True
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [os.path.join(REPO, 'tools', 'arena_cli'), os.path.join(REPO, 'scripts')]
if sys.platform == 'win32':
    sys.modules.setdefault('fcntl', types.ModuleType('fcntl'))                      # (proto.Lock's, not used here)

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


class Audit(Temp):
    """what a package for players may hold"""
    def setUp(self):
        super().setUp()
        self.set(mrp.make_release, 'audit_skip', lambda p: [])
        self.set(mrp.make_release, 'audit_seed', lambda p: ([], None))

    def package(self, target):
        d = os.path.join(self.d, target)
        os.makedirs(d)
        if target == 'linux':
            files = {mrp.EXE: elf([GAME, 'libGL.so.1', 'libm.so.6', 'libc.so.6'], rpath='$ORIGIN', more=b'/opt/homebrew/lib/'), 'ssbu_glslang.so': elf(['libc.so.6'], 'ssbu_glslang.so'),
                     'libopus.so.0': elf(['libm.so.6'], 'libopus.so.0', glibc='2.29'),
                     'opt': elf(['libm.so.6', 'libc.so.6']), 'llc': elf(['libm.so.6', 'libc.so.6'])}
        else:
            lib, rp = '/usr/lib/libSystem.B.dylib', '@rpath/'
            files = {mrp.EXE: macho([lib, rp + 'ssbu_game_eh_o1.dylib', rp + 'libopus.0.dylib'], rpaths=['@executable_path']), mrp.ICD: b'{}'}
            files.update({n: macho([lib], rp + n) for n in ('ssbu_glslang.dylib', 'libopus.0.dylib', 'libvulkan.1.dylib', 'libMoltenVK.dylib')})
        files[mrp.make_release.SKIP] = b''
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

    def test_packages(self):
        it = types.SimpleNamespace(mark={}, path=lambda *p: os.path.join(self.root, *p))
        tools = setup_run.Tools(it, None)
        to = os.path.join(self.root, 'deps', 'python')
        self.assertEqual((tools.python, tools.folder, tools.env()['PYTHONPATH']), (sys.executable, None, to))
        self.assertEqual(tools.options('/v/1'), ['--runtime', os.path.join('/v/1', 'prebuilt')])
        tools.llvm = '/k'
        self.assertEqual(tools.options('/v/1')[2:], ['--llvm', '/k'])
        self.set(ready, 'PACKAGES', (('json', 'numpy'), ('arena_ready_test_a.b', 'lz4'), ('arena_ready_test_c', 'Pillow')))
        ran, does = [], [True]

        def run(cmd, line, env=None, **_kw):
            with open(cmd[-1]) as f:
                ran.append((cmd, f.read()))
            if does[0]:
                put(os.path.join(to, 'arena_ready_test_a', 'b.py'), b''), put(os.path.join(to, 'arena_ready_test_c.py'), b'')
            return 0 if does[0] else 1
        self.set(inst, 'run', run)
        does[0] = False
        self.assertIn('lz4, Pillow', self.stops(21, tools.fetch, '/v/1', self.said.append))
        does[0] = True
        tools.fetch('/v/1', self.said.append)
        tools.fetch('/v/1', self.said.append)                                       # they are there: nothing is run
        self.assertEqual(len(ran), 2)
        cmd, text = ran[1]
        self.assertEqual((cmd[0], '--require-hashes' in cmd, cmd[cmd.index('--target') + 1]), (sys.executable, True, to))
        self.assertTrue('lz4==' in text and 'Pillow==' in text and '--hash=sha256:' in text and 'numpy' not in text and 'zstandard' not in text, text)
        self.assertEqual(os.listdir(os.path.dirname(to)), ['python'])

    def test_pins(self):
        for _m, name in ready.PACKAGES:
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

    def test_moltenvk(self):
        host.MAC = True
        icd, env = put(os.path.join(self.d, 'MoltenVK_icd.json'), b'{}'), {}
        host.game_env(env, self.d)
        self.assertEqual(env, {'VK_DRIVER_FILES': icd})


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
