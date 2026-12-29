"""What tools/arena_cli needs when SSBU Arena's program is in the download already made (<sources>/prebuilt, by
scripts/make_release_posix.py): a compiler for the game's code and a few Python packages. No Homebrew, nothing of the system changed.
Everything of it goes into <install>/deps; OpenSmash Ultimate's folder is only read. Standard library only."""
import json
import os
import re
import shlex
import shutil
import subprocess
import tarfile
import urllib.request

import host
import inst
from proto import Stop

FOLDER = 'prebuilt'
# (module, package): the build's, the menu's (Pillow) and the one that reads a "Save disk space" install (pycryptodome). OpenSmash
# Ultimate's own Python runs all of it: what it has is not installed again. Versions and SHA-256: requirements.txt beside this file; lz4,
# which PyPI does not have ready-made for every Python, is the download's own (own_lz4)
PACKAGES = (('numpy', 'numpy'), ('lz4.block', 'lz4'), ('zstandard', 'zstandard'), ('PIL.Image', 'Pillow'), ('Crypto.Cipher.AES', 'pycryptodome'))
PINS = os.path.join(inst.HERE, 'requirements.txt')
KIT = os.path.join('deps', 'linux-kit')                                              # OpenSmash's build kit, the same place in its folder and in ours
# the kit whose clang opt and llc in the download belong to (scripts/make_release_posix.py LLVM): whatever kit OpenSmash uses later, this one
KIT_FILE = ('https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate/releases/download/linux-kit-test1/opensmash-linux-kit-test1-x86_64.tar.xz',
            '972bde3692057bcd811181afed574c5b1cd2c5ec858d1d1b64c76ff3d2967f97')
KIT_GB = 1.0                                                                          # about what it takes, unpacked


def folder():
    """the program made for this system that lies in these sources, or None (sources alone: it is built here)"""
    d = os.path.join(inst.TREE, FOLDER)
    if not os.path.isfile(os.path.join(d, 'manifest.json')):
        return None
    target = inst.read_json(os.path.join(d, 'manifest.json')).get('target')
    if target != host.TARGET:
        raise Stop(21, 'this download of SSBU Arena is for %s, not for %s' % (target, host.TARGET))
    return d


# ---------------------------------------------------------------------------------------------------- the Python packages
def missing(python, env):
    """the packages this Python lacks"""
    code = 'import importlib, sys\nfor m in sys.argv[1:]:\n    try:\n        importlib.import_module(m)\n    except ImportError:\n        print(m)'
    r = subprocess.run([python, '-c', code] + [m for m, _p in PACKAGES], env=env, capture_output=True, text=True)
    if r.returncode:
        raise Stop(21, "OpenSmash Ultimate's Python (%s) does not run: %s" % (python, (r.stderr.strip().splitlines() or ['?'])[-1]))
    names = r.stdout.split()
    return [p for m, p in PACKAGES if m in names]


def pins(names):
    """requirements.txt's entries of these packages"""
    with open(PINS, encoding='utf-8') as f:
        entries = re.split(r'\n(?=[A-Za-z])', f.read())[1:]
    return ''.join(e.rstrip('\n') + '\n' for e in entries if e.split('==')[0] in names)


def own_lz4(to):
    """own_lz4/lz4 and the library of the download put into the folder to: a whole new folder in the place of any other lz4 there"""
    lib, part = 'liblz4' + host.LIB_EXT, os.path.join(to, 'lz4.part')
    src = os.path.join(inst.TREE, FOLDER, lib)
    if not os.path.isfile(src):
        raise Stop(21, 'this download of SSBU Arena is not whole: %s is missing. Install it again' % lib)
    shutil.rmtree(part, ignore_errors=True)
    os.makedirs(part)
    for n in ('__init__.py', 'block.py'):
        shutil.copyfile(os.path.join(inst.HERE, 'own_lz4', 'lz4', n), os.path.join(part, n))
    shutil.copyfile(src, os.path.join(part, lib))
    shutil.rmtree(os.path.join(to, 'lz4'), ignore_errors=True)
    os.replace(part, os.path.join(to, 'lz4'))


def packages(python, env, to, note):
    """what is missing installed into the folder to (it is on env's PYTHONPATH), nothing else touched"""
    need = missing(python, env)
    if not need:
        return
    note('Python packages: ' + ', '.join(need))
    os.makedirs(to, exist_ok=True)
    if 'lz4' in need:
        own_lz4(to)
        need = missing(python, env)
        if not need:
            return
        if 'lz4' in need:
            raise Stop(21, "SSBU Arena's lz4 library does not load with OpenSmash Ultimate's Python (%s)" % python)
    wanted = to + '_missing.txt'
    inst.write_text(wanted, pins(need))
    code = inst.run([python, '-m', 'pip', 'install', '--disable-pip-version-check', '--no-input', '--only-binary', ':all:', '--no-deps', '--require-hashes', '--upgrade', '--target', to,
                     '-r', wanted], note, env=env)
    os.remove(wanted)
    need = missing(python, env)
    if need:
        raise Stop(21, 'Python packages could not be installed (%s; pip ended with code %d). Check the internet connection, then retry' % (', '.join(need), code))


# ---------------------------------------------------------------------------------------------------------- the compiler
def llvm_major():
    """(Linux) the LLVM whose opt and llc are in the download"""
    v = inst.read_json(os.path.join(inst.TREE, FOLDER, 'manifest.json')).get('llvm') or '0'
    return int(v.split('.')[0])


def kit_here(root):
    """the build kit unpacked in root/deps/linux-kit, when its clang runs and is the one opt and llc in the download go with"""
    d = os.path.join(root, KIT)
    return d if os.path.isfile(os.path.join(d, 'version.txt')) and host.clang_major(os.path.join(d, 'llvm', 'bin', 'clang')) == llvm_major() else None


def compiler(opensmash, root):
    """what compiles the game's code on this computer, found before anything is written: ('mac', None), ('system', its bin folder),
    ('kit', the kit's folder) or ('download', (address, SHA-256)). Stop 21 when a Mac has nothing"""
    if host.MAC:
        why = host.mac_compiler_missing()
        if why:
            raise Stop(21, why + ': open Terminal, run "xcode-select --install", then retry')
        return 'mac', None
    d = host.system_llvm(llvm_major())
    if d:
        return 'system', d
    for r in (opensmash, root):
        d = kit_here(r)
        if d:
            return 'kit', d
    return 'download', KIT_FILE


def kit_reachable(src, root):
    """before anything is written: the kit was downloaded before, or its server answers. Stop 21 without a connection"""
    if os.path.isfile(os.path.join(root, KIT) + '.tar.xz'):
        return
    try:
        with urllib.request.urlopen(urllib.request.Request(src[0], method='HEAD'), timeout=15):
            pass
    except OSError as e:
        raise Stop(21, "This computer has no compiler and SSBU Arena's build tools could not be reached (%s). Check the internet connection, "
                       'then retry. Nothing was written' % e)


def get_kit(src, root, note, progress):
    """OpenSmash's build kit downloaded, checked and unpacked into <install>/deps/linux-kit -> its folder"""
    url, sha = src
    dest = os.path.join(root, KIT)
    arc = dest + '.tar.xz'
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    if not (os.path.isfile(arc) and inst.sha256(arc) == sha):
        note('downloading the build kit: ' + url)
        try:
            with urllib.request.urlopen(url, timeout=60) as r, open(arc, 'wb') as f:
                total, done = int(r.headers.get('Content-Length') or 0), 0
                while True:
                    b = r.read(1 << 20)
                    if not b:
                        break
                    f.write(b)
                    done += len(b)
                    progress('%d/%d MB' % (done >> 20, total >> 20) if total else '%d MB' % (done >> 20))
        except OSError as e:
            raise Stop(21, "SSBU Arena's build tools could not be downloaded (%s). Check the internet connection, then retry" % e)
        if inst.sha256(arc) != sha:
            os.remove(arc)
            raise Stop(21, "SSBU Arena's build tools were not downloaded whole. Retry")
    part = dest + '.part'
    shutil.rmtree(part, ignore_errors=True)
    try:
        with tarfile.open(arc) as t:
            t.extractall(part, **({'filter': 'data'} if hasattr(tarfile, 'data_filter') else {}))      # (its SHA-256 is OpenSmash's own)
        shutil.rmtree(dest, ignore_errors=True)
        os.replace(os.path.join(part, 'linux-kit'), dest)
    except (OSError, tarfile.TarError) as e:
        raise Stop(21, "SSBU Arena's build tools could not be unpacked: %s" % e)
    finally:
        shutil.rmtree(part, ignore_errors=True)
    os.remove(arc)
    if not kit_here(root):
        raise Stop(21, "SSBU Arena's build tools do not run on this system")
    return dest


def llvm(how, root, note, progress):
    """compiler()'s answer made ready -> the folder for scripts/setup.py --llvm (bin/clang in it), or None: the system's own"""
    kind, what = how
    if kind == 'mac':
        return None
    if kind == 'system':
        return os.path.dirname(what)
    d = get_kit(what, root, note, progress) if kind == 'download' else what
    # the kit's clang with its own headers, libraries and linker, whatever this system has or lacks
    wrap = os.path.join(root, 'deps', 'llvm', 'bin', 'clang')
    os.makedirs(os.path.dirname(wrap), exist_ok=True)
    inst.write_text(wrap, '#!/bin/sh\nexec %s --target=x86_64-linux-gnu --sysroot=%s -fuse-ld=lld -Qunused-arguments "$@"\n'
                    % (shlex.quote(os.path.join(d, 'llvm', 'bin', 'clang')), shlex.quote(os.path.join(d, 'sysroot'))))
    os.chmod(wrap, 0o755)
    note('compiler: the build kit in ' + d)
    return os.path.join(root, 'deps', 'llvm')


def describe(d):
    """for the log: what the program was made from"""
    m = inst.read_json(os.path.join(d, 'manifest.json'))
    return json.dumps({k: m.get(k) for k in ('target', 'source_commit', 'built', 'llvm')})
