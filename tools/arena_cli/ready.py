"""What tools/arena_cli needs when SSBU Arena's program is in the download already made (<sources>/prebuilt, by
scripts/make_release_posix.py): a compiler for the game's code and a few Python packages. No Homebrew, nothing of the system changed.
Everything of it goes into <install>/deps; OpenSmash Ultimate's folder is only read. Standard library only."""
import json
import os
import runpy
import shlex
import shutil
import subprocess
import tarfile
import urllib.request

import host
import inst
from proto import Stop

FOLDER = 'prebuilt'
# (module, what pip installs): the build's, the menu's (Pillow) and the one that reads a "Save disk space" install (pycryptodome).
# OpenSmash Ultimate's own Python runs all of it: what it has is not installed again
PACKAGES = (('numpy', 'numpy>=2,<3'), ('lz4.block', 'lz4>=4.3'), ('zstandard', 'zstandard>=0.23'), ('PIL.Image', 'Pillow>=11'), ('Crypto.Cipher.AES', 'pycryptodome>=3.20'))
KIT = os.path.join('deps', 'linux-kit')                                              # OpenSmash's build kit, the same place in its folder and in ours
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


def packages(python, env, to, note):
    """what is missing installed into the folder to (it is on env's PYTHONPATH), nothing else touched"""
    need = missing(python, env)
    if not need:
        return
    note('Python packages: ' + ', '.join(need))
    os.makedirs(to, exist_ok=True)
    code = inst.run([python, '-m', 'pip', 'install', '--disable-pip-version-check', '--no-input', '--only-binary', ':all:', '--no-deps', '--upgrade', '--target', to] + need, note, env=env)
    need = missing(python, env)
    if need:
        raise Stop(21, 'Python packages could not be installed (%s; pip ended with code %d). Check the internet connection, then retry' % (', '.join(need), code))


# ---------------------------------------------------------------------------------------------------------- the compiler
def kit_here(root):
    """the build kit unpacked in root/deps/linux-kit and its clang runs"""
    d = os.path.join(root, KIT)
    return d if os.path.isfile(os.path.join(d, 'version.txt')) and host.clang_major(os.path.join(d, 'llvm', 'bin', 'clang')) >= 19 else None


def kit_source(opensmash):
    """(address, SHA-256) of the kit this OpenSmash Ultimate uses (its tools/linux/kit.py says them), or None"""
    try:
        k = runpy.run_path(os.path.join(opensmash, 'tools', 'linux', 'kit.py'))
        return (k['URL'], k['SHA256']) if k['URL'].startswith('https://') and len(k['SHA256']) == 64 else None
    except Exception:                                                                 # noqa: BLE001  (not there, or another shape)
        return None


def compiler(opensmash, root):
    """what compiles the game's code on this computer, found before anything is written: ('mac', None), ('system', its bin folder),
    ('kit', the kit's folder) or ('download', (address, SHA-256)). Stop 21 when there is nothing"""
    if host.MAC:
        why = host.mac_compiler_missing()
        if why:
            raise Stop(21, why + ': open Terminal, run "xcode-select --install", then retry')
        return 'mac', None
    d = host.system_llvm()
    if d:
        return 'system', d
    for r in (opensmash, root):
        d = kit_here(r)
        if d:
            return 'kit', d
    src = kit_source(opensmash)
    if src:
        return 'download', src
    raise Stop(21, 'SSBU Arena needs a C compiler: install clang 19 or newer with lld and llvm, or update OpenSmash Ultimate, then retry')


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
    return json.dumps({k: m.get(k) for k in ('target', 'source_commit', 'built')})
