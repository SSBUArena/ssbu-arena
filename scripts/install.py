#!/usr/bin/env python3
"""One-click install: from your own game files to a playable build. Started by `Install SSBU.bat` (through the installer window).

    python scripts/install.py [--no-gui] [--progress-json] [--dry-run] [--base F] [--update F] [--dlc F ...] [--keys F]
                              [--dump DIR] [--shared-data off|auto|DIR] [--firmware DIR] [--runtime ZIP | --no-runtime] [--jobs N]
                              [--no-shortcuts] [--no-self-update] [--prepare-only] [--build-dir DIR]

build\\ below is the install location: <repo>\\build, or the folder chosen with --build-dir (the installer window's "Install
location"), remembered in build_location.txt at the repository root (scripts/build_location.py) and used by every later run.

Every step is skipped when its result is already there, so the installer can be started again after a stop (what is done is
also written to build\\install_state.json; scripts/setup.py keeps its own build\\state.json). Steps, in order:
 1. update    scripts/update.py brings this folder to the newest version of the repository (--no-self-update skips it). If
              files changed, install.py starts itself again once so the new code runs. setup.py then rebuilds only what
              changed: its `stage` step copies only changed files (copy_if_changed) and the compilers redo only what is older
              than its sources; update.py names the earliest setup step to repeat and it is passed as `setup.py --from`.
 2. precheck  scripts/precheck.py: Windows, CPU, RAM, disk, Vulkan, codecs, build tools.
 3. packages  Python packages (requirements.txt) through pip (no --user inside the private deps\\python).
 4. inputs    scripts/find_inputs.py looks for what you did not give: prod.keys (emulator folders), firmware, the base game,
              its update 13.0.5 and DLC next to it. A prod.keys outside ~/.switch is not copied: the tools get its
              path in SSBU_PROD_KEYS. Key values are never printed.
 5. dump      build\\dump from base + update (tools/extract/dump_folder.py; .nsz and .nca are read by romfs_extract.py), or the
              dump folder you have. DLC paths are recorded in install_state.json.
              The firmware is optional: it gives your console's own system fonts; without it the open-source fonts of
              runtime\\fonts_open are used.
 6. tools     LLVM/clang 9 and the prebuilt runtime (or SDL3, Vulkan-Headers, glslang, suyu, MSVC to build everything).
 7. dlc       build\\config\\dlc.txt from the DLC file names (the runtime unlocks that content; names only).
 7. media     libopus (music) into deps\\opus; FFmpeg (the movies where Windows cannot play WebM) into deps\\ffmpeg, both
              SHA-256 checked; the Store codecs for the movies are checked (links printed when missing).
 8. build     (an install made from 13.0.2 / 13.0.4 stays as it is until the new game is ready: scripts/game_move.py)
              scripts/setup.py: deps stage convert modules tables lift sdk compile nro link check.
 9. shortcuts "SSBU native" on the desktop and in the Start menu, "SSBU native - Installer" in the Start menu (scripts/shortcuts.py).
10. unblock   Unblock-File over tools, scripts and the built exe / dlls (cheap, idempotent).

--dry-run says what each step would do ("would ...") and changes nothing: no downloads, no writes outside build\\logs.

--progress-json adds, besides the plain lines, lines that start with "##ssbu " followed by one JSON object (for the window):
  {"ev":"plan","steps":[{"id","title","est_s"}]}                           first
  {"ev":"step","id","state":"start|done|skip|fail|dry","secs","msg"}       per step (setup.py's steps have their own ids)
  {"ev":"progress","id","done","total"[,"est":true]}                        optional; est:true = elapsed / expected seconds
  {"ev":"done","ok":true|false,"msg"} or {"ev":"error","msg","hint"}        last
After a self-update the second run does not repeat the plan and the update step.

Ideas (a one-click installer that updates itself, finds the user's keys / dumps in emulator folders, makes shortcuts and unblocks
files) after WindowSmash's tools/install_windowsmash.ps1 by SNO2207 (no licence file; nothing copied); this is a separate
implementation.
"""
import argparse
import base64
import collections
import csv
import glob
import hashlib
import http.client
import importlib
import json
import os
import queue
import re
import shutil
import site
import subprocess
import sys
import threading
import time
import urllib.error
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
DEPS = os.path.join(REPO, 'deps')
sys.path.insert(0, HERE)        # the python.org embeddable package does not put the script's folder on sys.path
import build_location  # noqa: E402
import build_lock  # noqa: E402  (one install or update of a build folder at a time)
import https  # noqa: E402  (downloads: through curl when Python refuses the certificate)
import game_move  # noqa: E402  (only 13.0.5: an install made from 13.0.2 / 13.0.4 is moved to it)
# The install location: the build folder (dump, work, logs, saves, the .nsz decompression cache). --build-dir, else the one
# remembered in build_location.txt (the installer window's "Install location"), else <repo>\build. set_build() changes it.
BUILD = build_location.get()
STATE_FILE = os.path.join(BUILD, 'install_state.json')


def set_build(path):
    global BUILD, STATE_FILE
    BUILD = os.path.abspath(path)
    STATE_FILE = os.path.join(BUILD, 'install_state.json')


def work_build():
    """the folder setup.py builds in: BUILD, or <BUILD>\\next while the game there was made from 13.0.2 / 13.0.4 (it stays as it is
    until the new one is ready: scripts/game_move.py)"""
    return game_move.next_dir(BUILD) if game_move.old_install(BUILD) else BUILD


OLD_GAME_ACTION = 'game_update_1305'
NEED_1305 = 'the update 13.0.5 (your own .nsp / .nsz file, its name usually has [v2031616])'


def old_game_stop(version, what='this SSBU Arena was made'):
    return Stop("%s from the game's update %s: from this version on SSBU Arena runs only the game's last update, 13.0.5" % (what, version),
                'Open SSBU Arena: it asks for %s, or starts from the game files of OpenSmash Ultimate. The game you have now stays as '
                'it is until the new one is ready; your saves and settings stay.' % NEED_1305,
                OLD_GAME_ACTION, {'installed': version, 'needed': game_move.WANTED})


# the MSVC Build Tools through winget: --passive shows Microsoft's own progress window (--quiet showed nothing at all and
# could wait on a prompt nobody saw); 5-15 minutes, about 3 GB on C:
MSVC_WINGET = ('winget install --id Microsoft.VisualStudio.2022.BuildTools -e --accept-package-agreements --accept-source-agreements '
               '--override "--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"')
PKGS = ['numpy', 'lz4', 'zstandard', 'Pillow', 'unicorn', 'capstone', 'pycryptodome']
# name -> (url, sha256 or None, folder in deps, file that proves the folder is complete). A None hash refuses the download
# until the maintainer has checked the archive and written its hash here.
TOOLS = {   # checked 2026-10-19: SDL3 and glslang equal GitHub's own asset digests; LLVM's installer has a good signature of the
            # LLVM release key B6C8 F982 82B9 44E3 B0D5 C253 0FC3 042E 345A D05D (LLVM-9.0.0-win64.exe.sig)
    'sdl3': ('https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-devel-3.4.18-VC.zip',
             '78d84602ae616cfe26b33a73b7d3b9b6b56e8a6650e53d92c9c6ca938f747acd', 'SDL3', os.path.join('include', 'SDL3', 'SDL.h')),
    'vulkan-headers': ('https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.329.zip',
                       '0f55079543cfbf023bda65f81bd2d5a1bab581f31e5c33cf9fd781bd754ebaba', 'Vulkan-Headers', os.path.join('include', 'vulkan', 'vulkan.h')),
    'glslang': ('https://github.com/KhronosGroup/glslang/releases/download/16.6.0/glslang-16.6.0-windows-x86_64-release.zip',
                '82bf434e69b9bb4829de7e2b4bc2c5e7a7861e53d66cf75e5cc70f5f694a8d9b', 'glslang',
                os.path.join('include', 'glslang', 'Include', 'glslang_c_interface.h')),
    # LLVM 9 as a plain zip (no installer: no administrator prompt, and nothing to uninstall when another LLVM is on the
    # PC, which made the official installer fail with "uninstall failed"): the files of the official LLVM-9.0.0-win64.exe
    # (SHA-256 71ed99a6...8863, signed) extracted with 7-Zip, unchanged, only what the build uses (README.txt inside)
    'llvm': ('https://github.com/OpenSmash-Ultimate/ssbu-recomp/releases/download/llvm-9.0.0-portable/llvm-9.0.0-win64-portable.zip',
             '0e0c34046589a73efef3e2a4c06335815681afbc7c883b665cdbed98669a22e3', 'llvm', os.path.join('bin', 'clang.exe')),
    # LLVM 19.1.7's opt.exe and llc.exe only (tools/lifter/build_opt.py RECOMP_PIPE: the reduced pipeline of the optimised
    # units), unchanged, from the official clang+llvm-19.1.7-x86_64-pc-windows-msvc.tar.xz of
    # https://github.com/llvm/llvm-project/releases/tag/llvmorg-19.1.7 (that archive's sha256 in the zip's README.txt, with
    # LICENSE.TXT: Apache-2.0 WITH LLVM-exception). 39 MB instead of the 845 MB archive, published with Arena 0.2.8
    # (scripts/arena_release.py --asset); without it setup.py builds with clang 9 -O1 as before (slower, same result).
    'llvm19': ('https://github.com/ssbuarena/ssbu-arena/releases/download/v0.2.8/llvm19-opt-llc-19.1.7.zip',
               'c6d9dc8d0503ecdd23567d13554d3dac21fbdf78dd716739524290e8ceca610a', 'llvm19', 'opt.exe'),
    # Dear ImGui (MIT), optional: GitHub publishes no digest for tag archives, so this hash is the archive checked on
    # 2026-10-19 (2,021,831 bytes)
    'imgui': ('https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9b.zip',
              'fd37507c8476a6d14cc7c4b352401f31bcbd0f0d995d35390811e968c466f46e', 'imgui', 'imgui.h'),
}

# The prebuilt runtime package of the GitHub Release of this version (scripts/make_release.py): (URL, SHA-256 of the zip).
# (None, None) until the maintainer has uploaded the package made from this commit and written its hash here; the
# download is refused when the hash does not match, and setup.py uses the package only with the tree it was built from.
# SSBU Arena has no runtime release yet (the package of ssbu-recomp is built from another tree and would be refused).
RUNTIME_RELEASE = ('https://github.com/ssbuarena/ssbu-arena/releases/download/v0.2.96/ssbu-runtime-10d57741fe.zip', 'd50452db02712c60e6396dc8733ca90732e719e79076b5a66d2fd26b06b3ade0')

SETUP_STEPS = ['deps', 'stage', 'convert', 'modules', 'tables', 'lift', 'sdk', 'compile', 'nro', 'link', 'rollback', 'check']
# expected seconds with 12 jobs (compile and nro scale with 12 / jobs), measured 2026-10-24 on a Ryzen 5 3600 (6 cores,
# 12 threads) from scratch: the compile step builds the game AND the script modules in one queue (setup.py
# RECOMP_WITH_NRO: tools/lifter/build_opt.py, reduced LLVM 19 pipeline, split -O1 / -O0 units, units of several files);
# the nro step after it only finds the modules up to date (and builds again what failed). The dump is 2-10 min
# depending on the disk (16 GB written).
EST = {'update': 10, 'precheck': 10, 'packages': 30, 'inputs': 10, 'dump': 600, 'tools': 30, 'media': 20, 'dlc': 1,
       'deps': 5, 'stage': 3, 'convert': 3, 'modules': 4, 'tables': 1, 'lift': 30, 'sdk': 2, 'compile': 930, 'nro': 5,
       'link': 60, 'rollback': 10, 'check': 30, 'menu': 40, 'files': 60, 'shortcuts': 3, 'unblock': 5}
TITLES = {'update': 'Update this program', 'precheck': 'Check this PC', 'packages': 'Python packages',
          'inputs': 'Find your game files', 'dump': 'Prepare the game files', 'dlc': 'Add-on contents (DLC)', 'tools': 'Build tools', 'media': 'Music and movies',
          'deps': 'Check tools and game files', 'stage': 'Lay out the sources', 'convert': 'Convert the game code',
          'modules': 'Script modules', 'tables': 'Tables', 'lift': 'Translate the game code', 'sdk': 'System library',
          'compile': 'Compile the game and the script modules', 'nro': 'Check the script modules', 'link': 'Link the game', 'rollback': 'Remove the old build', 'check': 'Self-tests',
          'menu': 'SSBU Arena menu', 'files': 'Record the files (for Check and repair)',
          'shortcuts': 'Shortcuts', 'unblock': 'Unblock files'}


class Stop(Exception):
    """A step cannot go on: msg says why, hint says what to do; action names a fix the window offers as a button
    ('msvc': install the MSVC Build Tools in a visible console)."""
    def __init__(self, msg, hint='', action='', extra=None):
        Exception.__init__(self, msg)
        self.msg, self.hint, self.action = msg, hint, action
        self.extra = extra or {}            # (fix/0281) more fields for the error line (OpenSmash's damaged game data: its details)


def say(s=''):
    print(str(s).encode('ascii', 'replace').decode('ascii'), flush=True)


class Prog:
    """The `##ssbu {json}` lines of --progress-json."""
    def __init__(self, on):
        self.on, self.t0 = on, {}

    def emit(self, **kw):
        if self.on:
            print('##ssbu ' + json.dumps(kw), flush=True)

    def start(self, sid):
        self.t0[sid] = time.time()
        self.emit(ev='step', id=sid, state='start', secs=0, msg='')

    def end(self, sid, state, msg='', secs=None):
        if secs is None:
            secs = time.time() - self.t0.get(sid, time.time())
        self.emit(ev='step', id=sid, state=state, secs=round(secs, 1), msg=msg)


class State:
    """build\\install_state.json: what finished (so a second start skips it), the inputs used, DLC paths. Not written in a dry run."""
    def __init__(self, dry):
        self.dry, self.d = dry, {'done': {}, 'inputs': {}}
        try:
            with open(STATE_FILE) as f:
                self.d.update(json.load(f))
        except (OSError, ValueError):
            pass

    def save(self):
        if self.dry:
            return
        os.makedirs(BUILD, exist_ok=True)
        tmp = STATE_FILE + '.tmp'
        with open(tmp, 'w') as f:
            json.dump(self.d, f, indent=1)
        os.replace(tmp, STATE_FILE)

    def done(self, sid, secs, msg):
        self.d['done'][sid] = {'secs': round(secs, 1), 'at': time.strftime('%Y-%m-%d %H:%M'), 'msg': msg[:200]}
        self.save()


def secs_of(text):
    """'19.3s' or '3m05s' (setup.py's fmt) -> seconds."""
    m = re.fullmatch(r'(?:(\d+)m)?(\d+(?:\.\d+)?)s', text.strip())
    return (int(m.group(1) or 0) * 60 + float(m.group(2))) if m else 0.0


def stream(cmd, env=None, cwd=None, on_line=None, hb=None, prefix=''):
    """Run a child, print its output line by line as it comes. hb() -> (id, done, total) | None is called every ~15 s with no
    output, for the estimated-progress events. Returns (exit code, last lines)."""
    e = dict(os.environ if env is None else env)
    e.setdefault('PYTHONUNBUFFERED', '1')
    e.setdefault('PYTHONIOENCODING', 'utf-8')
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=e, cwd=cwd, text=True, encoding='utf-8',
                         errors='replace', bufsize=1)
    q = queue.Queue()

    def reader():
        for line in p.stdout:
            q.put(line)
        q.put(None)
    threading.Thread(target=reader, daemon=True).start()
    tail, last = collections.deque(maxlen=40), time.time()
    while True:
        try:
            line = q.get(timeout=5)
        except queue.Empty:
            if hb and time.time() - last >= 15:
                last = time.time()
                h = hb()
                if h:
                    PROG.emit(ev='progress', id=h[0], done=int(h[1]), total=int(h[2]), est=h[3] if len(h) > 3 else True)
            continue
        if line is None:
            break
        line = line.rstrip('\r\n')
        say(prefix + line)
        tail.append(line)
        if on_line:
            on_line(line)
    return p.wait(), list(tail)


PROG = Prog(False)


# ------------------------------------------------------------------------------------------------------ window (old dialogs)
def ask_files(a):
    """Fill a.base / a.update / a.keys / a.dump from a small window (tkinter), unless given or --no-gui. Without tkinter
    (the embeddable Python) nothing is asked: the installer goes on with what find_inputs found."""
    if a.dump or (a.base and a.update) or a.no_gui:
        return
    try:
        import tkinter as tk
        from tkinter import filedialog, messagebox
    except ImportError:
        return
    root = tk.Tk(); root.withdraw()
    if messagebox.askyesno('SSBU native: your game files', 'Do you already have a dump FOLDER (with exefs and romfs inside)?\n\n'
                           'Yes = choose that folder.\nNo = choose your package files (.nsp / .xci / .nsz) and your prod.keys.'):
        a.dump = filedialog.askdirectory(title='The dump folder (exefs\\ and romfs\\ inside)') or None
    else:
        pk = [('Switch packages', '*.nsp *.xci *.nsz *.nca'), ('All files', '*.*')]
        a.base = filedialog.askopenfilename(title='The BASE game (v0): .nsp, .xci or .nsz', filetypes=pk) or None
        a.update = filedialog.askopenfilename(title='The UPDATE 13.0.5: .nsp or .nsz', filetypes=pk) or None
        if not a.keys and not os.path.exists(os.path.join(os.path.expanduser('~'), '.switch', 'prod.keys')):
            a.keys = filedialog.askopenfilename(title='Your prod.keys', filetypes=[('keys', '*.keys'), ('All files', '*.*')]) or None
    root.destroy()


# ------------------------------------------------------------------------------------------------------ 1. update
def step_update(cx):
    a = cx.a
    if a.no_self_update:
        return 'skip', 'self-update is off (--no-self-update)'
    if a.dry_run:
        return 'dry', 'would ask GitHub for a newer version (scripts/update.py) and start again if files changed'
    lines = []
    rc, _ = stream([sys.executable, os.path.join(HERE, 'update.py')], on_line=lines.append, prefix='   ')
    if rc:
        return 'skip', 'could not update (no internet?); going on with this version'
    if any(l.startswith('Updated ') for l in lines):
        m = next((re.search(r'--from (\w+)', l) for l in lines if '--from' in l and 'setup.py' in l), None)
        cx.restart_from = m.group(1) if m else '-'
        return 'done', 'updated: starting again with the new files' + (' (rebuild from %s)' % m.group(1) if m else '')
    return 'done', 'up to date'


# ------------------------------------------------------------------------------------------------------ 2. precheck
def local_runtime_candidate(a):
    """The runtime package already on disk that find_runtime() would use, without downloading: path or None."""
    if a.no_runtime:
        return None
    if a.runtime:
        return a.runtime if os.path.exists(a.runtime) else None
    url, sha = RUNTIME_RELEASE
    if url and sha:
        p = os.path.join(DEPS, os.path.basename(url))
        return p if os.path.isfile(p) else None
    if os.path.isfile(os.path.join(DEPS, 'runtime', 'manifest.json')):
        return os.path.join(DEPS, 'runtime')
    zips = sorted((os.path.join(DEPS, n) for n in os.listdir(DEPS) if n.startswith('ssbu-runtime-') and n.endswith('.zip')),
                  key=os.path.getmtime) if os.path.isdir(DEPS) else []
    return zips[-1] if zips else None


def runtime_fit(path):
    """None if the package at path fits this copy of the project (read only: its manifest.json is read, nothing is
    unpacked), else the reason in plain words (setup.runtime_mismatch)."""
    import setup
    m = setup.read_manifest(path)
    if m is None:
        return 'runtime package refused: %s is not a runtime package or cannot be read (a broken download?)' % path
    return setup.runtime_mismatch(m)


def runtime_local(a):
    """Will a prebuilt runtime package be used (no download, no writes)? Then the MSVC Build Tools are not needed.
    A package on disk is checked against this copy (runtime_fit); the pinned Release asset not downloaded yet counts."""
    if a.no_runtime:
        return False
    p = local_runtime_candidate(a)
    if p:
        return runtime_fit(p) is None
    if a.runtime:
        return False
    return bool(RUNTIME_RELEASE[0] and RUNTIME_RELEASE[1])


def nsz_temp_gb(a):
    """Free space the .nsz decompression into <build>\\nsz_cache needs for a while (precheck.nsz_temp_gb); 0 with a dump folder."""
    import precheck
    return 0.0 if a.dump else precheck.nsz_temp_gb([a.base, a.update])


def recorded_dump():
    """(0.2.65) the game files this install already uses, if they are still whole: the dump recorded by the last run
    (install_state.json inputs.dump) or the setup's own (state.json dump.romfs). An install whose dump lies outside its build
    folder (chosen by hand, or <build>\\dump_shared) was counted as having none: 17 GB more asked at every update."""
    found = []
    try:
        with open(STATE_FILE, encoding='utf-8') as f:
            found.append((json.load(f).get('inputs') or {}).get('dump'))
    except (OSError, ValueError, AttributeError):
        pass
    try:
        with open(os.path.join(BUILD, 'state.json'), encoding='utf-8') as f:
            romfs = (json.load(f).get('dump') or {}).get('romfs')
        found.append(os.path.dirname(os.path.normpath(romfs)) if romfs else None)
    except (OSError, ValueError, AttributeError, TypeError):
        pass
    for d in found:
        try:
            if d and usable_dump(d):
                return d
        except Exception:                   # a check of an old record must never stop the installer
            pass
    return None


def sources_check_on():
    """(fix/setup-0278) SSBU_SOURCES_CHECK=0: as 0.2.77 (a missing file of the sources stops a step with Python's own error)."""
    return os.environ.get('SSBU_SOURCES_CHECK', '1') not in ('', '0')


SOURCES_HINT = ('An antivirus or a cleaning program may have removed it. Press Resume in the SSBU Arena launcher (or Retry): it '
                'downloads the missing files of SSBU Arena again. If it comes back, allow SSBU Arena\'s folder in the antivirus, or '
                'download SSBU-Arena.exe again into a new folder.')


def missing_sources():
    """(fix/setup-0278) the files of this copy's release that are not there: <repo>\\build\\update_manifest.json (written by the
    launcher's first install and scripts/update.py: every file of the release's sources) against the folder. update.py's
    protected paths are left out. [] for a git checkout, without a manifest, or with SSBU_SOURCES_CHECK=0."""
    if not sources_check_on() or os.path.exists(os.path.join(REPO, '.git')):
        return []
    try:
        with open(os.path.join(REPO, 'build', 'update_manifest.json'), encoding='utf-8') as f:
            files = json.load(f).get('files')
    except (OSError, ValueError, AttributeError):
        return []
    if not isinstance(files, dict):
        return []
    protected = ('.git', 'build', 'deps', 'config', 'saves', 'build_location.txt')
    miss = []
    for rel in sorted(files):
        first = rel.split('/')[0].lower()
        if first in protected or first.startswith('userdata') or '..' in rel.split('/') or ':' in rel:
            continue
        if not os.path.isfile(os.path.join(REPO, *rel.split('/'))):
            miss.append(rel.replace('/', '\\'))
    return miss


def sources_stop(missing):
    return Stop('a file of SSBU Arena\'s setup is missing: %s%s' % (missing[0], ' (and %d more)' % (len(missing) - 1) if len(missing) > 1 else ''),
                SOURCES_HINT, action='sources')


def repo_file_missing(e):
    """(fix/setup-0278) a FileNotFoundError on a file of the sources (not of the install location, deps or the game files):
    its path relative to the repository, else None"""
    name = getattr(e, 'filename', None)
    if not sources_check_on() or not isinstance(e, FileNotFoundError) or not isinstance(name, str):
        return None
    try:
        full = os.path.normcase(os.path.abspath(name))
        repo = os.path.normcase(os.path.abspath(REPO)) + os.sep
        if not full.startswith(repo):
            return None
        for other in (BUILD, DEPS, os.path.join(REPO, 'build')):
            if full.startswith(os.path.normcase(os.path.abspath(other)) + os.sep):
                return None
        return os.path.relpath(os.path.abspath(name), REPO)
    except (ValueError, OSError):
        return None


def sources_module_on():
    """(fix/setup-0279) SSBU_SOURCES_MODULE=0: as 0.2.78 (a missing module of the sources stops a step with Python's own
    "ModuleNotFoundError: No module named ..."). Off with SSBU_SOURCES_CHECK=0 too."""
    return sources_check_on() and os.environ.get('SSBU_SOURCES_MODULE', '1') not in ('', '0')


# the Python packages of requirements.txt (their import names): a missing one is the packages step's matter, not the sources'
_PACKAGES = ('numpy', 'lz4', 'zstandard', 'PIL', 'unicorn', 'capstone', 'Crypto', 'Cryptodome', 'pip', 'setuptools')


def repo_module_missing(e):
    """(fix/setup-0279) a ModuleNotFoundError for a module of SSBU Arena's own scripts (0.2.78 report: "No module named
    'shared_gamedata'" at the PC check of an install whose scripts\\shared_gamedata.py was never unpacked): its file relative to
    the repository (scripts\\<name>.py, or tools\\lifter\\<name>.py when the manifest says so), else None. A module of the
    manifest, or, without a manifest, any top-level module that is neither in Python's standard library nor one of the packages
    of requirements.txt and that is not there."""
    if not sources_module_on() or not isinstance(e, ModuleNotFoundError):
        return None
    name = getattr(e, 'name', None)
    if not isinstance(name, str) or not name:
        return None
    top = name.split('.')[0]
    if top in _PACKAGES or top in getattr(sys, 'stdlib_module_names', ()) or top in sys.builtin_module_names:
        return None
    files = None
    try:
        with open(os.path.join(REPO, 'build', 'update_manifest.json'), encoding='utf-8') as f:
            files = json.load(f).get('files')
    except (OSError, ValueError, AttributeError):
        files = None
    cands = ['scripts/%s.py' % top, 'scripts/%s/__init__.py' % top]
    if isinstance(files, dict):
        listed = [c for c in cands if c in files] + sorted(r for r in files if r.endswith('/%s.py' % top) and r.count('/') <= 2)
        if not listed:
            return None
        cands = listed
    if any(os.path.isfile(os.path.join(REPO, *c.split('/'))) for c in cands):
        return None                              # it is there: the error is another one (a module it imports)
    return cands[0].replace('/', '\\')


def step_precheck(cx):
    import precheck
    # (fix/setup-0278) a file of the sources missing (runtime\game_data.h: "FileNotFoundError" at this step): said as such
    miss = missing_sources()
    if miss:
        say('   files of SSBU Arena missing: %s' % ', '.join(miss[:20]) + (' ...' if len(miss) > 20 else ''))
        if cx.a.dry_run:
            cx.blockers.append(sources_stop(miss).msg)
            return 'dry', 'would stop: ' + sources_stop(miss).msg
        raise sources_stop(miss)
    was = game_move.old_install(BUILD)
    own = usable_dump(os.path.join(BUILD, 'dump'))
    if was and not (own or cx.a.dump or cx.a.base or cx.a.update or shared_source(cx.a)[0]):
        # an update (or a repair) of an install made from 13.0.2 / 13.0.4, without the files of 13.0.5: nothing is begun
        if not cx.a.dry_run:
            raise old_game_stop(was)
        cx.blockers.append(old_game_stop(was).msg)
        return 'dry', 'would stop: ' + old_game_stop(was).msg
    if was:
        nxt = game_move.next_dir(BUILD)
        mine = Stop('%s is there already and SSBU Arena did not make it' % nxt,
                    'The new game is built in a folder with that name, which is deleted at the end. Rename yours or move it elsewhere, then press Resume (or start the installer again).')
        if cx.a.dry_run:
            if game_move.foreign_next(BUILD):
                cx.blockers.append(mine.msg)
                return 'dry', 'would stop: ' + mine.msg
        else:
            if game_move.foreign_next(BUILD):
                raise mine
            try:
                game_move.begin(BUILD)
            except OSError as e:
                raise Stop('the folder for the new game cannot be made: %s (%s)' % (nxt, e), 'Choose an install location you can write to, or free it, then start again.')
        say('   the game there was made from %s: the new one is built beside it, it takes its place when it is ready' % was)
    dump = cx.a.dump or own
    if not dump and not was and precheck.update_disk_rule():
        dump = recorded_dump()              # (0.2.65, SSBU_UPDATE_DISK_CHECK) the game files the install already reads
    if not dump:
        root, _ = shared_source(cx.a)
        dump = root                         # (shared game data: no 17 GB dump in the install location)
    say('   install location: %s%s' % (BUILD, ' (the default)' if build_location.same(BUILD, build_location.default(REPO)) else ''))
    res = precheck.checks(BUILD, need_msvc=not runtime_local(cx.a), dump_dir=dump, temp_gb=0.0 if dump else nsz_temp_gb(cx.a))
    for c in res:
        say('   %-4s %s: %s' % (c['level'].upper(), c['what'], c['msg']))
    fails = ['%s: %s' % (c['what'], c['msg']) for c in res if c['level'] == 'fail']
    warns = [c['what'] for c in res if c['level'] == 'warn']
    if fails:
        if cx.a.dry_run:
            cx.blockers.append('PC check: ' + '; '.join(fails))
            return 'dry', 'would stop: ' + '; '.join(fails)
        raise Stop('this PC cannot run the installer: ' + '; '.join(fails), 'Fix the point above (or use another PC) and start the installer again.')
    return 'done', 'all fine' + (' (warnings: %s)' % ', '.join(warns) if warns else '')


# ------------------------------------------------------------------------------------------------------ 3. packages
def in_private_python():
    deps_py = os.path.normcase(os.path.join(DEPS, 'python')) + os.sep
    return (os.path.normcase(os.path.abspath(sys.prefix)) + os.sep).startswith(deps_py)


# (fix/install-repair) pip's pinned wheel, as scripts/bootstrap.ps1 and tools/launcher/arena/PythonSetup.cs have it (tests/install_repair_test.py)
PIP_NAME = 'pip-26.2.1-py3-none-any.whl'
PIP_URL = 'https://files.pythonhosted.org/packages/f3/6e/1736e5b4ae2b778ef2f81c47d797de9f891d4d8acb047a24ca37a60294dd/' + PIP_NAME
PIP_SHA = '71138adf1f4ca900cdb7d289c21b7494329f2332b6d85f0e1c42108c0384ed3e'
SCRIPT_DIR_PTH = ("import sys, os; a = sys.argv[0] if sys.argv else ''; "
                  "(a and os.path.isfile(a) and sys.path.insert(0, os.path.dirname(os.path.abspath(a))))")


def repair_on():
    """(fix/install-repair) SSBU_INSTALL_REPAIR=0: a damaged pip is not put back, a damaged state.json / manifest.json stops the
    setup (setup.py), as 0.2.95"""
    return os.environ.get('SSBU_INSTALL_REPAIR', '1') not in ('', '0')


def pip_damage(site_dir):
    """what is wrong with the pip unpacked in site_dir, by its own list of files (RECORD: a name and a SHA-256 each), or None. A setup
    closed while pip was being unpacked leaves half of it, and `pip --version` can still answer then"""
    infos = [n for n in os.listdir(site_dir) if re.fullmatch(r'pip-[\w.]+\.dist-info', n)] if os.path.isdir(site_dir) else []
    if len(infos) != 1:
        return 'it is not there whole' if not infos else 'two of them are there'
    try:
        with open(os.path.join(site_dir, infos[0], 'RECORD'), encoding='utf-8', newline='') as f:
            rows = [r for r in csv.reader(f) if len(r) == 3 and r[1].startswith('sha256=')]
    except (OSError, ValueError, csv.Error):
        rows = []
    if not any(r[0] == 'pip/__main__.py' for r in rows):
        return 'its list of files is missing or damaged'
    for name, sha, _ in rows:
        try:
            with open(os.path.join(site_dir, *name.split('/')), 'rb') as f:
                got = base64.urlsafe_b64encode(hashlib.sha256(f.read()).digest()).decode().rstrip('=')
        except OSError:
            return '%s is missing' % name
        if got != sha[len('sha256='):]:
            return '%s is damaged' % name
    return None


def pip_again(why):
    """deps\\python's pip from its wheel again (build\\downloads, else python.org's package site; SHA-256 checked), with what
    bootstrap.ps1 does around it: a setup stopped there left these out too. Only files of our own private Python"""
    py_dir = os.path.join(DEPS, 'python')
    site_dir = os.path.join(py_dir, 'Lib', 'site-packages')
    say('   pip in %s is damaged (%s): it is put there again' % (site_dir, why))
    whl = os.path.join(REPO, 'build', 'downloads', PIP_NAME)
    try:
        if not os.path.isfile(whl) or hashlib.sha256(open(whl, 'rb').read()).hexdigest() != PIP_SHA:
            os.makedirs(os.path.dirname(whl), exist_ok=True)
            say('   downloading %s' % PIP_URL)
            https.save(PIP_URL, whl + '.part')
            got = hashlib.sha256(open(whl + '.part', 'rb').read()).hexdigest()
            if got != PIP_SHA:
                os.remove(whl + '.part')
                raise Stop("Python's package installer (pip) does not match its SHA-256 (got %s): refused" % got, 'Start the installer again.')
            os.replace(whl + '.part', whl)
    except (OSError, http.client.HTTPException) as e:
        raise Stop("Python's package installer (pip) in %s is damaged and could not be downloaded again (%s)" % (py_dir, e),
                   'Check the internet connection and start again.')
    try:
        for pth in glob.glob(os.path.join(glob.escape(py_dir), 'python*._pth')):          # site-packages on
            with open(pth, encoding='ascii', errors='replace') as f:
                was = f.read()
            now = re.sub(r'(?m)^[ \t]*#[ \t]*import site', 'import site', was)
            if now != was:
                with open(pth, 'w', encoding='ascii', errors='replace') as f:
                    f.write(now)
        for n in os.listdir(site_dir) if os.path.isdir(site_dir) else []:
            if n == 'pip' or re.fullmatch(r'pip-[\w.]+\.dist-info', n):
                shutil.rmtree(os.path.join(site_dir, n), ignore_errors=True)
        os.makedirs(site_dir, exist_ok=True)
        with zipfile.ZipFile(whl) as z:
            z.extractall(site_dir)
        pth = os.path.join(site_dir, 'ssbu_scriptdir.pth')
        if not os.path.isfile(pth) or not os.path.getsize(pth):
            with open(pth, 'w', encoding='ascii') as f:
                f.write(SCRIPT_DIR_PTH + '\n')
    except OSError as e:
        raise Stop("Python's package installer (pip) in %s is damaged and could not be put there again (%s)" % (py_dir, e),
                   "Close SSBU Arena's other windows, allow its folder in your antivirus, then start the installer again.")
    bad = pip_damage(site_dir)
    if bad:
        raise Stop("Python's package installer (pip) in %s is damaged again right after it was put there (%s)" % (py_dir, bad),
                   "An antivirus may be removing its files: allow SSBU Arena's folder in it, then start the installer again.")
    if site_dir not in sys.path:
        site.addsitedir(site_dir)


def step_packages(cx):
    missing = []
    for p in PKGS:
        mod = {'Pillow': 'PIL', 'pycryptodome': 'Crypto'}.get(p, p)
        try:
            __import__(mod)
        except ImportError:
            missing.append(p)
    if not missing:
        return 'skip', 'all there'
    if cx.a.dry_run:
        return 'dry', 'would install with pip: ' + ' '.join(missing)
    req = os.path.join(REPO, 'requirements.txt')
    cmd = [sys.executable, '-m', 'pip', 'install'] + ([] if in_private_python() else ['--user'])
    cmd += ['-r', req] if os.path.isfile(req) else missing
    say('   installing %s' % ' '.join(missing))
    rc, tail = stream(cmd, prefix='   ')
    if rc and repair_on() and os.name == 'nt' and in_private_python():
        # (fix/install-repair) a half unpacked pip ("No module named 'pip._vendor.rich'", 0.2.93) was called a missing internet
        # connection, at every try: put back once, then asked once more
        why = pip_damage(os.path.join(DEPS, 'python', 'Lib', 'site-packages'))
        if why:
            pip_again(why)
            rc, tail = stream(cmd, prefix='   ')
            importlib.invalidate_caches()
    if rc:
        raise Stop('pip could not install %s (code %d)' % (' '.join(missing), rc), 'Check the internet connection and start again.')
    return 'done', 'installed ' + ' '.join(missing)


# ------------------------------------------------------------------------------------------------------ 4. inputs
SHARED_DUMP = 'dump_shared'


def shared_mode(a):
    """--shared-data (or SSBU_SHARED_DATA): 'off' (the default: Arena's own dump, as before), 'auto' (an OpenSmash Ultimate
    install this PC remembers) or an OpenSmash install folder. Without either, an install that already reads shared data
    (install_state.json: its dump is <build>\\dump_shared) keeps 'auto', so Resume / Repair link again after an OpenSmash
    update instead of falling back to a 17 GB copy; --shared-data off goes back to the own copy."""
    mode = getattr(a, 'shared_data', None) or os.environ.get('SSBU_SHARED_DATA')
    if not mode:
        try:
            with open(STATE_FILE, encoding='utf-8') as f:
                was = (json.load(f).get('inputs') or {}).get('dump') or ''
            if was and os.path.normcase(os.path.abspath(was)) == os.path.normcase(os.path.join(BUILD, SHARED_DUMP)):
                mode = 'auto'
        except (OSError, ValueError, AttributeError):
            pass
    return (mode or 'off').strip() or 'off'


def shared_source(a):
    """(the OpenSmash install whose game data this install can read, None) or (None, why not; None when sharing is off).
    Only reading: nothing is written in OpenSmash's folder (scripts/shared_gamedata.py)."""
    mode = shared_mode(a)
    if mode.lower() == 'off':
        return None, None
    import shared_gamedata as sg
    roots = sg.find([] if mode.lower() == 'auto' else [mode])
    if not roots:
        return None, ('no OpenSmash Ultimate install found on this PC' if mode.lower() == 'auto' else
                      '%s is not an OpenSmash Ultimate install' % mode)
    why = None
    for r in roots:
        try:
            sg.check(r)
            return r, None
        except sg.NotUsable as e:
            why = '%s: %s' % (r, e)
    return None, why


def step_shared(cx):
    """--shared-data: the linked dump <build>\\dump_shared (about 90 MB: exefs copy, .nrr, fonts, romfs\\data.arcl) that reads
    the game data of an OpenSmash install in place. -> a note, or None when it is not used (the normal dump steps go on)."""
    root, why = shared_source(cx.a)
    if not root:
        cx.shared_why = why                 # (fix/shared-install) said again if the install then stops for want of game files
        return ('shared game data not used: %s' % why) if why else None
    import shared_gamedata as sg
    out = os.path.join(BUILD, SHARED_DUMP)
    try:
        with open(os.path.join(out, 'shared_from.json'), encoding='utf-8') as f:
            rec = json.load(f)
    except (OSError, ValueError):
        rec = {}
    # (os-light-fast) a link whose whole read was still to come (an install stopped during the build) is made again
    same = (rec.get('root') and os.path.normcase(rec['root']) == os.path.normcase(root) and not sg.status(out)
            and not rec.get(getattr(sg, 'LATE_KEY', 'late_check')))
    if cx.a.dry_run:
        cx.dump = out
        return 'would %s the game data of OpenSmash Ultimate in %s (%s, no 17 GB copy)' % ('keep using' if same else 'link to', root, out)
    if not same:
        say('   linking to the game data of OpenSmash Ultimate in %s (read in place, nothing written there)' % root)
        # (fix/shared-install) strict: the install reads all of data.arc once through the new link (1-3 minutes) and links only
        # when it is the build's own byte for byte (ARC_SHA256); SSBU_SHARED_VERIFY=quick: the fingerprint check alone
        verify = os.environ.get('SSBU_SHARED_VERIFY', 'full' if sg.strict() else '')
        # (os-light-fast) the whole read beside the build (late_start); before it as before when an earlier one failed
        late = verify == 'full' and shared_late_on() and not os.path.isfile(os.path.join(BUILD, SHARED_LATE_FAILED))
        try:
            rec = sg.make(root, out, full=verify == 'full' and not late, say=say)
        except sg.NotUsable as e:
            # (fix/launcher-0277) the whole read proved the data wrong (more likely now that OpenSmash's unconfirmed blocks are not
            # refused at once): not shared, the normal dump steps go on, as for any other refusal (0.2.76: a traceback)
            cx.shared_why = '%s: %s' % (root, e)
            if isinstance(e, getattr(sg, 'Damaged', ())):
                cx.shared_damaged = e       # (fix/0281) said as damaged if no own game files are found either (step_inputs)
                say_unverified(e)
            return 'shared game data not used: %s' % cx.shared_why
        if verify == 'full' and not late:
            try:
                os.remove(os.path.join(BUILD, SHARED_LATE_FAILED))
            except OSError:
                pass
        if late and not rec.get('sha256'):                 # (make reads it all itself when OpenSmash left blocks unconfirmed)
            rec = sg.mark_late(out)
            late_start(cx, out)
    cx.dump = out
    try:                                 # a build made from another game version: built again from the conversion on
        with open(os.path.join(work_build(), 'state.json'), encoding='utf-8') as f:
            was = json.load(f).get('game_version')
        if was and was != rec.get('version'):
            cx.setup_args += ['--from', 'convert']
            say('   the game was built for %s, OpenSmash has %s: it is built again' % (was, rec.get('version')))
    except (OSError, ValueError):
        pass
    own = os.path.join(BUILD, 'dump')
    if usable_dump(own):
        say('   note: the installer\'s own copy of the game data, %s (about 17 GB), is not used any more while the data is '
            'shared; it is kept (delete it to free the space, or run the installer with --shared-data off to go back to it)' % own)
    return 'game data shared with OpenSmash Ultimate (%s, %s): %s' % (root, rec.get('version'), out)


# (os-light-fast) SSBU_SHARED_LATE (default 1; 0 = as before): the whole read of data.arc that links the shared game data
# (1-3 minutes, SSBU_SHARED_VERIFY full) runs beside the build instead of before it: the link is made with the fingerprint
# checks (header, file table, 64 samples) and marked; the build goes on; step_build waits for the read at its end and stops the
# install when data.arc is not the build's own: the link is removed, every build step from the conversion on is to run again and
# SHARED_LATE_FAILED makes the next install read it whole first (then the refusal sends it to the normal dump steps, as before).
SHARED_LATE_FAILED = 'shared_late_failed.txt'


def shared_late_on():
    return os.environ.get('SSBU_SHARED_LATE', '1') not in ('', '0')


def say_unverified(err):
    """(fix/0292-arc7) the blocks OpenSmash could not confirm, as its romfs.unverified.txt lists them (block, image offset, what
    each holds: data.arc offsets and path hashes only), into the installer's log: the logs a report sends then say which blocks
    (14 reports from 9 PCs had 7 each, and no report said which)"""
    lines = getattr(err, 'listing', None) or []
    if lines:
        say('   the blocks OpenSmash could not confirm (its romfs.unverified.txt):')
        for l in lines:
            say('     ' + l)


def late_start(cx, out):
    import shared_gamedata as sg
    res = {}

    def work():
        try:
            res['rec'] = sg.verify_late(out)
        except (sg.NotUsable, OSError, ValueError, KeyError) as e:
            res['err'] = e
    t = threading.Thread(target=work, name='arc-late', daemon=True)
    t.start()
    cx.arc_late = (t, out, res)
    say('   data.arc is read whole beside the build (its SHA-256 is checked before the install ends)')


def late_join(cx):
    """the whole read started by late_start: waits for it; Stop when data.arc was not the build's own"""
    late = getattr(cx, 'arc_late', None)
    if not late:
        return
    t, out, res = late
    t0 = time.time()
    t.join()
    cx.arc_late = None
    if 'rec' in res:
        say('   data.arc read whole beside the build: game %s\'s own (SHA-256, %.0f s; waited %.0f s for it)'
            % (res['rec'].get('version'), res['rec'].get('full_read_secs', 0), time.time() - t0))
        return
    err = res.get('err', 'the read stopped')
    early = getattr(cx, 'menu_early', None)
    if early:
        early[0].join()                                 # (it reads data.arc through the link)
    shutil.rmtree(out, ignore_errors=True)
    try:
        with open(os.path.join(BUILD, SHARED_LATE_FAILED), 'w', encoding='utf-8') as f:
            f.write('%s %s\n' % (time.strftime('%Y-%m-%d %H:%M:%S'), err))
        p = os.path.join(work_build(), 'state.json')
        with open(p, encoding='utf-8') as f:
            state = json.load(f)
        for s in SETUP_STEPS[SETUP_STEPS.index('convert'):]:
            state.get('done', {}).pop(s, None)
        with open(p, 'w', encoding='utf-8') as f:
            json.dump(state, f, indent=1)
    except (OSError, ValueError):
        pass
    import shared_gamedata as sg
    if isinstance(err, getattr(sg, 'Damaged', ())):         # (fix/0281) said as damaged, with what fixes it
        say_unverified(err)
        raise Stop('%s; the build made from it is not used' % err, getattr(err, 'hint', sg.DAMAGED_HINT), sg.DAMAGED_ACTION,
                   err.details)
    raise Stop('the game data of OpenSmash Ultimate is not usable: %s; the build made from it is not used' % err,
               'Check or repair the game data in OpenSmash Ultimate (or give the installer your own game files), then press '
               'Install again: data.arc is then checked whole first and the game is built again.')


def arc_complete(path):
    """data.arc is whole: its header's tables lie inside the file and the file-system table is all there. A dump cut short
    (a full disk, the window closed) leaves a data.arc with a good header and a missing end (testers, 2026-10-20)."""
    import struct
    sys.path.insert(0, os.path.join(REPO, 'tools', 'nro'))
    import arc_file                     # data.arc, or data.arcl (shared game data: scripts/shared_gamedata.py)
    try:
        size = arc_file.arc_size(path)
        with arc_file.open_arc(path) as f:
            magic, stream, files, shared, fs, search, _ = struct.unpack('<7Q', f.read(0x38))
            if magic != 0xABCDEF9876543210 or max(stream, files, shared, fs, search) + 16 > size:
                return False
            f.seek(fs)
            m, _, comp, _ = struct.unpack('<4I', f.read(16))
            return m == 0x10 and fs + 16 + comp <= size
    except (OSError, struct.error):
        return False


def dump_ok(d):
    return all(os.path.isdir(os.path.join(d, s)) for s in ('exefs', 'romfs')) and arc_complete(os.path.join(d, 'romfs', 'data.arc'))


def usable_dump(d):
    """d when it is a whole dump and not of a game version refused now, else None"""
    return d if dump_ok(d) and not game_move.refused(dump_game_build(d)) else None


# (fix/arc-integrity-0278) SSBU_ARC_FULLHASH (default 1; 0 = as 0.2.77: header and tables only): a plain data.arc of the dump the
# build uses (the installer's own build\dump or a --dump folder) is read whole once and must have the SHA-256 of its game build
# (shared_gamedata.ARC_SHA256, the same reference the shared game data is checked against). A data.arc whose header, tables and
# size are right but whose inside is wrong (a player's 13.0.5 dump, 2026-11-26: 1014 of 13196 zstd frames not decodable, then a
# read at a garbage offset and a null crash at every start) passed every check of 0.2.76 / 0.2.77. The result is kept in
# install_state.json ('arc_hash', by path, size and date), so it is read once per install and again only when the file changes.
# A build without a reference hash (13.0.2) is not checked (said so). The linked archive (data.arcl) is checked by
# shared_gamedata.make; the light archive (data.arcp) has no whole data.arc to check.
def arc_fullhash_on():
    return os.environ.get('SSBU_ARC_FULLHASH', '1').strip() != '0'


def dump_game_build(dump):
    """the game build of a dump's exefs\\main ('13.0.4', ...), None when unknown"""
    import shared_gamedata as sg
    try:
        return sg.GAME_BUILDS.get(sg.nso_text_size(os.path.join(dump, 'exefs', 'main')))
    except Exception:                            # noqa: BLE001 (an unreadable main: the setup's own checks say why later)
        return None


def arc_stamp(path):
    st = os.stat(path)
    return [os.path.normcase(os.path.abspath(path)), st.st_size, st.st_mtime_ns]


def arc_sha256(path, size, say_every=0.1):
    """SHA-256 of a whole file, read in 16 MB pieces; progress lines (and the window's progress events) every ~10 %"""
    h, done, nxt, t0 = hashlib.sha256(), 0, say_every, time.time()
    with open(path, 'rb', buffering=0) as f:
        while True:
            b = f.read(16 << 20)
            if not b:
                break
            h.update(b)
            done += len(b)
            if size and done >= nxt * size:
                while done >= nxt * size:
                    nxt += say_every
                el = time.time() - t0
                say('   data.arc: %d %% read (%.0f s, %.0f MB/s)' % (100 * done // size, el, done / 1048576.0 / max(el, 0.001)))
                PROG.emit(ev='progress', id='dump', done=int(done >> 20), total=int(size >> 20))
    return h.hexdigest(), done, time.time() - t0


def check_arc_whole(cx, dump):
    """(SSBU_ARC_FULLHASH) -> a note for the step's message; raises Stop when data.arc is not its build's own. Cached."""
    if not arc_fullhash_on() or cx.a.dry_run:
        return ''
    arc = os.path.join(dump, 'romfs', 'data.arc')
    if not os.path.isfile(arc):                  # data.arcl (shared: shared_gamedata.make checks it) or data.arcp (light archive)
        return ''
    import shared_gamedata as sg
    version = dump_game_build(dump)
    want = sg.ARC_SHA256.get(version or '')
    if not want:
        return 'data.arc not checked whole (no reference SHA-256 for game build %s)' % (version or 'unknown')
    stamp = arc_stamp(arc)
    rec = cx.st.d.get('arc_hash') or {}
    if rec.get('stamp') == stamp and rec.get('version') == version and rec.get('sha256'):
        got, how = rec['sha256'], 'checked before'
    else:
        say('   checking data.arc as a whole against game %s (%.1f GB, read once: a minute or two on an SSD, more on a hard disk)'
            % (version, stamp[1] / 2 ** 30))
        got, n, secs = arc_sha256(arc, stamp[1])
        if n != stamp[1]:
            raise Stop('data.arc (%s) could not be read to its end (%d of %d bytes)' % (arc, n, stamp[1]),
                       'Check the drive (a failing disk or a cable), then press Install again.')
        cx.st.d['arc_hash'] = {'stamp': stamp, 'version': version, 'sha256': got, 'secs': round(secs, 1),
                               'ok': got == want, 'at': time.strftime('%Y-%m-%d %H:%M')}
        cx.st.save()
        how = 'read in %.0f s' % secs
    if got == want:
        return 'data.arc is game %s\'s own (SHA-256, %s)' % (version, how)
    own = os.path.normcase(os.path.abspath(dump)) == os.path.normcase(os.path.join(BUILD, 'dump'))
    if own:                                      # the installer's own copy: made again from the game files at the next Install
        try:
            with open(os.path.join(dump, 'made_from.json'), 'w', encoding='utf-8') as f:
                json.dump({'key': 'damaged data.arc %s' % got}, f)
        except OSError:
            pass
    raise Stop('the game data file %s is damaged: its content is not game %s\'s (SHA-256 %s...), even '
               'where its size and file tables look right. The game would crash at start or later.' % (arc, version, got[:16]),
               ('Dump the game again: choose your base game (.xci / .nsp / .nsz) and the update %s file on the setup page and press '
                'Install; the installer makes its copy again. If it comes out damaged again, the base game file or the update file '
                'is not whole (dump it again from your console). An emulator\'s installed-content folder (loose .nca files) is not '
                'a base game file.' % version) if own else
               ('Dump the game again from your console (the RomFS with the update %s applied), or choose your base game and update '
                'files instead of the dump folder %s, then press Install again.' % (version, dump)))


def has_fonts(folder):
    fonts = os.path.join(folder, 'fonts')
    return os.path.isdir(fonts) and any(n.lower().endswith('.ttf') for n in os.listdir(fonts))


def under(path, folder):
    p, f = os.path.normcase(os.path.abspath(path)), os.path.normcase(os.path.abspath(folder))
    return p == f or p.startswith(f + os.sep)


# (fix/arc-integrity-0278) SSBU_BASE_GUESS (default 0; 1 = as 0.2.77): a base game folder that holds no package but loose .nca
# files (an emulator's nand\...\registered) is named as such in the stop, instead of the plain "not found".
def base_guess_strict():
    return os.environ.get('SSBU_BASE_GUESS', '0').strip() != '1'


def loose_nca_folder(d, depth=2, budget=4000):
    """the number of loose .nca files (or x.nca\\00 folders) in d and up to `depth` levels below; 0 if none or not a folder"""
    n, todo = 0, [(d, 0)]
    while todo and budget > 0:
        cur, k = todo.pop()
        try:
            names = os.listdir(cur)
        except OSError:
            continue
        budget -= len(names)
        for x in names:
            p = os.path.join(cur, x)
            if x.lower().endswith('.nca'):
                n += 1
            elif k < depth and os.path.isdir(p):
                todo.append((p, k + 1))
    return n


def step_inputs(cx):
    a, st = cx.a, cx.st
    notes = []
    ready = os.path.join(BUILD, 'dump')
    shared = step_shared(cx)               # (--shared-data on: wins over a --dump the window passes as well)
    if shared:
        notes.append(shared)
    if cx.dump:
        pass                                # the shared game data (step_shared)
    elif a.dump:
        for sub in ('exefs', 'romfs'):
            if not os.path.isdir(os.path.join(a.dump, sub)):
                raise Stop('the dump folder %s has no %s\\ inside' % (a.dump, sub), 'Choose the folder that holds exefs\\ and romfs\\.')
        given = dump_game_build(a.dump)
        if game_move.refused(given):
            raise Stop("the dump folder %s holds the game's update %s: SSBU Arena runs only the game's last update, 13.0.5" % (a.dump, given),
                       'Dump the game again with the update 13.0.5 installed, or choose your base game and %s instead of this folder.' % NEED_1305)
        cx.dump = a.dump
        notes.append('dump folder given with --dump: %s' % a.dump)
    elif usable_dump(ready) and (not (a.base or a.update) or dump_made_from(ready) in (None, made_from_key(a.base, a.update))):
        # 2026-10-20: the window always passes the game files it found, so "already there" never applied and every Resume
        # unpacked the game again; now a complete dump is kept when it was made from the same files (or has no record yet)
        cx.dump = ready
        notes.append('%s is already there (delete that folder to make it again)' % ready)
    cx.dlc = [p for p in a.dlc]
    if cx.dump and has_fonts(os.path.join(cx.dump, 'sysdata')):
        for n in notes:
            say('   ' + n)
        say('   system fonts: in the dump')
        _record_inputs(cx)
        return 'skip', '; '.join(notes) + '; fonts there, nothing else to look for'

    import find_inputs
    extras = [p for p in (a.base, a.update, a.firmware) + tuple(a.dlc) if p and os.path.exists(p)]
    r = find_inputs.scan(extras)
    say(find_inputs.summary(r))
    best = r['best']

    def choose(kind, given, items, label):
        if given:
            if os.path.isfile(given):
                return given, 'given'
            if os.path.isdir(given):
                sub = [x['path'] for x in items if under(x['path'], given)]
                if sub:
                    return sub[0], 'found inside the folder you gave'
            loose = loose_nca_folder(given) if kind == 'base' and base_guess_strict() else 0
            if loose:
                # (fix/arc-integrity-0278) an emulator's installed content (nand\...\registered: loose .nca files, no package):
                # say what it is; never take one of its .nca files as the base game (a player's dump from such a folder had a
                # data.arc damaged inside, 2026-11-26)
                cx.blockers.append('%s %s not found: that folder holds %d loose .nca files (an emulator\'s installed content), '
                                   'not a base game package; choose the base game\'s own .xci / .nsp / .nsz file' % (label, given, loose))
                return None, ''
            cx.blockers.append('%s %s not found' % (label, given))
            return None, ''
        return None, ''

    # firmware (fonts): given, or the best one found
    fw = a.firmware or best.get('firmware')
    cx.firmware = fw
    hit = next((x for x in r['firmware'] if fw and os.path.normcase(os.path.abspath(x['path'])) == os.path.normcase(os.path.abspath(fw))), None)
    cx.firmware_kind = hit['kind'] if hit else None
    if fw:
        notes.append('firmware: %s (%s)' % (fw, 'given' if a.firmware else 'found on this PC'))

    if not cx.dump and not (a.base or a.update) and best.get('dump'):
        cx.dump = best['dump']
        notes.append('dump: %s (a complete extracted dump found on this PC)' % cx.dump)
    if not cx.dump:
        base, why_b = choose('base', a.base, r['base'], 'base game')
        if not base and not a.base:
            base, why_b = best.get('base'), 'best match found on this PC (plain package preferred)'
        upd, why_u = choose('update', a.update, r['updates'], 'update')
        if upd and a.update and not a.dry_run:
            check_given_update(upd, base, r)
        if not upd and not a.update:
            ups = [u for u in r['updates'] if u['build']]
            near = [u for u in ups if base and os.path.dirname(u['path']) == os.path.dirname(base)]
            pick = (near or ups or [None])[0]
            if pick:
                upd, why_u = pick['path'], 'game %s, the newest found%s' % (pick['build'], ' next to the base game' if near else '')
        keys = a.keys or best.get('prod_keys')
        for what, v in (('the base game (.xci / .nsp / .nsz)', base), ("the game's update 13.0.5", upd), ('prod.keys', keys)):
            if not v:
                cx.blockers.append('missing: ' + what)
        if base:
            notes.append('base game: %s (%s)' % (base, why_b))
        if upd:
            notes.append('update: %s (%s)' % (upd, why_u))
        cx.base, cx.update, cx.keys = base, upd, keys
        if keys:
            notes.append('prod.keys: %s (%s)' % (keys, 'given' if a.keys else 'found on this PC'))
            home_keys = os.path.join(os.path.expanduser('~'), '.switch', 'prod.keys')
            if os.path.normcase(os.path.abspath(keys)) != os.path.normcase(home_keys):
                os.environ['SSBU_PROD_KEYS'] = os.path.abspath(keys)   # read by tools/extract/romfs_extract.py; no copy is made
                notes.append('(not in ~/.switch: the tools are told its place with SSBU_PROD_KEYS; no copy is made)')
            tk = best.get('title_keys')
            if tk and 'SSBU_TITLE_KEYS' not in os.environ and os.path.normcase(os.path.abspath(tk)) != os.path.normcase(
                    os.path.join(os.path.expanduser('~'), '.switch', 'title.keys')):
                os.environ['SSBU_TITLE_KEYS'] = os.path.abspath(tk)
    if not cx.dlc and best.get('dlc'):
        cx.dlc = list(best['dlc'])
    for n in notes:
        say('   ' + n)
    if cx.dlc:
        say('   DLC: %d package(s) noted; the base roster needs none' % len(cx.dlc))
    if cx.blockers and not a.dry_run:
        # the old dialogs: only now, when something is still missing, and only with a window available
        if not a.no_gui:
            ask_files(a)
            if a.dump or a.base or a.update:
                cx.blockers[:] = []
                a.firmware = a.firmware or cx.firmware
                return step_inputs(cx)
        shared_why = getattr(cx, 'shared_why', None)
        # (fix/install-launcher-errors) the blockers already say "missing: ..." (0.2.74 wrote "missing: missing: the update")
        what = '; '.join(b if b.startswith('missing: ') else 'missing: ' + b for b in cx.blockers)
        if a.no_gui:
            hint = ('Choose them on the setup page (File or Folder next to each), then press Install again. The update 13.0.5 is its '
                    'own .nsp / .nsz file (its name usually has [v2031616]), not the base game.')
            if shared_why:
                hint += (" OpenSmash Ultimate's game files can be used instead of a copy once OpenSmash's own installer has checked "
                         'them all (repair its game files in OpenSmash, then Install again here).')
        else:
            hint = ('Give them with --base / --update / --keys, or put the game files in Downloads / Documents and your '
                    'prod.keys in %USERPROFILE%\\.switch, then start again.')
        damaged = getattr(cx, 'shared_damaged', None)
        if damaged is not None:
            # (fix/0281) the cause first: OpenSmash's game data is damaged (2 blocks OpenSmash could not confirm and another SHA-256
            # were reported as "missing: the base game; the update; prod.keys", which sent a player to the wrong fix)
            import shared_gamedata as sg
            raise Stop('%s, and no game files of your own were found on this PC (%s)' % (damaged, what),
                       getattr(damaged, 'hint', sg.DAMAGED_HINT), sg.DAMAGED_ACTION, dict(damaged.details, missing=list(cx.blockers)))
        raise Stop(("OpenSmash Ultimate's game files cannot be used (%s), so SSBU Arena needs a copy of its own; " % shared_why
                    if shared_why else '') + what, hint)
    _record_inputs(cx)
    return 'done', '; '.join(notes) if notes else 'nothing found'


def check_given_update(upd, base, r):
    """(fix/install-launcher-errors) the update the player chose: the base game itself, or an update of a version this port does
    not run (13.0.3: "main is not a build this port knows" after ~20 minutes of unpacking, 2 reports of 0.2.74) -> Stop now"""
    same = base and os.path.normcase(os.path.abspath(upd)) == os.path.normcase(os.path.abspath(base))
    import find_inputs
    hit = next((u for u in r['updates'] + r['base'] if os.path.normcase(os.path.abspath(u['path'])) == os.path.normcase(os.path.abspath(upd))), None)
    if hit is None:
        try:
            hit = find_inputs.classify_game_file(upd)
        except Exception:      # (only names and headers are read: a file it cannot read is left to the unpack step)
            hit = None
    if same or (hit and hit.get('kind') == 'base'):
        raise Stop('the file chosen as the update is the base game itself (%s)' % os.path.basename(upd),
                   'Choose the update 13.0.5: a separate .nsp / .nsz file (its name usually has [v2031616] or 13.0.5), then press '
                   'Install again.')
    name = os.path.basename(upd)
    other = re.search(r'(?<![\d.])(13\.0\.[0-46-9]|1[0-2]\.\d\.\d|[1-9]\.\d\.\d)(?!\d|\.\d)', name)
    if hit and hit.get('kind') == 'update' and not hit.get('build') and (hit.get('version') is not None or other):
        ver = other.group(1) if other else 'v%s' % hit.get('version')
        ver += '' if other else update_age(hit.get('version'))
        raise Stop("the update you chose is version %s (%s): SSBU Arena runs only the game's last update, 13.0.5" % (ver, name),
                   'Choose the update 13.0.5 (its file name usually has [v2031616]), then press Install again.')


def update_age(version):
    """(0.2.93) what a title version number means to a player (5 reports of "v1310720" that said nothing to them): the number
    is the update's index x 65536 (13.0.2 = 28, 13.0.4 = 30, 13.0.5 = 31)"""
    try:
        n, rest = divmod(int(version), 65536)
    except (TypeError, ValueError):
        return ''
    if rest or n <= 0:
        return ''
    if n in (28, 29, 30):
        return ', that is 13.0.%d' % (n - 26)
    if n < 31:
        return ', an older update than 13.0.5'
    if n > 31:
        return ', a newer update than 13.0.5'
    return ''


def _record_inputs(cx):
    cx.st.d['inputs'] = {'dump': cx.dump, 'base': cx.base, 'update': cx.update, 'firmware': cx.firmware, 'dlc': cx.dlc,
                         'keys_file': cx.keys}          # paths only, never key values
    cx.st.save()


# ------------------------------------------------------------------------------------------------------ 5. dump
def ensure_fonts(cx, dump):
    """The system fonts: the dump's, else your firmware's, else the open-source ones of runtime\\fonts_open (the runtime stops,
    code 7, only without all three). -> extra setup.py arguments (--sysdata), [] if the dump has them or the open ones are used."""
    if has_fonts(os.path.join(dump, 'sysdata')):
        return []
    mine = os.path.join(BUILD, 'sysdata')
    if has_fonts(mine):
        return ['--sysdata', mine]
    fw = cx.firmware
    if fw and os.path.isdir(fw):
        out = os.path.join(mine, 'fonts')
        if cx.firmware_kind == 'fonts' or (not cx.firmware_kind and any(n.lower().endswith(('.ttf', '.bfttf', '.otf')) for n in os.listdir(fw))):
            os.makedirs(out, exist_ok=True)
            for n in os.listdir(fw):
                if n.lower().endswith(('.ttf', '.otf')):
                    shutil.copyfile(os.path.join(fw, n), os.path.join(out, n))
        else:
            say('   system fonts: extracting from the firmware %s' % fw)
            rc, _ = stream([sys.executable, os.path.join(REPO, 'tools', 'extract', 'fw_fonts.py'), fw, out], prefix='   ')
            if rc:                            # optional: the open-source fonts below are used instead (never a stop)
                say('   note: the system fonts could not be extracted from %s (code %d): the open-source fonts are used' % (fw, rc))
        if has_fonts(mine):
            return ['--sysdata', mine]
    # no firmware fonts: the open-source replacements the repository ships (runtime\fonts_open, README.md there: Open Sans,
    # Source Sans Pro, the yuzu project's icon font); setup.py stages them beside the exe, where nnpl.c looks for them
    shipped = os.path.join(REPO, 'runtime', 'fonts_open')
    if os.path.isdir(shipped) and sum(n.lower().endswith('.ttf') for n in os.listdir(shipped)) >= 7:
        say('   system fonts: no firmware given, the open-source fonts of runtime\\fonts_open are used (no Chinese, Japanese '
            'or Korean characters; a firmware folder adds your console\'s own)')
        return []
    raise Stop('no system fonts: neither a firmware nor the open-source fonts of runtime\\fonts_open (the game stops at start without)',
               'Restore runtime\\fonts_open (scripts/update.py, or tools/extract/open_fonts.py), or give your firmware folder (--firmware).')


def made_from_key(base, update):
    """The game files a dump comes from: names and sizes (no paths: the same files moved elsewhere still match)."""
    def one(p):
        try:
            return '%s:%d' % (os.path.basename(p).lower(), os.path.getsize(p) if os.path.isfile(p) else -1)
        except (OSError, TypeError):
            return str(p)
    return '%s|%s' % (one(base), one(update))


def dump_made_from(dump):
    try:
        with open(os.path.join(dump, 'made_from.json'), encoding='utf-8') as f:
            return json.load(f).get('key')
    except (OSError, ValueError):
        return None


def step_dump(cx):
    a = cx.a
    if cx.dump:
        if a.dry_run:
            fonts = has_fonts(os.path.join(cx.dump, 'sysdata'))
            return 'dry', 'would use the dump %s%s' % (cx.dump, '' if fonts else (' and add the system fonts from the firmware' if cx.firmware
                                                                       else ' with the open-source fonts of runtime\\fonts_open'))
        cx.setup_args += ensure_fonts(cx, cx.dump)
        whole = check_arc_whole(cx, cx.dump)
        return 'skip', 'using the dump %s%s' % (cx.dump, '; ' + whole if whole else '')
    if not (cx.base and cx.update):
        return 'dry', 'would stop: no base game / update'
    ext = os.path.join(REPO, 'tools', 'extract')
    out, part = os.path.join(BUILD, 'dump'), os.path.join(BUILD, 'dump.part')
    if a.dry_run:
        return 'dry', 'would make %s (about 17 GB, ~10 min) from %s + %s with dump_folder.py%s' % (
            out, os.path.basename(cx.base), os.path.basename(cx.update), '; a .nsz is first decompressed into %s (removed after)'
            % os.path.join(BUILD, 'nsz_cache') if cx.base.lower().endswith('.nsz') or cx.update.lower().endswith('.nsz') else '')
    os.makedirs(BUILD, exist_ok=True)
    env = dict(os.environ)
    own_cache = 'SSBU_TMP' not in env
    if own_cache:
        env['SSBU_TMP'] = os.path.join(BUILD, 'nsz_cache')      # romfs_extract.py unpacks an .nsz here (our own folder, removed after)
    say('   making %s (about 17 GB, several minutes)' % out)
    cmd = [sys.executable, os.path.join(ext, 'dump_folder.py'), cx.base, cx.update, part]
    if cx.firmware and os.path.isdir(cx.firmware) and cx.firmware_kind == 'nca-folder':
        cmd += ['--firmware', cx.firmware]
    rc, tail = stream(cmd, env=env, hb=lambda: ('dump', time.time() - PROG.t0.get('dump', time.time()), EST['dump']), prefix='   ')
    if rc:
        why = [l.strip() for l in (tail or []) if l.strip()][-3:]      # the extractor's own last lines: the real reason
        dlc = [l.strip()[len('NOT THE GAME: '):] for l in (tail or []) if l.strip().startswith('NOT THE GAME: ')]
        if dlc:                                                     # (0.2.85) a DLC (or another title) given as the game: dump_folder.py says which
            raise Stop('these are not the game files: %s' % ' | '.join(d.strip() for d in dlc),
                       'Choose the base game (title 01006A800016E000) and the update (title 01006A800016E800). The DLC packages are not needed.')
        raise Stop('the game files could not be unpacked (code %d): %s' % (rc, ' | '.join(why)),
                   'Check that prod.keys belongs to the same console as the game files, and that base and update are the same game.')
    if os.path.isdir(out) and not dump_ok(out):
        os.replace(out, out + '.old_%d' % int(time.time()))      # an unfinished dump of an older run: kept aside, not deleted
    rebuilt = False
    old = dump_game_build(out) if os.path.isdir(out) else None
    if game_move.refused(old):
        # the old game still reads it: set aside, deleted when the new game is ready (game_move.finish)
        try:
            say('   the unpacked game %s is set aside until the new one is ready: %s' % (old, game_move.dump_aside(BUILD, old)))
        except OSError as e:
            raise Stop('the unpacked game %s cannot be set aside (%s)' % (out, e), 'Close the game and the programs that use that folder, then press Resume.')
    if os.path.isdir(out) and dump_ok(out):
        # a complete dump made from OTHER game files (the player chose another update, e.g. 13.0.5 -> 13.0.4): the installer
        # made it, the new one replaces it, and the build is made again from the conversion on (a tester's switch to 13.0.4
        # kept the 13.0.5 dump and game, 2026-10-20)
        say('   the game files changed (%s): the old unpacked game is replaced and the game is built again' % os.path.basename(cx.update))
        shutil.rmtree(out, ignore_errors=True)
        rebuilt = True
    if not os.path.isdir(out):
        os.replace(part, out)
    if rebuilt:
        cx.setup_args += ['--from', 'convert']
    try:                                                         # what this dump was made from (Resume keeps it next time)
        with open(os.path.join(out, 'made_from.json'), 'w', encoding='utf-8') as f:
            json.dump({'key': made_from_key(cx.base, cx.update)}, f)
    except OSError:
        pass
    if own_cache:
        shutil.rmtree(env['SSBU_TMP'], ignore_errors=True)
    cx.dump = out
    cx.setup_args += ensure_fonts(cx, out)
    whole = check_arc_whole(cx, out)
    return 'done', '%s made%s' % (out, '; ' + whole if whole else '')


# ------------------------------------------------------------------------------------------------------ 6. tools
SUYU_BASE = 'https://raw.githubusercontent.com/suyu-emu/suyu-v0.0.4/c0dd2ff554327657f0c6318f29b740ac7e329ea0/'
# the two files of a yuzu-family source tree that tools/lifter/gen_sdktest.py reads (default Miis for the self-test), from a
# pinned commit of suyu (GPL-3.0); hashes of the files as GitHub serves them (LF line ends)
SUYU_FILES = {'src/core/hle/service/mii/types/raw_data.cpp': '0f5b10dcde4038024fffd6079d75cd4bad8d72486efcf1ffa06e6c779803c486',
              'src/core/hle/service/mii/mii_types.h': 'cf2e0c990b881c238f5b7fd823f33fe2c0a8d0846cdbf012ec6f702b1647f3e1'}


def fetch_suyu():
    dst = os.path.join(DEPS, 'suyu')
    for rel, sha in SUYU_FILES.items():
        out = os.path.join(dst, *rel.split('/'))
        if os.path.exists(out):
            continue
        with https.open_url(SUYU_BASE + rel, 120) as r:
            data = r.read()
        if hashlib.sha256(data).hexdigest() != sha:
            raise Stop('suyu %s: the download does not match its SHA-256: refused' % rel)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        open(out, 'wb').write(data)
    return dst


def fetch(name):
    url, sha, folder, probe = TOOLS[name]
    dst = os.path.join(DEPS, folder)
    if os.path.exists(os.path.join(dst, probe)):
        return dst
    if not sha:
        raise Stop('%s is missing and its download is not verified yet (no SHA-256 listed in scripts/install.py)' % name,
                   'Install it by hand (BUILDING.md) or give its folder to setup.py.')
    os.makedirs(DEPS, exist_ok=True)
    arc = os.path.join(DEPS, os.path.basename(url))
    say('   downloading %s' % url)
    https.save(url, arc)
    h = hashlib.sha256(open(arc, 'rb').read()).hexdigest()
    if h != sha:
        os.remove(arc)
        raise Stop('%s: the download does not match its SHA-256 (got %s): refused' % (name, h))
    if arc.endswith('.zip'):
        if os.path.isdir(dst):                  # an unfinished folder of an earlier try (no probe file in it): replaced
            shutil.rmtree(dst, ignore_errors=True)
        tmp = dst + '.tmp'
        with zipfile.ZipFile(arc) as z:
            z.extractall(tmp)
        inner = [os.path.join(tmp, d) for d in os.listdir(tmp)]
        shutil.move(inner[0] if len(inner) == 1 and os.path.isdir(inner[0]) else tmp, dst)
        shutil.rmtree(tmp, ignore_errors=True)
    else:                                       # the LLVM installer: silent, into deps\llvm
        try:
            subprocess.run([arc, '/S', '/D=' + dst], check=True)
        except OSError as e:                    # 740: it asks for administrator rights; Windows shows its Yes/No prompt
            if getattr(e, 'winerror', None) != 740:
                raise
            say('   the LLVM installer asks for administrator rights: answer Yes in the Windows prompt')
            ps = "Start-Process -FilePath '%s' -ArgumentList '/S','/D=%s' -Verb RunAs -Wait" % (arc.replace("'", "''"), dst.replace("'", "''"))
            subprocess.run(['powershell', '-NoProfile', '-Command', ps], check=True)
        if not os.path.exists(os.path.join(dst, 'bin', 'clang.exe')):
            raise Stop('LLVM was not installed into %s (was the Windows prompt answered No?)' % dst, 'Start the installer again.')
    os.remove(arc)
    return dst


def find_runtime(a, why=None):
    """The runtime package to use: --runtime, the pinned GitHub Release asset (downloaded into deps/ and checked), or a
    ssbu-runtime-*.zip / runtime folder already in deps/. None: build everything here (why, a list, gets the reason)."""
    why = why if why is not None else []
    if a.no_runtime:
        why.append('"Use the prebuilt runtime" is off (--no-runtime)')
        return None
    if a.runtime:
        if not os.path.exists(a.runtime):
            raise Stop('--runtime %s: not found' % a.runtime)
        return os.path.abspath(a.runtime)
    url, sha = RUNTIME_RELEASE
    if url and sha:
        dst = os.path.join(DEPS, os.path.basename(url))
        if not (os.path.isfile(dst) and hashlib.sha256(open(dst, 'rb').read()).hexdigest() == sha):
            os.makedirs(DEPS, exist_ok=True)
            say('   downloading the prebuilt runtime %s' % url)
            try:
                https.save(url, dst + '.part')
            except OSError as e:
                # (fix/0281) a built install keeps the package it was linked with (build\runtime, unpacked by setup.py): a repair or a
                # resume without GitHub uses it (setup.py checks it against these sources and refuses it if they changed) instead of
                # building everything here, which needs the MSVC Build Tools
                own = os.path.join(BUILD, 'runtime')
                if os.path.isfile(os.path.join(own, 'manifest.json')):
                    say('   the prebuilt runtime could not be downloaded (%s): the one this install already has is used (%s)' % (e, own))
                    return own
                say('   the prebuilt runtime could not be downloaded (%s): everything is built here instead' % e)
                why.append('the prebuilt runtime could not be downloaded from GitHub (%s): check the internet connection '
                           '(or a firewall / antivirus blocking github.com) and press Resume' % e)
                return None
            got = hashlib.sha256(open(dst + '.part', 'rb').read()).hexdigest()
            if got != sha:
                os.remove(dst + '.part')
                raise Stop('the prebuilt runtime does not match its SHA-256 (got %s): refused' % got)
            os.replace(dst + '.part', dst)
        # (os-light-fast) the packages of earlier releases (5 MB each, one per update: 39 in an install of the testers)
        for n in os.listdir(DEPS):
            if n.startswith('ssbu-runtime-') and n.endswith('.zip') and n != os.path.basename(dst):
                try:
                    os.remove(os.path.join(DEPS, n))
                except OSError:
                    pass
        return dst
    if os.path.isfile(os.path.join(DEPS, 'runtime', 'manifest.json')):
        return os.path.join(DEPS, 'runtime')
    zips = sorted((os.path.join(DEPS, n) for n in os.listdir(DEPS) if n.startswith('ssbu-runtime-') and n.endswith('.zip')),
                  key=os.path.getmtime) if os.path.isdir(DEPS) else []
    if not zips:
        why.append('no prebuilt runtime is published for this version of the project')
    return zips[-1] if zips else None


def probe_failure(stdout):
    """setup.py's "FAILED at step <s>: <message>" line -> the message ('' when there is none). Only that line counts:
    before 2026-10-20 any line with "runtime package" in it was taken for a refusal, and setup.py prints
    "  runtime package: <folder> (commit ...)" when it ACCEPTS the package, so a PC without LLVM yet (every new tester:
    LLVM is fetched only after this probe) was told the runtime cannot be used and then that MSVC is missing."""
    for line in stdout.splitlines():
        m = re.match(r'FAILED at step \w+: (.*)', line.strip())
        if m:
            return m.group(1).strip()
    return ''


# (fix/install-launcher-errors) Windows' own refusals in a failed step's output, said with what to do (0.2.74's reports: Smart
# App Control's "WinError 4551" came as "the tools check stopped: ~~~~^^^^", the last line of a Python traceback)
ENV_ERRORS = [
    (re.compile(r'WinError 4551|WinError 1260|Application Control policy|Control de aplicaciones|blocked by group policy', re.I),
     'Windows blocked a program the setup made or downloaded (Smart App Control or an Application Control policy: %s)',
     "SSBU Arena's game and its build tools are made on your PC and are not signed, so Smart App Control blocks them. Turn it off "
     '(Windows Security > App & browser control > Smart App Control settings > Off), then press Resume. On a work or school PC '
     'ask its administrator.'),
    (re.compile(r'WinError 225\]|contains a virus|potentially unwanted software', re.I),
     'an antivirus blocked a file of the setup (%s)',
     "Allow SSBU Arena's folder in your antivirus (Windows Security > Virus & threat protection > Manage settings > Exclusions), "
     'then press Resume.'),
    (re.compile(r'WinError 112\]|WinError 39\]|No space left on device|not enough space on the disk', re.I),
     'the drive is full (%s)',
     'Free some space on that drive (SSBU Arena needs about 25 GB in all), then press Resume: finished steps are skipped.'),
    (re.compile(r'WinError 32\]|being used by another process', re.I),
     'a file is used by another program (%s)',
     'Close the game, OpenSmash Ultimate and any program that may have the file open (an antivirus scan ends by itself), then '
     'press Resume.'),
    (re.compile(r'WinError 5\]|PermissionError: \[|Access is denied', re.I),
     'Windows refused access to a file (%s)',
     "Close the game and other programs, allow SSBU Arena's folder in your antivirus (Windows Security > Ransomware protection > "
     'Controlled folder access may block it), then press Resume.'),
]


def error_line(text):
    """The line of a failed step's output that says what happened: an exception's own line ("OSError: [WinError 4551] ..."),
    else the last line that is not a traceback's marker (~~~^^^), a "File ..." line or empty."""
    lines = [l.strip() for l in (text or '').splitlines()]
    for l in reversed(lines):
        if re.match(r'^[A-Za-z_][\w.]*(Error|Exception|Exit)\b.*:', l) or re.match(r'^(OSError|PermissionError|FileNotFoundError)\b', l):
            return l
    for l in reversed(lines):
        if l and not re.match(r'^[~^\s]+$', l) and not l.startswith('File "') and not l.startswith('Traceback'):
            return l
    return ''


def explain(text):
    """-> (msg, hint) when the output shows one of Windows' refusals (ENV_ERRORS), else None"""
    for rx, msg, hint in ENV_ERRORS:
        m = rx.search(text or '')
        if m:
            line = next((l.strip() for l in text.splitlines() if rx.search(l)), m.group(0))
            return msg % line[:240], hint
    return None


DAMAGED_MARK = 'damaged object file(s) removed'      # tools/lifter/build.py drop_damaged_objects
UNSTABLE_MARK = 'UNSTABLE MEMORY OR CPU'             # (fix/setup-0278) tools/lifter/build_opt.py unstable_end


def unstable_check_on():
    """(fix/setup-0278) SSBU_BUILD_UNSTABLE=0: as 0.2.77 (build_opt.py does not look, and the stop is the usual one)"""
    return os.environ.get('SSBU_BUILD_UNSTABLE', '1') not in ('', '0')


def unstable_stop(detail):
    return Stop('the build stopped: this PC\'s memory or CPU is unstable. The same game code came out different twice in a row '
                '(%s). A PC like this also crashes or goes out of sync in online matches.' % detail.rstrip('. ')[:300],
                'Usually an overclock or a memory profile (XMP / EXPO) that is not fully stable, overheating, or a failing memory '
                'module. Set the BIOS back to its defaults (or turn the memory profile off), check the memory (Windows Memory '
                'Diagnostic or MemTest86), then press Resume: the build goes on from where it was.')


def probe_runtime(dump, runtime, extra):
    """setup.py --only deps with the package (it unpacks and checks it in <build>\\runtime) -> (exit code, failure message)."""
    probe = [sys.executable, os.path.join(HERE, 'setup.py'), '--only', 'deps', '--build', work_build(), '--logs', os.path.join(BUILD, 'logs'), '--dump', dump, '--runtime', runtime] + extra
    r = subprocess.run(probe, capture_output=True, text=True, errors='replace')
    return r.returncode, probe_failure(r.stdout) or (r.stdout + r.stderr).strip()[-300:]


def msvc_found():
    vsw = os.path.join(os.environ.get('ProgramFiles(x86)', r'C:\Program Files (x86)'), 'Microsoft Visual Studio', 'Installer', 'vswhere.exe')
    return bool(os.path.exists(vsw) and subprocess.run([vsw, '-latest', '-products', '*', '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64',
                                                        '-property', 'installationPath'], capture_output=True, text=True).stdout.strip())


def msvc_stop(why):
    """The stop when the exe has to be built here and the MSVC Build Tools are missing: first WHY the prebuilt runtime is
    not used (that is what the user can usually fix), then how to get the Build Tools with a visible progress window."""
    lead = ('The prebuilt runtime cannot be used: %s. ' % why.rstrip('. ')) if why else ''
    return Stop(lead + 'Without it the whole game, its exe too, is built on this PC, and that needs the Microsoft C++ Build Tools, '
                'which are missing.',
                'Usually the fix is the point above (then press Resume). Otherwise install the Build Tools (free, about 3 GB on C:, '
                '5-15 minutes; Windows asks for administrator rights; Microsoft\'s installer shows its progress): press "Install '
                'Build Tools" below, or run this in a Command Prompt, then press Resume:  ' + MSVC_WINGET, action='msvc')


def llvm19_args():
    """['--llvm19', deps/llvm19] when LLVM 19's opt/llc are there or can be fetched; [] otherwise (optional: the build
    falls back to clang 9 -O1, slower, same result)"""
    try:
        d = fetch('llvm19')
        if llvm19_check_on():
            # (fix/setup-0278) fetch() looks for opt.exe only: llc.exe missing, or a program that does not run (an antivirus took
            # or blocked it) stopped the compile 16-19 minutes later with "file not found". Both started once; else the folder
            # is downloaded again, and if they still do not run the game is compiled with clang 9 -O1 (said)
            bad = llvm19_problem(d)
            if bad:
                say('   LLVM 19 opt/llc in %s cannot be used (%s): downloaded again' % (d, bad))
                shutil.rmtree(d, ignore_errors=True)
                d = fetch('llvm19')
                bad = llvm19_problem(d)
                if bad:
                    say('   LLVM 19 opt/llc still cannot be used (%s; an antivirus may be removing or blocking them: allow SSBU Arena\'s '
                        'folder in it): the game is compiled with clang 9 -O1 (about twice as long, the same game)' % bad)
                    return []
        return ['--llvm19', d]
    except (Exception, SystemExit) as e:
        say('   LLVM 19 opt/llc not available (%s): the game is compiled with clang 9 -O1 (about twice as long)' % str(e)[:200])
        return []


def llvm19_check_on():
    """(fix/setup-0278) SSBU_LLVM19_CHECK=0: as 0.2.77 (deps\\llvm19 is taken when its opt.exe is there)"""
    return os.environ.get('SSBU_LLVM19_CHECK', '1') not in ('', '0')


def llvm19_problem(d):
    """why LLVM 19's opt.exe / llc.exe in d cannot be used (missing, or `--version` does not say LLVM 19), or None"""
    for exe in ('opt.exe', 'llc.exe'):
        p = os.path.join(d, exe)
        if not os.path.isfile(p):
            return '%s is missing' % exe
        try:
            r = subprocess.run([p, '--version'], capture_output=True, text=True, errors='replace', timeout=60)
        except (OSError, subprocess.SubprocessError) as e:
            return '%s does not start: %s' % (exe, e)
        if 'LLVM version 19.' not in (r.stdout or '') + (r.stderr or ''):
            return '%s does not run (exit code %s)' % (exe, r.returncode)
    return None


def tools_args(dump, runtime=None, extra=(), why=''):
    extra = list(extra)
    if runtime:                                  # only LLVM is needed: no MSVC, no SDL3 / Vulkan-Headers / glslang / suyu
        rc, fail = probe_runtime(dump, runtime, extra)
        llvm = []
        if rc and 'LLVM/clang' in fail:          # no LLVM yet: fetch it (into deps\llvm) and ask again
            llvm = ['--llvm', fetch('llvm')]
            rc, fail = probe_runtime(dump, runtime, extra + llvm)
        if rc == 0:
            say('   LLVM there; prebuilt runtime %s (no MSVC Build Tools needed)' % os.path.basename(runtime))
            return ['--runtime', runtime] + llvm + llvm19_args()
        if 'runtime package refused' not in fail:
            # a problem that has nothing to do with the package (the dump, a Python package): say it now, not "MSVC"
            env = explain(fail)
            if env:
                raise Stop('the tools check stopped: ' + env[0], env[1])
            raise Stop('the tools check stopped: %s' % (error_line(fail) or fail)[:400], 'Fix the point above, then press Resume (see the logs in %s).'
                       % os.path.join(BUILD, 'logs'))
        why = fail.split('runtime package refused:', 1)[1].strip()
        say('   the prebuilt runtime cannot be used: %s' % why[:600])
        say('   so everything, the exe too, would be built here (needs the MSVC Build Tools)')
    if not msvc_found():
        raise msvc_stop(why)
    extra = []                                  # Dear ImGui is optional (the F1 menu): setup.py --only deps passes without it
    try:
        extra = ['--imgui', fetch('imgui')]
    except (Exception, SystemExit) as e:        # fetch() exits on a bad hash; only the menu is lost
        say('   WARNING: Dear ImGui not available (%s): the settings menu (F1) is left out of the build' % e)
    if subprocess.run([sys.executable, os.path.join(HERE, 'setup.py'), '--only', 'deps', '--build', work_build(), '--logs', os.path.join(BUILD, 'logs'), '--dump', dump],
                      capture_output=True).returncode == 0:
        say('   all found where setup.py looks')
        return extra
    args = []
    for name, flag in (('llvm', '--llvm'), ('sdl3', '--sdl3'), ('vulkan-headers', '--vulkan-headers'), ('glslang', '--glslang')):
        args += [flag, fetch(name)]
    args += llvm19_args()
    args += ['--suyu', fetch_suyu()]
    say('   all there')
    return args + extra


def step_tools(cx):
    a = cx.a
    if a.dry_run:
        p = local_runtime_candidate(a)
        why = runtime_fit(p) if p else None
        if why:
            msg = 'the prebuilt runtime %s cannot be used: %s' % (os.path.basename(p), why.split(':', 1)[1].strip())
            if msvc_found():
                return 'dry', msg + '; the MSVC Build Tools are there, so everything would be built here'
            cx.blockers.append(msg)
            return 'dry', msg + '; and the MSVC Build Tools are missing: it would stop here'
        if runtime_local(a):
            return 'dry', ('would check LLVM/clang 9 (download it into deps\\llvm, SHA-256 checked, if missing); prebuilt runtime %s: '
                           'no MSVC needed' % ('%s fits this copy' % os.path.basename(p) if p else 'to download'))
        return 'dry', ('would check LLVM, SDL3, Vulkan-Headers, glslang, suyu (download what is missing, SHA-256 checked) and the MSVC '
                       'Build Tools (%s)' % ('found' if msvc_found() else 'MISSING: it would stop here'))
    why = []
    rt = find_runtime(a, why)
    cx.setup_args += tools_args(cx.dump, rt, cx.setup_args, why[0] if why else '')
    return 'done', 'tools ready'


# ------------------------------------------------------------------------------------------------------ 7. media
def step_media(cx):
    a = cx.a
    import fetch_media
    dll = os.path.join(DEPS, 'opus', 'libopus-0.dll')
    if a.dry_run:
        msg = 'libopus is already in deps\\opus' if os.path.isfile(dll) else 'would download libopus (music) into deps\\opus, SHA-256 checked'
    else:
        got = fetch_media.fetch_opus(DEPS)
        msg = 'libopus ready' if got else 'no music (libopus could not be fetched; the game runs silent)'
    # FFmpeg: the movies' fallback where Windows cannot play WebM (codecs missing or broken, Windows N); always fetched,
    # since the Store check below cannot tell a broken copy of the codecs from a working one
    if a.dry_run:
        ff = fetch_media.ffmpeg_ready(DEPS)
        msg += '; FFmpeg is already in deps\\ffmpeg' if ff else '; would download FFmpeg (movie fallback, 3 MB) into deps\\ffmpeg, SHA-256 checked'
    else:
        ff = fetch_media.fetch_ffmpeg(DEPS)
        msg += '; FFmpeg ready (movie fallback)' if ff else '; no FFmpeg (movies only with Windows\' own codecs)'
    codecs = fetch_media.check_codecs()
    missing = [k for k, v in codecs.items() if v is not True]
    if missing:
        msg += '; Store codecs missing or unknown: ' + ', '.join(missing) + (' (FFmpeg plays the movies)' if ff else ' (Store links printed above)')
    return ('dry' if a.dry_run else 'done'), msg


# ------------------------------------------------------------------------------------------------------ 7b. dlc
def dlc_rows(paths):
    """{index: label} from the add-on content ids [01006A800016Fxxx] in the file names of DLC packages / folders of them
    (same rule as tools/audit/dlc_list.py: id = application id + 0x1000 + index). Only names are read."""
    app = 0x01006A800016E000
    names = []
    for p in paths:
        if os.path.isdir(p):
            names += sorted(os.listdir(p))
        else:
            names.append(os.path.basename(p))
    rows = {}
    for name in names:
        for m in re.finditer(r'\[([0-9A-Fa-f]{16})\]', name):
            index = int(m.group(1), 16) - app - 0x1000
            if 0 < index < 0x1000:
                rows[index] = ' '.join(re.sub(r'\[[^\]]*\]', ' ', os.path.splitext(name)[0]).split())
    return rows


def shared_dlc_rows(cx):
    """(fix/shared-install, SSBU_SHARED_DLC=0: off) {index: label} of the add-on contents listed in the dump\\modules\\aoc.cfg of
    the OpenSmash Ultimate install whose game data this install shares ("<index> <add-on content id> v<n> ..." lines, made by
    OpenSmash's tools/nca.py aoc-cfg from the DLC packages it was given). A shared install gets no game files of its own, so
    without this nothing was unlocked although the player has the DLC. Only ids are read."""
    if not cx.dump or os.path.normcase(os.path.abspath(cx.dump)) != os.path.normcase(os.path.join(BUILD, SHARED_DUMP)):
        return {}
    try:
        with open(os.path.join(cx.dump, 'shared_from.json'), encoding='utf-8') as f:
            root = json.load(f).get('root')
        rows = {}
        with open(os.path.join(root, 'dump', 'modules', 'aoc.cfg'), encoding='utf-8', errors='replace') as f:
            for line in f:
                m = re.match(r'\s*\d+\s+([0-9A-Fa-f]{16})\b', line)
                if m:
                    index = int(m.group(1), 16) - 0x01006A800016E000 - 0x1000
                    if 0 < index < 0x1000:
                        rows[index] = 'from OpenSmash Ultimate (%s)' % m.group(1).upper()
        if rows:
            say('   DLC: %d add-on contents listed by OpenSmash Ultimate (dump\\modules\\aoc.cfg of %s)' % (len(rows), root))
        return rows
    except (OSError, ValueError, TypeError, AttributeError):
        return {}


def step_dlc(cx):
    """build\\config\\dlc.txt, which the runtime reads (nnmisc.c aoc_load; SSBU_DLC_LIST overrides the path). The DLC
    fighters, stages and costumes are data of the game update: an owned add-on content only unlocks them, so the DLC packages
    themselves are never opened or read by the runtime (checked in runtime/nnmisc.c: nothing in nnfs.c touches add-on data)."""
    out = os.environ.get('SSBU_DLC_LIST') or os.path.join(BUILD, 'config', 'dlc.txt')
    rows = dlc_rows(cx.dlc)
    if not rows and os.environ.get('SSBU_SHARED_DLC', '1') != '0' and not os.path.exists(os.path.join(os.path.dirname(out), 'dlc_off.txt')):      # (dlc_off.txt: "Clear DLC" in the launcher)
        rows = shared_dlc_rows(cx)          # (fix/shared-install) the add-on contents OpenSmash Ultimate was given
    if not rows:
        return 'skip', 'no DLC package named (give --dlc, or put them next to the game); nothing is unlocked'
    old, off = {}, {}
    try:
        for line in open(out, encoding='utf-8'):
            m = re.match(r'\s*(#off )?\s*(0x[0-9a-fA-F]+|\d+)\s*(?:#\s*(.*))?$', line)
            if m:
                (off if m.group(1) else old)[int(m.group(2), 0)] = (m.group(3) or '').strip()
    except OSError:
        pass
    merged = dict(old)
    merged.update((i, label) for i, label in rows.items() if i not in off)      # "#off 0x005": turned off by the player in the game's F1 menu, stays off
    msg = '%d add-on contents listed (they unlock their content)' % len(merged)
    if merged == old:
        return 'skip', msg + '; %s is already up to date' % out
    if cx.a.dry_run:
        return 'dry', 'would write %s: %s' % (out, msg)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, 'w', encoding='utf-8') as f:
        f.write('# add-on contents owned (index = add-on content id - application id - 0x1000); written by scripts/install.py\n')
        for index in sorted(set(merged) | set(off)):
            f.write('0x%03x   # %s\n' % (index, merged[index]) if index in merged else '#off 0x%03x   # %s\n' % (index, off[index]))
    say('   the data of the DLC fighters is part of the game update; the game does not read the DLC packages, only this list')
    return 'done', msg


# ------------------------------------------------------------------------------------------------------ 8. build
def step_build(cx, P):
    """setup.py, its "[k/11] name ..." lines forwarded as step events with the ids of setup.py's steps."""
    a, st = cx.a, cx.st
    moving = game_move.old_install(BUILD)
    if a.dry_run:
        done = {}
        try:
            with open(os.path.join(work_build(), 'state.json')) as f:
                done = json.load(f).get('done', {})
        except (OSError, ValueError):
            pass
        for s in SETUP_STEPS:
            P.start(s)
            if s in done and s not in ('deps', 'stage'):
                P.end(s, 'skip', 'done earlier (build\\state.json)')
            else:
                P.end(s, 'dry', 'would run scripts/setup.py step %s' % s)
        return
    if moving:                                   # (cleanup level A chosen for this install: for the new game too)
        pol = os.path.join(BUILD, 'work', 'gen_cleanup.txt')
        if os.path.isfile(pol):
            os.makedirs(os.path.join(work_build(), 'work'), exist_ok=True)
            shutil.copy2(pol, os.path.join(work_build(), 'work', 'gen_cleanup.txt'))
    cmd = [sys.executable, os.path.join(HERE, 'setup.py'), '--build', work_build(), '--logs', os.path.join(BUILD, 'logs'), '--dump', cx.dump] + cx.setup_args
    if getattr(a, 'no_inline', False):
        cmd += ['--no-inline']
    if a.jobs:
        cmd += ['--jobs', str(a.jobs)]
    elif sys.platform == 'win32':
        # (0.2.93) the precheck's RAM rule (cx.jobs, about 1.5 GB a job): setup.py's own Windows default is the CPU threads
        # (it reads no RAM there), so a 16 GB / 12-thread PC ran 12 compilers in a full recompile; off Windows setup.py shares
        # the RAM by reservations itself
        cmd += ['--jobs', str(cx.jobs)]
    if cx.rebuild_from and cx.rebuild_from in SETUP_STEPS:
        cmd += ['--from', cx.rebuild_from]
        say('   after the update, setup.py repeats from step %s (the compilers redo only what changed)' % cx.rebuild_from)
    say('   scripts/setup.py (30 minutes to a few hours the first time; it can be stopped and started again)')
    cur = {'id': None}
    scale = 12.0 / cx.jobs

    def est(s):
        return int(EST[s] * scale) if s in ('compile', 'nro') else EST[s]

    def on_line(line):
        m = re.match(r'\[(\d+)/(\d+)\] (\w+)(.*)$', line)
        if not m or m.group(3) not in SETUP_STEPS:
            m2 = re.match(r'FAILED at step (\w+): (.*)', line)
            if m2 and cur['id']:
                P.end(cur['id'], 'fail', m2.group(2)[:300])
                cur['id'] = None
            return
        s, rest = m.group(3), m.group(4).strip()
        if rest == '...':
            if cur['id'] and cur['id'] != s:
                P.end(cur['id'], 'done')
            cur['id'] = s
            P.start(s)
            if s == 'compile' and not moving:    # (the old game's menu files stay until the new one is there)
                menu_start_early(cx)             # (os-light-fast) the menu step's work beside the compile
        elif rest.startswith(': ok'):
            P.t0.setdefault(s, time.time())
            P.end(s, 'done', '', secs=secs_of(rest[4:]) or None)
            st.done(s, secs_of(rest[4:]), '')
            cur['id'] = None
        elif 'skipped' in rest:
            P.start(s)
            P.end(s, 'skip', rest.lstrip(': '))
        elif 'would run' in rest:
            P.start(s)
            P.end(s, 'dry', 'would run')

    def compiled(s):
        """(done, total) files of this run of the step from its log (build.py prints "  N/M   Ts elapsed" after the line
        "sources: S   to compile: M"), or None. Before, the window showed seconds against the estimate (2835 / 2660)."""
        if s != 'compile':
            return None
        try:
            with open(os.path.join(BUILD, 'logs', 'compile.log'), 'rb') as f:
                f.seek(0, 2)
                f.seek(max(0, f.tell() - 262144))
                t = f.read().decode('utf-8', 'replace')
        except OSError:
            return None
        i = t.rfind('sources: ')
        m = re.match(r'sources: \d+\s+to compile: (\d+)', t[i:]) if i >= 0 else None
        if not m or not int(m.group(1)):
            return None
        n = re.findall(r'^\s+(\d+)/\d+\s+\d+s elapsed', t[i:], re.M)
        done, total = (int(n[-1]) if n else 0, int(m.group(1)))
        # the script modules and the game's -O0 units compiled in the same queue (setup.py RECOMP_WITH_NRO): build_opt.py
        # says how many units the queue holds in all ("queue: ... units"), build_nro.py prints "  N/M units" as the modules'
        # go, and the game's -O0 units are counted when their phase ends
        q = re.search(r'^queue: (\d+) units', t[i:], re.M)
        if q:
            total = int(q.group(1))
            u = re.findall(r'^\s+(\d+)/\d+ units\s+\d+s elapsed', t[i:], re.M)
            done += int(u[-1]) if u else 0
            c = re.search(r'^-O0 units of the game: (\d+) compiled', t[i:], re.M)
            done += int(c.group(1)) if c else 0
        return (min(done, total), total)

    def hb():
        s = cur['id']
        if s not in ('compile', 'nro', 'lift', 'link'):
            return None
        c = compiled(s)
        if c:
            return (s, c[0], c[1], False)
        e = est(s)
        return (s, min(time.time() - P.t0.get(s, time.time()), 0.95 * e), e)      # seconds: never past the estimate
    seen = {'damaged': False, 'failed': '', 'unstable': ''}

    def watch(line):
        if DAMAGED_MARK in line:
            seen['damaged'] = True
        if UNSTABLE_MARK in line and unstable_check_on():
            seen['unstable'] = line.split(UNSTABLE_MARK, 1)[1].lstrip(': ').strip()
        m = re.match(r'\s*FAILED at step (\w+): (.*)', line)
        if m:
            seen['failed'] = 'step %s: %s' % (m.group(1), m.group(2).strip())
        on_line(line)
    rc, tail = stream(cmd, on_line=watch, hb=hb, prefix='   ')
    if rc and seen['damaged'] and os.environ.get('SSBU_BUILD_RETRY', '1') not in ('', '0'):
        # (fix/install-launcher-errors) object files a stopped compile or an antivirus left damaged ("lld-link: unknown file type",
        # 4 reports of 0.2.73 / 0.2.74): the linker's step removed them; once more, the compilers make them again
        say('   damaged object files were removed: the build goes on once more (only they are compiled again)')
        if cur['id']:
            P.end(cur['id'], 'fail', 'damaged object files: compiled again')
            cur['id'] = None
        seen.update(damaged=False, failed='')
        rc, tail = stream(cmd, on_line=watch, hb=hb, prefix='   ')
    if rc:
        if cur['id']:
            P.end(cur['id'], 'fail', 'see build\\logs')
        if seen['unstable']:                     # (fix/setup-0278) before any other reason: the rest follows from it
            raise unstable_stop(seen['unstable'])
        text = '\n'.join(tail)
        env = explain(text)
        if env:
            raise Stop('the build stopped (code %d): %s' % (rc, env[0]), env[1])
        # the step's own "FAILED at step convert: ..." line says why, not setup.py's last line ("fix the problem and run ... again")
        why = seen['failed'] or error_line(text)
        raise Stop('the build stopped (code %d) at %s' % (rc, why[:400]) if seen['failed'] else 'the build stopped (code %d): %s' % (rc, why[:300]),
                   'See build\\logs, then press Resume (or start the installer again): it goes on from there.')
    if cur['id']:
        P.end(cur['id'], 'done')
    late_join(cx)                                # (os-light-fast) the whole read of the shared data.arc, beside the build
    if moving:
        game_move.ready(BUILD)
        take_new_game()


def take_new_game():
    """the game built beside the old one takes its place (scripts/game_move.py)"""
    for left in range(4, -1, -1):
        try:
            game_move.finish(BUILD, say)
            return
        except OSError as e:
            if not left:
                raise Stop('the new game is ready, but the old one cannot be replaced (%s)' % e,
                           'Close the game and the programs that use its folder, then press Resume: only this last step is left.')
            time.sleep(1)                        # (an antivirus reading the new files lets them go after a moment)


# ------------------------------------------------------------------------------------------------------ 8b. menu
def menu_early_on():
    """(os-light-fast) SSBU_MENU_EARLY=0: the menu step after the build, as before"""
    return os.environ.get('SSBU_MENU_EARLY', '1') not in ('', '0')


def menu_start_early(cx):
    """(os-light-fast) the menu step's work (step_menu) started in the background when the build's compile starts: it reads
    only data.arc and writes build/characters (and work/loading_kirby.png, which the link copies anyway), nothing the build
    reads or writes, and one core of the compile's is worth less than its ~40 s alone at the end. Its lines are kept and
    printed by step_menu, which then only waits for it (the step's events stay in their order: contract v1)."""
    if cx.a.dry_run or getattr(cx, 'menu_early', None) or not menu_early_on():
        return
    lines, res = [], {}

    def run(cmd, cwd=None):
        try:
            r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, encoding='utf-8', errors='replace',
                               env=dict(os.environ, PYTHONIOENCODING='utf-8'))
        except OSError as e:
            lines.append('%s could not start: %s' % (os.path.basename(cmd[1]), e))
            return 1
        lines.extend((r.stdout + r.stderr).splitlines())
        return r.returncode

    def work():
        try:
            res['r'] = menu_work(cx, run, early=True)
        except Exception as e:                   # noqa: BLE001  (step_menu does it again in the foreground)
            res['e'] = e
    t = threading.Thread(target=work, daemon=True)
    cx.menu_early = (t, lines, res)
    t.start()


def step_menu(cx):
    """SSBU Arena's main menu (tools/ui/prepare_menu_classic.py): made from this dump's own menu files into
    build/characters/arena_menu, where the launcher looks for it (nothing of the game is in the repository)"""
    early = getattr(cx, 'menu_early', None)
    if early and not cx.a.dry_run:
        t, lines, res = early
        if t.is_alive():
            say('   (made during the compile; waiting for it to end)')
        t.join()
        cx.menu_early = None
        for l in lines:
            say('   ' + l)
        if 'r' in res:
            return menu_art(res['r'][1]) if res['r'][0] == 'done' else res['r']
        say('   the menu made during the compile failed (%s): made again now' % res.get('e'))
    return menu_work(cx, lambda cmd, cwd=None: stream(cmd, cwd=cwd)[0])


def menu_work(cx, run, early=False):
    """the menu and the competitive set-up (run(cmd, cwd) -> exit code); then, not early, the loading animation"""
    out = os.path.join(BUILD, 'characters', 'arena_menu')
    # (0.2.50) the dump's data.arc and the build folder are given to the tools: before, prepare_menu_classic.py read
    # <repo>\build\state.json, so an install in another folder (the installer's "Install location") never got the Arena menu
    # (the step said "skip", the launcher showed it as already done, and the game started with the original menu)
    arc = []
    try:
        with open(os.path.join(BUILD, 'state.json'), encoding='utf-8') as f:
            arc = ['--arc', os.path.join(json.load(f)['dump']['romfs'], 'data.arc')]
    except (OSError, ValueError, KeyError):
        pass
    cmd = [sys.executable, os.path.join(REPO, 'tools', 'ui', 'prepare_menu_classic.py'), '--out', out, '--build', BUILD] + arc
    if cx.a.dry_run:
        return 'dry', 'would make the Arena menu in ' + out
    if run(cmd, cwd=REPO) != 0:
        return 'warn', 'the Arena menu was NOT made (the game would start with its own menu; the launcher tries again); see the lines above'
    # (0.2.8) the competitive set-up (6 stages, no items, no Final Smash meter: tools/competitive/make_competitive.py), from
    # this dump's data.arc into build/characters/competitive: the launcher turns the Arena menu and the competitive rules
    # on only with it, and no install made it (a fresh install got the game's own menu)
    comp = [sys.executable, os.path.join(REPO, 'tools', 'competitive', 'make_competitive.py'), '--out', os.path.join(BUILD, 'characters')] + arc
    if run(comp, cwd=REPO) != 0:
        return 'warn', 'the competitive set-up was NOT made (the Arena menu and rules stay off; the launcher tries again); see the lines above'
    if early and menu_art_early_on():
        menu_art_make(run)                       # (os-light-fast fase 3) the Kirby atlas too, beside the compile (~13 s)
    return menu_art(out) if not early else ('done', out)


def menu_art_early_on():
    """(os-light-fast fase 3) SSBU_MENU_ART_EARLY=0: the Kirby loading animation made after the build, as before"""
    return os.environ.get('SSBU_MENU_ART_EARLY', '1') not in ('', '0')


def menu_art_make(run):
    """media/loading_kirby.png from Ultimate Frame Data's GIF (tools/ui/loading_inhale.py --download) when it is missing.
    It writes only media/ of the sources (never build/), so it can run beside the compile; menu_art then only copies it."""
    if not os.path.isfile(os.path.join(REPO, 'media', 'loading_kirby.png')):
        run([sys.executable, os.path.join(REPO, 'tools', 'ui', 'loading_inhale.py'), '--download'], cwd=REPO)


def menu_art(out):
    # (0.2.8) the Kirby loading animation (runtime/loading_anim.c): its atlas is made on each PC from Ultimate Frame Data's
    # GIF (tools/ui/loading_inhale.py; game-derived, never in the repository) and goes beside the exe. No install made it
    art = os.path.join(REPO, 'media', 'loading_kirby.png')
    menu_art_make(lambda cmd, cwd=None: stream(cmd, cwd=cwd)[0])      # done already when it was made during the compile
    if os.path.isfile(art):
        shutil.copy2(art, os.path.join(BUILD, 'work', 'loading_kirby.png'))
    return 'done', out


def step_files(cx):
    """build/files.sha256 (scripts/verify.py): the files of the finished install, which the launcher's Check and repair
    compares against"""
    if cx.a.dry_run:
        return 'dry', 'would list the files in files.sha256'
    import verify
    verify.write(BUILD)
    return 'done', os.path.join(BUILD, verify.LIST)


# ------------------------------------------------------------------------------------------------------ 9. shortcuts, 10. unblock
def step_shortcuts(cx):
    import shortcuts
    res = shortcuts.create_all(REPO, dry=cx.a.dry_run)
    for l in res:
        say('   ' + l)
    bad = [l for l in res if l.startswith('fail')]
    if bad:
        return 'skip', 'shortcuts not made: ' + bad[0]       # not worth stopping a finished install
    if cx.a.dry_run:
        return 'dry', 'would make %d shortcut(s)' % len(res)
    return 'done', '%d shortcut(s): %s' % (len(res), ', '.join(l.split(' ', 1)[0] for l in res))


_UNBLOCK_PS = r"""
$ErrorActionPreference = 'SilentlyContinue'
$dirs = @($env:SSBU_UNBLOCK -split '\|' | Where-Object { $_ -and (Test-Path -LiteralPath $_) })
if ($dirs.Count) {
  Get-ChildItem -LiteralPath $dirs -Recurse -File |
    Where-Object { $_.Extension -in '.exe','.dll','.ps1','.bat','.cmd','.py','.pyd' } | Unblock-File
}
Get-ChildItem -LiteralPath $env:SSBU_REPO -File -Filter *.bat | Unblock-File
"""


def step_unblock(cx):
    dirs = [os.path.join(REPO, 'tools'), os.path.join(REPO, 'scripts'), os.path.join(BUILD, 'work')]
    if cx.a.dry_run:
        return 'dry', 'would run Unblock-File over tools, scripts, build\\work and the .bat files'
    if os.name != 'nt':
        return 'skip', 'Windows only'
    env = dict(os.environ, SSBU_UNBLOCK='|'.join(dirs), SSBU_REPO=REPO)
    r = subprocess.run(['powershell', '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-Command', _UNBLOCK_PS],
                       capture_output=True, text=True, errors='replace', env=env, timeout=600)
    return ('done', 'files unblocked') if r.returncode == 0 else ('skip', 'Unblock-File did not run (code %d)' % r.returncode)


# ------------------------------------------------------------------------------------------------------ main
class Ctx:
    def __init__(self, a, st):
        self.a, self.st = a, st
        self.dump = self.base = self.update = self.keys = self.firmware = self.firmware_kind = None
        self.dlc, self.setup_args, self.blockers = [], [], []
        self.restart_from = None
        self.rebuild_from = a.reexec if a.reexec and a.reexec != '-' else None
        self.jobs = a.jobs or default_jobs()


def default_jobs():
    """Compiler jobs when none was given: precheck's rule (about 1.5 GB of RAM per job, at most the logical CPUs), at most
    24. Only the CPU count made a 32-thread PC run 24 clang processes at once, and big files then failed for lack of memory."""
    try:
        import precheck
        return max(1, min(24, precheck.suggested_jobs(precheck._ram_gb())))
    except Exception:                            # noqa: BLE001
        return min(8, os.cpu_count() or 4)


def make_plan(cx):
    a = cx.a
    ids = ['update', 'precheck', 'packages', 'inputs', 'dump', 'tools', 'media', 'dlc']
    if not a.prepare_only:
        if game_move.old_install(BUILD):         # (main: the DLC list after the build)
            ids.remove('dlc')
            ids += SETUP_STEPS + ['dlc', 'menu', 'files']
        else:
            ids += SETUP_STEPS + ['menu', 'files']
        if not a.no_shortcuts:
            ids.append('shortcuts')
        ids.append('unblock')
    plan = []
    for s in ids:
        e = EST[s]
        if s in ('compile', 'nro'):
            e = int(e * 12.0 / cx.jobs)
        if s == 'dump' and (a.dump or usable_dump(os.path.join(BUILD, 'dump'))):
            e = 5
        if s == 'update' and a.no_self_update:
            e = 0
        plan.append({'id': s, 'title': TITLES[s], 'est_s': e})
    return plan


def parse(argv):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0], allow_abbrev=False)
    ap.add_argument('--no-gui', action='store_true', help='never open a dialog (the installer window passes this)')
    ap.add_argument('--progress-json', action='store_true', help='also print "##ssbu {json}" progress lines')
    ap.add_argument('--dry-run', action='store_true', help='say what each step would do ("would ..."), change nothing')
    ap.add_argument('--base', help='the base game: .xci / .nsp / .nsz / .nca, or a folder holding it')
    ap.add_argument('--update', help='the update 13.0.5: .nsp / .nsz / .nca, or a folder holding it')
    ap.add_argument('--dlc', action='append', default=[], help='a DLC package (repeatable); its add-on id is read from the file name and listed in build/config/dlc.txt')
    ap.add_argument('--keys', help='your prod.keys (used where it is, never copied)')
    ap.add_argument('--dump', help='a dump folder you already have (exefs\\ and romfs\\ inside)')
    ap.add_argument('--shared-data', help='"auto" or an OpenSmash Ultimate install folder: read the game data of that install in place '
                                          '(scripts/shared_gamedata.py) instead of unpacking a 17 GB copy of our own; "off" (the '
                                          'default, also SSBU_SHARED_DATA): our own copy, as before')
    ap.add_argument('--firmware', help='your firmware folder (.nca files) or the extracted system fonts')
    ap.add_argument('--build-dir', help='install location: the folder for the unpacked game, the build, the logs, the saves and the '
                                        '.nsz decompression (about 25 GB; default <repo>\\build). Remembered in build_location.txt, '
                                        'so Resume, setup.py, run.py, Play SSBU.bat and the shortcuts use it too')
    ap.add_argument('--jobs', type=int, help='parallel compiler jobs')
    ap.add_argument('--no-inline', action='store_true', help='ignored on Windows, whose build is short without it, unless RECOMP_OCC=0 is set; else a shorter compile, a slower game (setup.py --no-inline)')
    ap.add_argument('--rollback', action='store_true', help='not needed any more (online rollback runs on the normal build); ignored')
    ap.add_argument('--prepare-only', action='store_true', help='stop before the build (steps 1-7 only)')
    ap.add_argument('--runtime', help='prebuilt runtime package (zip or folder) to use instead of the one of the GitHub Release')
    ap.add_argument('--no-runtime', action='store_true', help='build everything here, the exe too (needs the MSVC Build Tools)')
    ap.add_argument('--no-shortcuts', action='store_true', help='do not make the desktop / Start menu shortcuts')
    ap.add_argument('--no-self-update', action='store_true', help='do not look for a newer version of this program first')
    ap.add_argument('--reexec', help=argparse.SUPPRESS)       # internal: started again after a self-update (earliest setup step to repeat)
    return ap.parse_args(argv)


def run_step(cx, P, sid, fn):
    P.start(sid)
    t0 = time.time()
    say('== %s' % TITLES[sid])
    try:
        state, msg = fn(cx)
    except Stop:
        P.end(sid, 'fail', sys.exc_info()[1].msg[:300])
        raise
    except Exception as e:                       # a bug or a missing module: reported like a stop
        P.end(sid, 'fail', '%s: %s' % (type(e).__name__, e))
        gone = repo_file_missing(e) or repo_module_missing(e)      # (fix/setup-0278, fix/setup-0279) a file / module of the sources
        if gone:
            raise sources_stop([gone] + [m for m in missing_sources() if os.path.normcase(m) != os.path.normcase(gone)])
        if isinstance(e, https.Refused):                          # Python and Windows' curl both: its words say what to do
            raise Stop('a download failed: %s' % e, 'Then press Resume: it goes on where it stopped.')
        if isinstance(e, urllib.error.URLError) and not isinstance(e, urllib.error.HTTPError):
            raise Stop('a download failed (%s)' % e.reason, 'Check your internet connection, then press Resume: it goes on where it stopped.')
        raise Stop('%s failed: %s: %s' % (sid, type(e).__name__, e), 'See build\\logs; start the installer again, or report this message.')
    secs = time.time() - t0
    say('   -> %s: %s' % (state, msg))
    P.end(sid, state, msg[:300], secs)
    if state == 'done' and not cx.a.dry_run:
        cx.st.done(sid, secs, msg)


def main(argv=None):
    global PROG
    argv = list(sys.argv[1:] if argv is None else argv)
    a = parse(argv)
    PROG = P = Prog(a.progress_json)
    if a.build_dir:                              # the install location chosen in the window: used now and remembered
        set_build(os.path.expandvars(a.build_dir.strip().strip('"')))
        if not a.dry_run:
            try:
                os.makedirs(BUILD, exist_ok=True)
                build_location.save(BUILD, REPO)
            except OSError as e:
                say('STOPPED: the install location %s cannot be used (%s)' % (BUILD, e))
                P.emit(ev='error', msg='the install location %s cannot be used: %s' % (BUILD, e),
                       hint='Choose another folder (one you can write to, on a drive with enough free space) and start again.')
                return 1
    if a.dry_run:
        return install(a, argv, P)
    with build_lock.hold(BUILD, say):                        # (30/12) before its state is read, and before new sources take the place of those in use
        return install(a, argv, P)


def install(a, argv, P):
    st = State(a.dry_run)
    cx = Ctx(a, st)
    try:
        if game_move.half_done(BUILD) and not a.dry_run:
            take_new_game()                      # (the PC went off while the new game took the old one's place)
        elif not a.dry_run:
            game_move.drop_old(BUILD, say)       # (... or while the old one was being deleted)
        if not a.reexec:
            P.emit(ev='plan', steps=make_plan(cx))
            run_step(cx, P, 'update', step_update)
            if cx.restart_from:                  # new files: start again once with them
                rc = subprocess.run([sys.executable, os.path.abspath(__file__)] + argv + ['--no-self-update', '--reexec', cx.restart_from]).returncode
                return rc
        run_step(cx, P, 'precheck', step_precheck)
        run_step(cx, P, 'packages', step_packages)
        run_step(cx, P, 'inputs', step_inputs)
        run_step(cx, P, 'dump', step_dump)
        run_step(cx, P, 'tools', step_tools)
        run_step(cx, P, 'media', step_media)
        moving = game_move.old_install(BUILD) and not a.prepare_only
        if not moving:                           # (the old game's own DLC list stays with it until the new one is there)
            run_step(cx, P, 'dlc', step_dlc)
        if a.prepare_only:
            say('prepared: the build itself is not started (--prepare-only)')
            P.emit(ev='done', ok=not cx.blockers, msg='prepared; the build is not started (--prepare-only)')
            return 0
        say('== Build the game')
        step_build(cx, P)
        if moving:
            run_step(cx, P, 'dlc', step_dlc)
        run_step(cx, P, 'menu', step_menu)
        run_step(cx, P, 'files', step_files)
        if not a.no_shortcuts:
            run_step(cx, P, 'shortcuts', step_shortcuts)
        run_step(cx, P, 'unblock', step_unblock)
    except Stop as e:
        say('STOPPED: %s' % e.msg)
        if e.hint:
            say(e.hint)
        P.emit(ev='error', msg=e.msg, hint=e.hint, action=e.action, **{k: v for k, v in e.extra.items() if k not in ('ev', 'msg', 'hint', 'action')})
        return 1
    if a.dry_run:
        msg = 'dry run finished, nothing was changed' + ('; it would stop: ' + '; '.join(cx.blockers) if cx.blockers else '')
        say(msg)
        P.emit(ev='done', ok=not cx.blockers, msg=msg)
        return 0
    say('Done: double-click "Play SSBU.bat" (or the SSBU native shortcut)')
    P.emit(ev='done', ok=True, msg='Ready: double-click "Play SSBU.bat"')
    return 0


if __name__ == '__main__':
    sys.exit(main())
