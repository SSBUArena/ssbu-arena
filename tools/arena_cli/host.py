"""What differs between Linux and macOS for tools/arena_cli (everything else there is the same on both). Standard library only."""
import ctypes
import glob
import hashlib
import os
import platform
import plistlib
import re
import shutil
import signal
import struct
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


# ------------------------------------------------------------------------------------------ the game's name and icon on the desktop
NAME, APP_ID = 'SSBU Arena', 'ssbu-arena'


def pictures(ico):
    """{pixels: PNG} of an .ico file ({}: there is none)"""
    try:
        with open(ico, 'rb') as f:
            d = f.read()
        out = {}
        for i in range(struct.unpack_from('<H', d, 4)[0]):
            w, size, at = struct.unpack_from('<B7xII', d, 6 + 16 * i)
            if d[at:at + 4] == b'\x89PNG':
                out[w or 256] = d[at:at + size]
        return out
    except (OSError, struct.error):
        return {}


def same(path, data):
    """the file has this content; it is written when it had not"""
    try:
        with open(path, 'rb') as f:
            if f.read() == data:
                return
    except OSError:
        pass
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + '.tmp', 'wb') as f:
        f.write(data)
    os.replace(path + '.tmp', path)


def icns(of):
    """a macOS icon file from PNG pictures"""
    parts = b''.join(kind + struct.pack('>I', 8 + len(of[px])) + of[px] for kind, px in ((b'ic11', 32), (b'ic12', 64), (b'ic07', 128), (b'ic08', 256)) if px in of)
    return b'icns' + struct.pack('>I', 8 + len(parts)) + parts


def mac_app(exe, app, version, ico):
    """(macOS) an app around the game's program -> the path to start it by: the Dock shows an app's name, and a bare program's file name
    ("ssbu_native"). The program and the libraries beside it stay where they are, the app has links to them."""
    work, contents = os.path.dirname(exe), os.path.join(app, 'Contents')
    info = dict(CFBundleDevelopmentRegion='en', CFBundleDisplayName=NAME, CFBundleName=NAME, CFBundleExecutable=os.path.basename(exe), CFBundleIconFile='arena',
                CFBundleIdentifier='com.ssbuarena.game', CFBundleInfoDictionaryVersion='6.0', CFBundlePackageType='APPL', CFBundleShortVersionString=version,
                CFBundleVersion=version, LSApplicationCategoryType='public.app-category.action-games', LSSupportsGameMode=True, NSHighResolutionCapable=True,
                NSLocalNetworkUsageDescription=NAME + ' finds the players of local and online matches on your network.')
    for n in [os.path.basename(exe)] + sorted(n for n in os.listdir(work) if n.endswith(LIB_EXT)):
        link, to = os.path.join(contents, 'MacOS', n), os.path.relpath(os.path.join(work, n), os.path.join(contents, 'MacOS'))
        if not os.path.islink(link) or os.readlink(link) != to:
            os.makedirs(os.path.dirname(link), exist_ok=True)
            if os.path.lexists(link):
                os.unlink(link)
            os.symlink(to, link)
    same(os.path.join(contents, 'Resources', 'arena.icns'), icns(pictures(ico)))
    same(os.path.join(contents, 'Info.plist'), plistlib.dumps(info))
    return os.path.join(contents, 'MacOS', os.path.basename(exe))


def desktop_file():
    return os.path.join(data_home(), 'applications', APP_ID + '.desktop')


def desktop_entry(start, icon, ico):
    """(Linux) the name and the icon a desktop shows for the game's window: the window says APP_ID (its class on X11, its app id on
    Wayland), the desktop looks for the .desktop file of that name. Not in the menus: the game is started from OpenSmash's launcher."""
    of = pictures(ico)
    if of:
        same(icon, of[max(of)])
    quoted = re.sub(r'(["`$\\])', r'\\\\\1', start).replace('%', '%%')
    same(desktop_file(), ('[Desktop Entry]\nType=Application\nName=%s\nExec="%s" --play --offline\nIcon=%s\nStartupWMClass=%s\nTerminal=false\nNoDisplay=true\n'
                          'Categories=Game;\n' % (NAME, quoted, icon.replace('\\', '\\\\'), APP_ID)).encode())


def window(it, version, env, note):
    """the game's window with its own name and icon -> the program to start; without them it is started all the same"""
    ico = os.path.join(it.tree, 'media', 'arena.ico')
    try:
        if MAC:
            return mac_app(it.exe, os.path.join(it.build, NAME + '.app'), version, ico)
        env.update(SDL_APP_ID=APP_ID, SDL_APP_NAME=NAME)
        desktop_entry(it.path('SSBU-Arena'), it.path('deps', APP_ID + '.png'), ico)
    except OSError as e:
        note("the window's name and icon: %s" % e)
    return it.exe


def forget_window(root):
    """(uninstall, Linux) the .desktop file, when it is this install's"""
    try:
        with open(desktop_file(), encoding='utf-8') as f:
            mine = '\nIcon=' + os.path.join(root, '').replace('\\', '\\\\') in f.read()
        if mine:
            os.unlink(desktop_file())
    except OSError:
        pass


def certificates(env):
    """(macOS) a Python that has no list of trusted certificates of its own is given the system's, for the downloads of what it starts"""
    if MAC and not env.get('SSL_CERT_FILE'):
        import ssl
        own = ssl.get_default_verify_paths()
        if not own.cafile and not own.capath and os.path.isfile('/etc/ssl/cert.pem'):
            env['SSL_CERT_FILE'] = '/etc/ssl/cert.pem'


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
            st = os.stat(p)
            h.update(('%s %d %d' % (p, st.st_size, st.st_mtime_ns)).encode())
    for p in sorted(glob.glob('/sys/class/drm/card*/device/uevent')):              # the graphics cards
        try:
            with open(p) as f:
                h.update(''.join(n for n in f if n.startswith('PCI_')).encode())
        except OSError:
            pass
    return h.hexdigest()[:12]
