"""What differs between Linux and macOS for tools/arena_cli (everything else there is the same on both). Standard library only."""
import ctypes
import glob
import hashlib
import os
import platform
import re
import shutil
import signal
import subprocess
import sys

MAC = sys.platform == 'darwin'
LINUX = sys.platform.startswith('linux')
TARGET = 'macos' if MAC else 'linux'                  # scripts/setup.py --target
LIB_EXT = '.dylib' if MAC else '.so'
GAME_EXE = 'ssbu_native'
GAME_LIB = 'ssbu_game_eh_o1' + LIB_EXT


def unsupported():
    """why this computer cannot run SSBU Arena, or None"""
    m = platform.machine().lower()
    if LINUX:
        return None if m in ('x86_64', 'amd64') else 'SSBU Arena for Linux needs an x86-64 processor (this one is %s)' % m
    if MAC:
        return None if m == 'arm64' else 'SSBU Arena for macOS needs Apple Silicon (this Mac is %s)' % m
    return 'this program is for Linux and macOS: on Windows SSBU-Arena.exe has the same commands'


def data_home():
    """the folder .NET calls LocalApplicationData (OpenSmash Ultimate's launcher looks for install_path.txt there)"""
    if MAC:
        return os.path.expanduser('~/Library/Application Support')
    x = os.environ.get('XDG_DATA_HOME', '')
    return x if os.path.isabs(x) else os.path.expanduser('~/.local/share')


def documents():
    if LINUX and shutil.which('xdg-user-dir'):
        try:
            d = subprocess.run(['xdg-user-dir', 'DOCUMENTS'], capture_output=True, text=True, timeout=5).stdout.strip()
            if d and os.path.isabs(d) and os.path.realpath(d) != os.path.realpath(os.path.expanduser('~')):
                return d
        except (OSError, subprocess.SubprocessError):
            pass
    return os.path.expanduser('~/Documents')


def ram_bytes():
    return os.sysconf('SC_PAGE_SIZE') * os.sysconf('SC_PHYS_PAGES')


def clone_tree(src, dst):
    """a copy of a folder that shares its blocks with the original (btrfs, XFS, APFS): seconds and no space. False when this
    drive cannot (nothing is left behind); links are copied as links."""
    cmd = ['cp', '-c', '-R', '-p', src, dst] if MAC else ['cp', '-a', '--reflink=always', src, dst]
    ok = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
    if not ok:
        shutil.rmtree(dst, ignore_errors=True)
    return ok


def child_setup(nice=0, tied=False):
    """preexec_fn of a child: its own process group (ended as a whole), its priority; tied: it ends with this process (Linux; on
    macOS the group is ended on the way out only)"""
    parent = os.getpid()
    libc = ctypes.CDLL(None, use_errno=True) if tied and LINUX else None

    def run():
        os.setpgid(0, 0)
        if nice:
            os.nice(nice)
        if libc:
            libc.prctl(1, signal.SIGTERM, 0, 0, 0)     # PR_SET_PDEATHSIG
            if os.getppid() != parent:
                os._exit(1)
    return run


def processes():
    """(pid, the program's full path) of this user's processes"""
    if LINUX:
        for n in os.listdir('/proc'):
            if n.isdigit():
                try:
                    yield int(n), os.readlink('/proc/%s/exe' % n).removesuffix(' (deleted)')
                except OSError:
                    pass
        return
    out = subprocess.run(['ps', '-x', '-o', 'pid=,comm='], capture_output=True, text=True).stdout
    for line in out.splitlines():
        pid, _, path = line.strip().partition(' ')
        if pid.isdigit() and path.strip().startswith('/'):
            yield int(pid), path.strip()


def game_env(env, work):
    """what the game needs from this system's libraries, added to its environment; work: the folder its program is in"""
    if MAC and not (env.get('VK_DRIVER_FILES') or env.get('VK_ICD_FILENAMES')):      # MoltenVK: the prebuilt program's own, else as play_mac.sh
        for p in [os.path.join(work, 'MoltenVK_icd.json')] + [b + '/vulkan/icd.d/MoltenVK_icd.json' for b in
                                                             ('/opt/homebrew/etc', '/opt/homebrew/share', '/usr/local/etc', '/usr/local/share')]:
            if os.path.isfile(p):
                env['VK_DRIVER_FILES'] = p
                break


def open_files():
    """macOS gives a program 256 open files, the game needs more (play_mac.sh)"""
    if MAC:
        import resource
        soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
        if soft < 4096:
            try:
                resource.setrlimit(resource.RLIMIT_NOFILE, (4096 if hard == resource.RLIM_INFINITY else min(4096, hard), hard))
            except (OSError, ValueError):
                pass


def clang_major(clang):
    """the version of a clang that runs, or 0"""
    try:
        r = subprocess.run([clang, '--version'], capture_output=True, text=True, timeout=60)
        m = re.search(r'version (\d+)\.', r.stdout) if r.returncode == 0 else None
        return int(m[1]) if m else 0
    except (OSError, subprocess.SubprocessError):
        return 0


def system_llvm(bundled=0):
    """(Linux) the folder of this system's own clang 19 or newer, with ld.lld, and opt and llc of the same version (not needed when the
    download has them: bundled, their LLVM's number), or None"""
    for d in sorted(glob.glob('/usr/lib/llvm-*/bin') + glob.glob('/usr/lib64/llvm*/bin') + glob.glob('/usr/lib/llvm[0-9]*/bin'), reverse=True) + ['/usr/bin']:
        if all(os.access(os.path.join(d, n), os.X_OK) for n in ('clang', 'ld.lld')):
            major = clang_major(os.path.join(d, 'clang'))
            whole = major == bundled or all(os.access(os.path.join(d, n), os.X_OK) for n in ('opt', 'llc'))
            if major >= 19 and whole and os.path.isfile('/usr/include/stdio.h'):               # (an image system can have clang without any headers)
                return d
    return None


def mac_compiler_missing():
    """(macOS) why Apple's compiler cannot be used, or None. xcode-select is asked first: /usr/bin/clang without the tools would open
    macOS's own window"""
    try:
        d = subprocess.run(['xcode-select', '-p'], capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError):
        d = None
    if not d or d.returncode or not os.path.isdir(d.stdout.strip()):
        return "Apple's Command Line Tools are not installed"
    major = clang_major('/usr/bin/clang')
    return None if major >= 15 else "Apple's Command Line Tools do not work" if not major else "Apple's Command Line Tools are too old (clang %d, 15 is needed)" % major


def fetch_deps(tree):
    """the command that puts the build's private parts (Python packages, headers) in <tree>/deps without touching the system"""
    if LINUX:
        return [os.path.join(tree, 'scripts', 'linux', 'install_deps.sh'), '--no-system']
    return [os.path.join(tree, 'scripts', 'macos', 'install_mac.sh')]          # (the tools only: no --dump)


def gpu_key():
    """changes with the graphics drivers: prepared shaders belong to one driver"""
    h = hashlib.sha256()
    if MAC:
        h.update(platform.mac_ver()[0].encode())
        return h.hexdigest()[:12]
    for p in ['/proc/driver/nvidia/version', '/etc/os-release']:
        try:
            with open(p, 'rb') as f:
                h.update(f.read())
        except OSError:
            pass
    for d in ('/usr/lib64', '/usr/lib/x86_64-linux-gnu', '/usr/lib'):
        for p in sorted(glob.glob(d + '/libvulkan_*.so')):
            h.update(('%s %d' % (p, os.path.getsize(p))).encode())
    return h.hexdigest()[:12]
