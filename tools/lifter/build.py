"""Parallel build of the lifted game.

    python build.py compile [jobs] [--force]    gen/*.c -> obj/*.obj (only what changed)
    python build.py link                        obj/*.obj + host sources -> ssbu_native.exe
    python build.py host                        host sources -> the exe alone (needs no game DLL; scripts/make_release.py)
    python build.py gamedll                     obj/*.obj + the game-data sources (game_data.h) -> the game DLL alone
    python build.py nro <module> [...]          lift + compile + link one DLL per run-time module (see build_nro.py)
"""
import concurrent.futures
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
# P3 (2026-10-09): the OPTIMISED set is the default: gen_eh_o2 (lifter with the fcvt-half and FMAX/FMIN fixes) -> obj_eh_o1
# (clang 9 -O1 through build_opt.py) -> ssbu_game_eh_o1.dll. The unoptimised set stays buildable under its own names:
#     RECOMP_GEN=gen_eh RECOMP_OBJ=obj_eh RECOMP_DLL=ssbu_game_eh.dll python build.py compile --opt=-O0   (and: ... python build.py link)
GEN = os.path.join(HERE, os.environ.get('RECOMP_GEN', 'gen_eh_o2'))      # side-by-side builds: RECOMP_GEN / RECOMP_OBJ / RECOMP_DLL / RECOMP_SHIM
OBJ = os.path.join(HERE, os.environ.get('RECOMP_OBJ', 'obj_eh_o1'))
OBJ_BIG = OBJ + '_big'          # build_opt.py: the -O0 unit of each split file, beside OBJ (cmd_compile prunes OBJ itself)
CLANG = os.environ.get('RECOMP_CLANG', r'C:\llvm-8.0.0\bin\clang.exe')      # scripts\setup.py sets RECOMP_CLANG (LLVM/clang 9.0.0)
# RECOMP_TARGET=linux: a native Linux build (ELF objects, the game and the modules as .so files, the exe linked with the
# system's SDL3 / FreeType / OpenSSL). The Win32 calls of the host sources come from plat/windows.h + plat_posix.c.
# RECOMP_TARGET=macos: the same on macOS / Apple Silicon (Mach-O, .dylib files; plan/phases/MAC1_port.md). Work in progress:
# the host runtime compiles and its platform layer passes tests/plat_selftest.c; the game library and the module libraries
# are made as .dylib (build_nro.py, build_opt.py), not yet built from a dump on a Mac (MAC3).
TARGET_LINUX = os.environ.get('RECOMP_TARGET') == 'linux'
TARGET_MACOS = os.environ.get('RECOMP_TARGET') == 'macos'
TARGET_POSIX = TARGET_LINUX or TARGET_MACOS
PLAT_FLAGS = ['-fPIC', '-fvisibility=hidden', '-include', os.path.join(HERE, 'plat', 'plat_pre.h')] if TARGET_POSIX else []
MACOS_MIN = ['-mmacosx-version-min=14.4'] if TARGET_MACOS else []     # os_sync_wait_on_address (plat_posix.c): macOS 14.4+
PLAT_FLAGS += MACOS_MIN
# Linux x86-64: 16-byte atomics (the lifted LDXP/STXP, CASP) inline as cmpxchg16b, as clang does by default for Windows x64;
# without it -O1 code calls __atomic_compare_exchange_16 (libatomic), which the libraries are not linked with
PLAT_FLAGS += ['-mcx16'] if TARGET_LINUX else []
CFLAGS = ['-c', '-O1', '-w', '-fno-strict-aliasing', '-I', HERE, '-I', GEN] + PLAT_FLAGS
HOST_SOURCES = ['hostrt.c', 'boot.c', 'nnsdk.c', 'libcxx.c', 'os_threads.c', 'nvn_stub.c', 'nvn_gl.c', 'nvn_vk.c', 'mx_translate.c', 'tex_decode.c', 'nnfs.c', 'clib.c', 'nntime.c', 'nnhid.c', 'nnpad_sdl.c', 'nnpad_gca.c', 'display.c', 'nnpl.c', 'nnfontll.c', 'nnmovie.c', 'nnmisc.c', 'nnaudio.c', 'nnro.c', 'nnmovie_mf.c', 'nniostream.c', 'nncxxrt.c', 'nncxxlib.c', 'nnlibc2.c',
                'sdklift_rt.c', 'nnsdk2.c', 'nnmii.c', 'nnapplet.c', 'nnalbum.c', 'nnnet.c', 'nnfsdir.c', 'nnunwind.c', 'nvn_sdk.c', 'nvn_c4.c', 'nvn_c5.c', 'hitch.c', 'gfx_options.c', 'debug_mode.c', 'r1_state.c',
                'loose_host.c', 'osk.c', 'nnldn.c', 'net_relay.c', 'coverage.c', 'competitive.c', 'rb_net.c', 'game_code.c', 'nnonline.c', 'online_elo.c', 'online_mastery.c', 'room_mastery.c', 'ranked_rule.c', 'online_penalty.c', 'zstd_native.c', 'nvn_vk_landing.c',
                # Ranked as best-of-3 sets (runtime/ranked_sets.h), off unless SSBU_RANKED_SETS=1 / ranked_sets = on
                'ranked_sets.c', 'net_set.c', 'net_set_steps.c', 'os_port.c', 'hle_set_select.c', 'hle_set_layout.c', 'gpu_set.c', 'gpu_set_pictures.c', 'ovl_arena.c', 'arc_host.c', 'hle_set_menu_sound.c',
                'hle_set_vote.c', 'hle_set_room.c', 'hle_set_panels.c', 'hle_fight_names.c',
                # between a set's games: straight to the stage page
                'set_flow.c', 'hle_set_between.c', 'hle_set_skip.c',
                # the tutorial
                'hle_set_guide.c',
                # the bottom of Ranked's fighter select, and its fighter kept after a set
                'hle_set_bottom.c', 'hle_set_keep.c',
                # the leaderboard
                'net_board.c', 'hle_ranked_board.c']    # the new fighters' file layer (loose_files.c): off unless SSBU_CHARACTERS / SSBU_LOOSE_FILES is set
# nnldn.c / net_relay.c: online play over the game's Local Wireless (plan/phases/N3_local_wireless_online.md), off unless SSBU_ONLINE
# (taken only when present: a tree without the online files, e.g. a public one before they are published, still links)
HOST_SOURCES[:] = [n for n in HOST_SOURCES if n not in ('nnldn.c', 'net_relay.c', 'rb_net.c', 'game_code.c') or os.path.exists(os.path.join(HERE, n))]   # rb_net.c: online rollback (R3), off unless SSBU_RB_NET
# Everything of the host that is derived from the dump is linked into the game DLL instead (game_data.h): the exe is made
# of the runtime's own sources only and can be built without a dump (scripts/make_release.py).
GAME_DATA_SOURCES = ['game_data.c', 'sdkdata.c', 'nro_registry.c', 'sdklift_gen.c']
# RECOMP_NOCRT=1: the game DLL and the module DLLs are compiled and linked with LLVM alone, without the MSVC Build Tools or
# the Windows SDK. The few C-library headers the lifted code includes come from nocrt\ (the same declarations as the
# Universal CRT's), the few functions it calls from ucrtbase.dll and ntdll.dll, which every Windows 10 / 11 has (import
# libraries made by lld-link from the .def files in nocrt\), and the DLLs have no C runtime and no entry point (nothing in
# them needs one). The code is the same: objects compiled both ways are byte-identical but for the COFF time stamp.
NOCRT = os.environ.get('RECOMP_NOCRT', '') not in ('', '0')
NOCRT_DIR = os.path.join(HERE, 'nocrt')
NOCRT_FLAGS = ['-nostdlibinc', '-isystem', NOCRT_DIR, '-DGAME_NOCRT'] if NOCRT else []
LLD_LINK = os.path.join(os.path.dirname(CLANG), 'lld-link.exe')
# A handful of files hold functions so large that clang -O1 needs more than an hour on them;
# pass --opt=-O0 to compile whatever is still missing without optimization.
OPT = next((a.split('=', 1)[1] for a in sys.argv if a.startswith('--opt=')), '-O1')
GEN_HEADERS = ['runtime.h', 'neon.h', 'fpexact.h']
SLOW_FILES = {'c_019e.c', 'c_00a3.c', 'c_013a.c', 'c_0099.c', 'c_0367.c', 'c_03f7.c', 'c_00b3.c', 'c_03d9.c', 'c_012f.c', 'c_00cf.c', 'c_040e.c', 'c_0180.c', 'c_04a5.c'}


def compile_one(name):
    src = os.path.join(GEN, name)
    obj = os.path.join(OBJ, name[:-2] + '.obj')
    t = time.time()
    # the dozen largest files hold functions clang 8 cannot optimise in reasonable time: keep them at -O0
    opt = '-O0' if name in SLOW_FILES else OPT
    flags = [opt if f == '-O1' else f for f in CFLAGS] + NOCRT_FLAGS
    r = subprocess.run([CLANG] + flags + [src, '-o', obj], capture_output=True, text=True)
    return name, r.returncode, r.stderr[-2000:], time.time() - t


order_key = None          # build_opt.py: compile order (slowest first by measured time)
todo_hook = None          # build_opt.py: told the list of files about to be compiled (their -O0 units follow them)


def cmd_compile(jobs, force):
    os.makedirs(OBJ, exist_ok=True)
    sources = sorted(n for n in os.listdir(GEN) if n.endswith('.c'))
    # only the headers the generated code includes; hostrt.h belongs to the host sources, which cmd_link rebuilds when they are stale
    # (online-mm 15/11) RECOMP_CODE_CHECK (default 1): the headers are GEN_HEADERS and everything they include (neon_fast.h, which
    # neon.h includes for R1_GAMEDLL, was not looked at), and an object that passes the date check is still compiled again when
    # the record says it was made from another content (13/11: objects or a DLL made by a test build, newer than the sources of
    # an update, were kept). =0: as before
    code_check = os.environ.get('RECOMP_CODE_CHECK', '1') not in ('', '0')
    if code_check:
        import game_code
        gen_headers = [h for h in game_code.closure(HERE, GEN_HEADERS) if os.path.isfile(os.path.join(HERE, h))]
    else:
        gen_headers = GEN_HEADERS
    newest_header = max(os.path.getmtime(os.path.join(HERE, h)) for h in gen_headers)
    # content check on top of the dates: an object whose source, headers and flags hash to what it was compiled from is kept
    # even when the files are newer (an update that rewrote them with the same bytes, a lifter run that regenerated equal
    # files): before, any newer date recompiled, and touching runtime.h recompiled the whole game
    import hashlib, json
    hpath = os.path.join(OBJ, '_srchash.json')
    try:
        known = json.load(open(hpath))
    except (OSError, ValueError):
        known = {}
    hh = hashlib.sha1(repr([os.environ.get(k, '') for k in ('RECOMP_CFLAGS', 'RECOMP_INLINE', 'RECOMP_OPT', 'RECOMP_TARGET', 'RECOMP_NOCRT')]).encode())
    for h in gen_headers:
        with open(os.path.join(HERE, h), 'rb') as f:
            hh.update(f.read())
    hkey = hh.hexdigest()
    def src_hash(n):
        with open(os.path.join(GEN, n), 'rb') as f:
            return hashlib.sha1(f.read() + hkey.encode()).hexdigest()
    todo, cur, kept = [], {}, 0
    dated = []                                   # (RECOMP_CODE_CHECK) passed the date check, recorded: their content is checked below
    for n in sources:
        obj = os.path.join(OBJ, n[:-2] + '.obj')
        if force or not os.path.exists(obj):
            todo.append(n)
            continue
        if os.path.getmtime(obj) >= max(os.path.getmtime(os.path.join(GEN, n)), newest_header):
            if code_check and n in known:
                dated.append(n)
                continue
            cur[n] = known[n] if n in known else src_hash(n)     # (first run with the check: the record is made now)
            continue
        cur[n] = src_hash(n)
        if known.get(n) == cur[n]:
            os.utime(obj, None)                  # equal content: the object stands; dated now so the date check agrees next time
            kept += 1
        else:
            todo.append(n)
    if dated:
        with concurrent.futures.ThreadPoolExecutor(8) as pool:      # (1.3 GB hashed: threads, hashlib lets go of the GIL)
            now = dict(zip(dated, pool.map(src_hash, dated)))
        stale = [n for n in dated if now[n] != known[n]]
        for n in dated:
            if now[n] == known[n]:
                cur[n] = now[n]
        if stale:
            print('objects newer than their sources but made from another content (another build, a test DLL): %d compiled again' % len(stale), flush=True)
            todo.extend(stale)
    if kept:
        print('objects kept because their source, headers and flags are unchanged (only the dates were newer): %d' % kept, flush=True)
    wanted = set(n[:-2] + '.obj' for n in sources)
    for n in os.listdir(OBJ):
        if n.endswith('.obj') and n not in wanted:
            os.remove(os.path.join(OBJ, n))
    # OBJ_big: the -O0 units of split files (build_opt.py, tu_prepare.py), <name>_b.obj. A file compiled again makes its
    # own again (or none), and one whose source is gone loses it: a part of an old split never links beside a new object
    # (g_*_b.obj: units of several files' -O0 parts, build_opt.cold_phase keeps those up to date itself)
    if os.path.isdir(OBJ_BIG):
        again = set(n[:-2] + '_b.obj' for n in todo)
        for n in os.listdir(OBJ_BIG):
            if n.endswith('_b.obj') and not n.startswith('g_') and (n in again or n[:-6] + '.obj' not in wanted):
                os.remove(os.path.join(OBJ_BIG, n))
    # longest first (source size: the compile time follows it): the biggest files no longer start last and hold up the end
    # (build_opt.py sets order_key: by the seconds each file took before, see build_opt.hints)
    todo.sort(key=order_key or (lambda n: -os.path.getsize(os.path.join(GEN, n))))
    if todo_hook:
        todo_hook(todo)
    print('sources: %d   to compile: %d   jobs: %d' % (len(sources), len(todo), jobs), flush=True)
    t0 = time.time()
    failed, done, cpu = [], 0, 0.0
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        for name, code, err, secs in pool.map(compile_one, todo):
            done += 1
            cpu += secs
            if code:
                failed.append(name)
                # 2026-10-21 (a tester: 539 files FAILED with no text, 6-11 s each, 10 jobs): the exit code says which kind (Windows
                # 0xC0000005 / 0xC0000017 / 0xC000012D, or a negative signal elsewhere = the compiler crashed or ran out of memory)
                why = '' if (err or '').strip() else ' (exit code %s, no message: the compiler crashed - usually out of memory with %d at once; it is compiled again with fewer at the end)' % (
                    ('0x%08X' % (code & 0xffffffff)) if isinstance(code, int) and (code < 0 or code > 255) else code, jobs)
                print('FAILED %s%s\n%s' % (name, why, err), flush=True)
            if done % 10 == 0 or done == len(todo):
                print('  %d/%d   %.0fs elapsed   %.0fs compiler time' % (done, len(todo), time.time() - t0, cpu), flush=True)
    # a file that failed while many compilers ran at once usually ran out of memory (clang crashes "due to signal" on the
    # biggest files): those are compiled again with far fewer at a time, then one by one, before the step gives up
    for retry_jobs in (max(1, jobs // 4), 1):
        if not failed or retry_jobs >= jobs:
            continue
        again, failed = failed, []
        print('compiling again with %d job(s): %d file(s) that failed (usually out of memory with %d at once)' % (retry_jobs, len(again), jobs), flush=True)
        with concurrent.futures.ThreadPoolExecutor(retry_jobs) as pool:
            for name, code, err, secs in pool.map(compile_one, again):
                if code:
                    failed.append(name)
                    print('FAILED again %s\n%s' % (name, err), flush=True)
    print('compiled: %d   failed: %d   elapsed: %.0fs' % (len(todo) - len(failed), len(failed), time.time() - t0), flush=True)
    ok = [n for n in todo if n not in failed]        # what each object was made from (cmd_compile's content check)
    with concurrent.futures.ThreadPoolExecutor(8) as pool:      # (1.3 GB hashed: threads, hashlib lets go of the GIL)
        cur.update(zip(ok, pool.map(src_hash, ok)))
    try:
        with open(hpath, 'w') as f:
            json.dump(cur, f)
    except OSError:
        pass
    return 1 if failed else 0


# The lifted game code lives in ssbu_game.dll, linked only when obj\ changes; the exe holds just the
# host runtime, so the edit-link-run loop costs a couple of seconds (see game_shim.c, gamedll.c).
GAME_DLL = os.environ.get('RECOMP_DLL', 'ssbu_game_eh_o1' + ('.dylib' if TARGET_MACOS else '.so' if TARGET_LINUX else '.dll'))
HOST_FLAGS = ['-O1', '-g', '-w', '-fno-strict-aliasing', '-I', HERE, '-I', GEN, '-Dfn_table=(*game_fn_table_p)', '-Dfn_table_count=(*game_fn_table_count_p)',
              '-Ddyn_syms=(*game_dyn_syms_p)', '-Ddyn_sym_count=(*game_dyn_sym_count_p)',
              '-I', os.path.join(os.environ.get('SDL3_ROOT', os.path.join(HERE, '..', 'reference', 'upstream', 'SDL3-3.4.18-VC', 'SDL3-3.4.18')), 'include'),
              '-I', os.path.join(os.environ.get('VULKAN_HEADERS', os.path.join(HERE, '..', 'reference', 'upstream', 'Vulkan-Headers')), 'include')]      # Khronos headers for nvn_vk.c (track V)
# RECOMP_LDN_ONLINE=1 (scripts\setup.py --ldn-online on): local wireless over a room server (ldn_online.inc) is compiled
# into the exe; otherwise the exe has none of that code. The two variants keep their host objects apart.
LDN_ONLINE = os.environ.get('RECOMP_LDN_ONLINE') == '1'
if LDN_ONLINE:
    HOST_FLAGS.append('-DSSBU_LDN_ONLINE')
SDL_DIR = os.path.join(os.environ.get('SDL3_ROOT', os.path.join(HERE, '..', 'reference', 'upstream', 'SDL3-3.4.18-VC', 'SDL3-3.4.18')), 'lib', 'x64')      # SDL3 for nnpad_sdl.c; SDL3.dll is copied beside the exe at link (SDL3_ROOT / VULKAN_HEADERS: scripts\setup.py)
# U1 (plan\phases\U1_settings_menu.md): the settings menu (F1) is C++ on Dear ImGui v1.91.9b (MIT; the pinned archive and
# its SHA-256 are in the public tree's scripts\install.py, TOOLS 'imgui'). IMGUI_ROOT = its folder (scripts\setup.py --imgui
# sets it); default: reference\upstream\imgui-1.91.9b beside the study tree. Compiled by the same clang as C++14 without
# exceptions or RTTI, objects beside the host's. Without imgui.h there, menu_stub.c is built instead: no menu (F1 does
# nothing; the log says why), everything else the same.
IMGUI = os.environ.get('IMGUI_ROOT') or os.path.join(HERE, '..', 'reference', 'upstream', 'imgui-1.91.9b')
HAVE_IMGUI = os.path.isfile(os.path.join(IMGUI, 'imgui.h')) and os.path.isfile(os.path.join(IMGUI, 'imgui.cpp'))
CXX_SOURCES = ([os.path.join(HERE, 'menu.cpp')] + [os.path.join(IMGUI, n) for n in ('imgui.cpp', 'imgui_draw.cpp', 'imgui_tables.cpp', 'imgui_widgets.cpp')]
               if HAVE_IMGUI else [])
CXX_FLAGS = ['-x', 'c++', '-std=c++14', '-O1', '-g', '-w', '-fno-exceptions', '-fno-rtti', '-D_CRT_SECURE_NO_WARNINGS', '-DIMGUI_USER_CONFIG="menu_imconfig.h"', '-I', HERE, '-I', IMGUI]
LIBS = ['-luser32', '-lgdi32', '-lwinmm', '-lmfplat', '-lmfreadwrite', '-lmfuuid', '-lole32', '-lshlwapi', '-lshell32', '-lsetupapi']
# Media Foundation delay-loaded: Windows N without the Media Feature Pack has no MFPlat.dll, and the exe must still start
# there (the movies then play with FFmpeg, mf_ffmpeg.c); nnmovie_mf.c's movie_mf_present() is asked before any call.
LIBS += ['-ldelayimp', '-Wl,/DELAYLOAD:MFPlat.DLL', '-Wl,/DELAYLOAD:MFReadWrite.dll']
# mf_ffmpeg.c: the movie fallback for PCs whose Media Foundation cannot play the movies (plat_mf.c on FFmpeg's DLLs, which
# the exe loads at run time: nothing is linked). Built only with FFmpeg's headers: FFMPEG_ROOT (scripts\setup.py sets it),
# default deps\ffmpeg, the package scripts\fetch_media.py downloads; without them the exe simply has no fallback.
FFMPEG_ROOT = os.environ.get('FFMPEG_ROOT') or os.path.join(HERE, 'deps', 'ffmpeg')
HAVE_FFMPEG = os.path.isfile(os.path.join(FFMPEG_ROOT, 'include', 'libavcodec', 'avcodec.h'))
if HAVE_FFMPEG and not TARGET_POSIX:
    HOST_SOURCES.append('mf_ffmpeg.c')
    HOST_FLAGS = HOST_FLAGS + ['-I', os.path.join(FFMPEG_ROOT, 'include')]
# RECOMP_PACKAGE=1 (scripts/make_release_posix.py): the exe of the prebuilt runtime package: SDL3, FreeType, OpenSSL and FFmpeg are
# linked in (pkg-config --static, from a folder that has only their static libraries), no names of local functions and no paths of the
# computer that builds it. RECOMP_PREBUILT=1 (scripts/setup.py --runtime): the exe is not built here, so nothing of it is looked for
PACKAGE, PREBUILT = os.environ.get('RECOMP_PACKAGE') == '1', os.environ.get('RECOMP_PREBUILT') == '1'
if TARGET_POSIX:
    def pkg(*args):
        if PREBUILT:
            return []
        if PACKAGE:
            args = args + ('--static',)
        return subprocess.run(['pkg-config'] + list(args) + ['sdl3', 'freetype2', 'openssl', 'libavformat', 'libavcodec', 'libswscale', 'libswresample', 'libavutil'], capture_output=True, text=True, check=True).stdout.split()
    _sdl_inc = HOST_FLAGS.index('-I', HOST_FLAGS.index('-Ddyn_sym_count=(*game_dyn_sym_count_p)'))      # the SDL3 VC package: the system's SDL3 instead
    HOST_FLAGS = HOST_FLAGS[:_sdl_inc] + HOST_FLAGS[_sdl_inc + 2:] + PLAT_FLAGS + ['-I', os.path.join(HERE, 'plat')] + pkg('--cflags')
    # plat_mf.c: the Media Foundation subset nnmovie_mf.c uses, on FFmpeg. Online play (net_relay.c): Winsock from
    # plat/winsock2.h, UPnP on plain sockets (net_upnp.c); off unless asked for (net_relay.c). A tree without net_relay.c:
    # net_off.c answers "off", as with SSBU_ONLINE unset
    HOST_SOURCES = HOST_SOURCES + ['plat_posix.c', 'plat_mf.c']
    if 'net_relay.c' not in HOST_SOURCES:
        HOST_SOURCES = HOST_SOURCES + ['net_off.c']
    LIBS = pkg('--libs') + ['-lGL', '-lm', '-ldl', '-lpthread']      # libGL: the OpenGL front end is linked (not used)
    if TARGET_MACOS:                                     # OpenGL is a system framework; dl / pthread are in libSystem
        LIBS = pkg('--libs') + ['-framework', 'OpenGL', '-lm', '-lcompression', '-lobjc']
    # U2 (plan/phases/U2_menu_linux.md): the settings menu on Linux / macOS too: menu.cpp's own SDL branch, plat/windows.h
    # (C++-safe), the same Vulkan pass; the C++ library for ImGui's static locals
    CXX_FLAGS = CXX_FLAGS + PLAT_FLAGS + ['-I', os.path.join(HERE, 'plat')] + pkg('--cflags')
    if HAVE_IMGUI or PACKAGE:
        LIBS += ['-lc++'] if TARGET_MACOS else ['-lstdc++']
    if PACKAGE:
        HOST_FLAGS, CXX_FLAGS = ([f for f in l if f != '-g'] + ['-ffile-prefix-map=%s=.' % HERE, '-ffile-prefix-map=%s=imgui' % IMGUI] for l in (HOST_FLAGS, CXX_FLAGS))
        LIBS = LIBS + ['-Wl,-S,-x'] if TARGET_MACOS else [l for l in LIBS if l not in ('-lstdc++', '-latomic')] + ['-Wl,-Bstatic', '-lstdc++', '-Wl,-Bdynamic', '-static-libgcc', '-Wl,-s']


def debug_link_flags(out):
    """The exe's debug information (-g in HOST_FLAGS) and linker map, beside the exe: <exe>.pdb lets WinDbg / Visual Studio
    name the host functions of a minidump (hostrt.c), <exe>.map the freeze watchdog's report (nvn_vk_wd.c). /OPT and
    /INCREMENTAL as link.exe has them without /DEBUG, so the code is the same as before. /PDBALTPATH: the exe holds the
    file name of its .pdb, not the full path (which names the Windows user). Every link line of the tree should use this."""
    base = os.path.splitext(out)[0]
    return ['-Wl,/DEBUG', '-Wl,/PDB:' + base + '.pdb', '-Wl,/PDBALTPATH:%_PDB%', '-Wl,/MAP:' + base + '.map', '-Wl,/OPT:REF', '-Wl,/OPT:ICF', '-Wl,/INCREMENTAL:NO']


def lld_def_lib(def_path, lib):
    """An import library from a .def file, made by lld-link alone (no MSVC lib.exe, no Windows SDK)."""
    if os.path.exists(lib) and os.path.getmtime(lib) >= os.path.getmtime(def_path):
        return lib
    r = subprocess.run([LLD_LINK, '/machine:x64', '/def:' + def_path, '/out:' + lib], capture_output=True, text=True, errors='replace')
    if r.returncode:
        raise SystemExit('lld-link could not make %s from %s:\n%s' % (lib, def_path, (r.stdout + r.stderr)[-2000:]))
    return lib


def nocrt_fltused(libdir):
    """nocrt\\fltused.c -> an object defining _fltused, which clang references from every object that uses floating point
    (the C runtime defines it; the module DLLs have no C runtime). The game DLL has it in game_data.c."""
    src, obj = os.path.join(NOCRT_DIR, 'fltused.c'), os.path.join(libdir, 'fltused.obj')
    if not os.path.exists(obj) or os.path.getmtime(obj) < os.path.getmtime(src):
        r = subprocess.run([CLANG, '-c', '-O1'] + NOCRT_FLAGS + [src, '-o', obj], capture_output=True, text=True, errors='replace')
        if r.returncode:
            raise SystemExit('clang could not compile %s:\n%s' % (src, (r.stdout + r.stderr)[-2000:]))
    return obj


# (fix/install-launcher-errors) the linker's words for an object file that is not one (cut short by a stopped compile, emptied by
# an antivirus or a crash): "lld-link: error: obj_r1/c_0473.obj: unknown file type" (4 reports of 0.2.73 / 0.2.74). Its date is
# newer than its source, so every Resume linked it again and stopped the same way.
DAMAGED_RE = re.compile(r'(?:lld-link|ld\.lld|LINK)\s*:\s*(?:error|fatal error)[^:]*:\s*(.+?\.(?:obj|o)):\s*(?:unknown file type|file is too small|'
                        r'invalid or corrupt|not a COFF|truncated|bad file|invalid data|'
                        # (fix/build-interrupted-objects) a symbol table with zeros in it: "<obj>:  should not refer to special
                        # section 0" (the symbol's name, here empty, between the colon and "should")
                        r'(?:\S*\s+)?should not refer to special section|getSectionName failed|Invalid data was encountered)'
                        r'|^\s*(\S.*?\.obj)\s*:\s*fatal error LNK11(?:07|36)', re.I | re.M)      # (MSVC link.exe: path first)


# (fix/build-interrupted-objects) an object written seconds before the PC stopped (a crash, a forced power-off, a hard reset):
# NTFS keeps its name, size and date (they are journaled) but some or all of its 4 KB pages never reached the drive and read
# back as zeros. lld-link takes an object that is zeros from its start as an EMPTY object, with no error of its own: "undefined
# symbol" for everything it held; zeros in its symbol table give "<obj>:  should not refer to special section 0"; zeros in its
# code link without a word and crash in the game. Its date is newer than its source, so every later build kept it (a report of
# 0.2.85, 2026-12-09: four builds stopped by the PC, then the link failed the same way on every Resume). An object that never
# had a 4 KB page of zeros in those places (a COFF header, the section table, a symbol, the string table, a code section) is
# one the drive lost part of.
_ZERO_PAGE = bytes(4096)


def _zero_page_in(d, start, end):
    """a 4 KB page of the file (offsets aligned to 4096, as the cache writes them) inside [start, end) that is all zeros"""
    p = (start + 4095) // 4096 * 4096
    while p + 4096 <= end:
        if d[p:p + 4096] == _ZERO_PAGE:
            return True
        p += 4096
    return False


def crash_damaged(path):
    """True when the x64 COFF object at path has zeros where an object always has data (see above). False for a sound
    object, a file that is not an x64 COFF object (ELF, an import library: not judged) and a file that cannot be read."""
    try:
        with open(path, 'rb') as f:
            d = f.read()
    except OSError:
        return False
    n = len(d)
    if not n:
        return False                                    # (empty: lld-link says "unknown file type" itself, DAMAGED_RE)
    if not any(d[:64]):
        return True                                     # zeros from its start: a COFF header never is
    if n < 20 or d[:4] == b'\0\0\xff\xff':
        return False                                    # (bigobj / import object: not judged)
    import struct
    machine, nsec, _, symptr, nsym, opthdr, _ = struct.unpack_from('<HHIIIHH', d, 0)
    if machine != 0x8664:
        return False
    sec = 20 + opthdr
    if sec + 40 * nsec > n:
        return True
    for i in range(nsec):
        h = d[sec + 40 * i:sec + 40 * i + 40]
        if not any(h):
            return True                                 # a section header has at least a name
        size, ptr = struct.unpack_from('<II', h, 16)
        flags = struct.unpack_from('<I', h, 36)[0]
        if ptr and size:
            if ptr + size > n:
                return True
            if flags & 0x20 and _zero_page_in(d, ptr, ptr + size):         # IMAGE_SCN_CNT_CODE
                return True
    if not nsym:
        return False
    strtab = symptr + 18 * nsym
    if strtab + 4 > n:
        return True
    strsize = struct.unpack_from('<I', d, strtab)[0]
    if strsize < 4 or strtab + strsize > n or _zero_page_in(d, strtab + 4, strtab + strsize):
        return True
    zero18, i = bytes(18), 0
    while i < nsym:
        e = d[symptr + 18 * i:symptr + 18 * i + 18]
        if e == zero18:
            return True                                 # (an aux record may be zeros; a symbol never is)
        i += 1 + e[17]
    return False


def text_damaged(path):
    """True for a generated C file (or header) that is empty or holds zeros in its first or last 4 KB: written just before
    the PC stopped (see crash_damaged). clang -w compiles such a file without a word into an EMPTY object (zeros are
    whitespace to it), which then lacks every function of the file."""
    try:
        with open(path, 'rb') as f:
            head = f.read(4096)
            f.seek(max(0, os.path.getsize(path) - 4096))
            tail = f.read(4096)
    except OSError:
        return False
    return not head or b'\0' in head or b'\0' in tail


def unit_partner(p):
    """<dir>_big\\<unit>_b.obj (the -O0 half of a split unit, build_opt.py) -> <dir>\\<unit>.obj, its optimised half: a
    module's compile (build_nro.compile_jobs) decides from that one whether the unit is compiled again. Else None."""
    d, name = os.path.split(p)
    if d.endswith('_big') and name.endswith('_b.obj'):
        return os.path.join(d[:-4], name[:-6] + '.obj')
    return None


def link_failed_note(output, target):
    """the line after a failed link: what the linker's words point to (not always a game exe holding the file open)"""
    t = output or ''
    if re.search(r'undefined symbol|unresolved external', t, re.I):
        return ('could not link %s: symbols the objects should define are missing (an object file without the code it should '
                'hold: an earlier build stopped by a PC crash or forced power-off can leave such files)' % target)
    if re.search(r'permission denied|access is denied|being used by another process|cannot open (?:output )?file|failed to write|'
                 r'could not open .*\.(?:dll|lib|exe)', t, re.I):
        return 'could not link %s (is a game exe still running and holding it open?)' % target
    return 'could not link %s: see the linker\'s lines above' % target


def drop_damaged_objects(output, cwd=None, objs=None):
    """The objects the linker called damaged (DAMAGED_RE) are removed, so the compile step makes them again; prints
    "N damaged object file(s) removed" (install.py runs the build once more when it sees it). Returns how many.
    objs (fix/build-interrupted-objects): the link's objects; those crash_damaged finds are removed too (an all-zero object
    gives only "undefined symbol"). The optimised half of a removed -O0 half (unit_partner) goes with it."""
    n, gone = 0, []
    found = [(m.group(1) or m.group(2)).strip().strip('"') for m in DAMAGED_RE.finditer(output or '')]
    found = [p if os.path.isabs(p) else os.path.join(cwd or os.getcwd(), p) for p in found]
    if objs and output:
        seen = set(os.path.normcase(os.path.abspath(p)) for p in found)
        found += [o for o in objs if os.path.normcase(os.path.abspath(o)) not in seen and crash_damaged(o)]
    for p in found:
        try:
            if os.path.isfile(p):
                os.remove(p)
                n += 1
                gone.append(os.path.basename(p))
        except OSError:
            pass
        q = unit_partner(p)
        try:
            if q and os.path.isfile(q):
                os.remove(q)
        except OSError:
            pass
    if n:
        print('%d damaged object file(s) removed (cut short, emptied or zeroed: a stopped compile, a PC crash, an antivirus: %s): '
              'they are compiled again' % (n, ', '.join(gone[:6]) + (' ...' if len(gone) > 6 else '')), flush=True)
    return n


def link_dll(objs, dll, rsp, implib=True, fltused=False):
    """Objects -> DLL: with clang's default linker (MSVC link.exe and the static C runtime) or, under RECOMP_NOCRT, with
    lld-link alone against the import libraries of nocrt\\ (ucrtbase.dll, ntdll.dll). fltused: add the _fltused object
    (DLLs whose objects do not define it). Returns the CompletedProcess."""
    libdir = os.path.join(HERE, 'obj_nocrt')
    if NOCRT and fltused:
        os.makedirs(libdir, exist_ok=True)
        objs = list(objs) + [nocrt_fltused(libdir)]
    def short(o):            # relative to the build folder: clang hands MSVC link.exe ONE line of objects, at most 131071 characters
        try:                 # (the split's -O0 units, build_opt.py, made ~2000 absolute paths pass that: LNK1170)
            r = os.path.relpath(o)
            return r if len(r) < len(o) else o
        except ValueError:   # another drive
            return o
    with open(rsp, 'w') as f:
        f.write('\n'.join('"%s"' % short(o).replace('\\', '/') for o in objs))
    if TARGET_MACOS:          # a .dylib found through the exe's rpath; undefined names resolve at load, as on Linux
        return subprocess.run([CLANG, '-dynamiclib', '@' + rsp, '-o', dll] + PLAT_FLAGS + ['-lm', '-Wl,-install_name,@rpath/' + os.path.basename(dll), '-Wl,-undefined,dynamic_lookup'], capture_output=True, text=True, errors='replace')
    if TARGET_LINUX:          # a .so: -z now resolves everything at load, as a DLL is
        return subprocess.run([CLANG, '-shared', '@' + rsp, '-o', dll] + PLAT_FLAGS + ['-lm', '-Wl,-soname,' + os.path.basename(dll), '-Wl,-z,now'], capture_output=True, text=True, errors='replace')
    if not NOCRT:
        return subprocess.run([CLANG, '-shared', '@' + rsp, '-o', dll], capture_output=True, text=True, errors='replace')
    os.makedirs(libdir, exist_ok=True)
    libs = [lld_def_lib(os.path.join(NOCRT_DIR, n + '.def'), os.path.join(libdir, n + '.lib')) for n in ('ucrtbase_min', 'ntdll_min')]
    argv = [LLD_LINK, '/dll', '/noentry', '/nodefaultlib', '/machine:x64', '/out:' + dll, '@' + rsp] + libs
    return subprocess.run(argv + (['/implib:' + dll[:-4] + '.lib'] if implib else []), capture_output=True, text=True, errors='replace')


def sdklift_parts(objdir, n=16):
    """macOS: sdklift_gen.c as n units of about the same size (one clang alone takes 24 s for it): its functions lose `static`
    (hidden outside the library all the same), every unit has the declarations, the tables go to the last one."""
    src = os.path.join(HERE, 'sdklift_gen.c')
    out = [os.path.join(objdir, 'sdklift_gen_%02d.c' % i) for i in range(n)]
    if all(os.path.exists(o) and os.path.getmtime(o) >= max(os.path.getmtime(src), os.path.getmtime(os.path.abspath(__file__))) for o in out):
        return out
    with open(src) as f:
        text = f.read()
    text = text.replace('\nstatic void f_', '\nvoid f_')
    first = re.search(r'^void f_\w+\(Ctx \*c\) \{', text, re.M).start()
    last = text.index('\n#undef call_indirect') + 1
    funcs = re.split(r'(?m)^(?=void f_\w+\(Ctx \*c\) \{)', text[first:last])
    head, units, size = text[:first].replace('static void sdk_call_indirect', 'void sdk_call_indirect'), [''], 0
    for fn in funcs:
        if size > (last - first) / n and len(units) < n:
            units.append('')
            size = 0
        units[-1] += fn
        size += len(fn)
    units += [''] * (n - len(units))
    units[-1] += text[last:].replace('static void sdk_call_indirect', 'void sdk_call_indirect')
    for o, u in zip(out, units):
        with open(o, 'w') as f:
            f.write(head + u)
    return out


def compile_game_data(objdir, shim, sdk_only=False):
    """The DLL's shim and GAME_DATA_SOURCES (the dump-derived host tables and the lifted SDK code) -> objects."""
    os.makedirs(objdir, exist_ok=True)
    newest_h = max([os.path.getmtime(os.path.join(HERE, h)) for h in os.listdir(HERE) if h.endswith('.h')] + [os.path.getmtime(os.path.abspath(__file__))])
    flags = ['-c', '-O1', '-w', '-fno-strict-aliasing', '-DSDKLIFT_GEN', '-I', HERE, '-I', GEN] + NOCRT_FLAGS + PLAT_FLAGS + os.environ.get('RECOMP_DATA_CFLAGS', '').split()
    # (29/12) the flags are written beside each object (<object>.flags): made with others (the write marks on or off), it is made again. By the
    # dates alone a library with the marks could keep lifted SDK code without them, whose writes the rollback would not see.
    want, jobs, objs = repr((CLANG, flags)), [], []
    def old(o, t):
        try:
            with open(o + '.flags', encoding='utf-8') as f:
                return f.read() != want or os.path.getmtime(o) < t
        except OSError:
            return True
    occ = os.environ.get('RECOMP_OCC', '') not in ('', '0')          # (scripts/setup.py turns it on: then sdklift_gen.c is in several files, build_opt.py)
    for src in [os.path.join(HERE, 'sdklift_gen.c')] if sdk_only else [shim] + [os.path.join(HERE, n) for n in GAME_DATA_SOURCES if not (occ and n == 'sdklift_gen.c')]:
        if not os.path.exists(src):
            print('%s is missing: an earlier step of scripts/setup.py writes it (tables, sdk, modules)' % src)
            return None
        if TARGET_MACOS and os.path.basename(src) == 'sdklift_gen.c':
            for part in sdklift_parts(objdir):
                objs.append(part[:-2] + '.obj')
                if old(objs[-1], max(os.path.getmtime(part), newest_h)):
                    jobs.append([CLANG] + flags + [part, '-o', objs[-1]])
            continue
        # a shim other than the default gets an object of its own name: setup.py --rollback links game_shim_r1.c into the
        # same data folder, and the default shim's newer object would otherwise be taken for it (r1_m1 / r1_m2 undefined)
        name = '_shim' if os.path.basename(shim) == 'game_shim_eh.c' else '_shim_' + os.path.basename(shim)[:-2]
        obj = os.path.join(objdir, (name if src == shim else os.path.basename(src)[:-2]) + '.obj')
        objs.append(obj)
        # (sdklift_gen.obj: when build_opt.py's pipeline made it, its own stamp _sdk_pipe.txt answers for the flags)
        if old(obj, max(os.path.getmtime(src), newest_h)) if not (os.path.basename(src) == 'sdklift_gen.c' and os.path.exists(os.path.join(objdir, '_sdk_pipe.txt'))) \
                else not os.path.exists(obj) or os.path.getmtime(obj) < max(os.path.getmtime(src), newest_h):
            jobs.append([CLANG] + flags + [src, '-o', obj])
    failed = 0
    for argv in jobs:                        # (a build stopped half way: no object with another one's flags beside it)
        if os.path.exists(argv[-1] + '.flags'):
            os.remove(argv[-1] + '.flags')
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        for argv, r in zip(jobs, pool.map(lambda a: subprocess.run(a, capture_output=True, text=True, errors='replace'), jobs)):
            if r.returncode:
                failed += 1
                print('FAILED %s\n%s' % (os.path.basename(argv[-3]), (r.stdout + r.stderr)[-3000:]))
            else:
                with open(argv[-1] + '.flags', 'w', encoding='utf-8') as f:
                    f.write(want)
    if occ:
        objs += sorted(os.path.join(objdir, n) for n in os.listdir(objdir) if n.startswith('sdklift_gen_') and n.endswith('.obj'))
    return None if failed else objs


def occ_objects(name):
    """RECOMP_OCC=1 (scripts/setup.py: its default on Windows): the objects our own compiler made of a module (tools/occ/occ_build.py)"""
    if os.environ.get('RECOMP_OCC', '') in ('', '0'):
        return []
    import game_code
    return game_code.occ_build().objects(name)


def build_game_dll():
    dll = os.path.join(HERE, GAME_DLL)
    lib = dll if TARGET_POSIX else dll[:-4] + '.lib'          # Linux: the exe links against the .so itself
    shim = os.path.join(HERE, os.environ.get('RECOMP_SHIM', 'game_shim_eh.c'))
    data_dir = OBJ + '_data'                 # beside OBJ, not in it (cmd_compile removes what it does not know there)
    data_objs = compile_game_data(data_dir, shim)
    if data_objs is None:
        return 1
    code = None
    if os.environ.get('RECOMP_CODE_CHECK', '1') not in ('', '0'):      # (online-mm 15/11) the DLL's game code (game_code.py)
        code = game_code_object(data_dir)
        if code is None:
            return 1
        data_objs = data_objs + [os.path.join(data_dir, 'game_code_dll.obj')]
    objs = sorted(os.path.join(OBJ, n) for n in os.listdir(OBJ) if n.endswith('.obj')) + data_objs
    if os.path.isdir(OBJ_BIG):               # the -O0 units of the split files (build_opt.py)
        objs += sorted(os.path.join(OBJ_BIG, n) for n in os.listdir(OBJ_BIG) if n.endswith('_b.obj'))
    objs += occ_objects('main')
    newest = max(os.path.getmtime(o) for o in objs)
    if os.path.exists(dll) and os.path.exists(lib) and os.path.getmtime(dll) >= newest:
        # (online-mm) the dates alone kept a DLL copied in by hand (13/11: a test DLL newer than every object of an update):
        # a DLL without this code is linked again from the objects
        import game_code
        have = game_code.read_code(dll, b'SSBU-GAME-CODE:') if code and not TARGET_POSIX else code
        if have == code:
            return 0
        print('%s carries the game code %s, its objects and sources give %s: linked again' % (GAME_DLL, have or '(none)', code), flush=True)
    t0 = time.time()
    r = link_dll(objs, dll, os.path.join(data_dir, 'link.rsp'))
    print((r.stdout + r.stderr)[-4000:])
    if r.returncode == 0:
        print('linked %s: %.0f MB in %.0fs%s' % (dll, os.path.getsize(dll) / 1048576.0, time.time() - t0, ' (lld-link, no C runtime)' if NOCRT else ''))
    else:
        if not drop_damaged_objects(r.stdout + r.stderr, objs=objs):
            print(link_failed_note(r.stdout + r.stderr, GAME_DLL))
    return r.returncode


def game_code_object(data_dir):
    """(online-mm 15/11) game_code_dll.c in the DLL's data folder: the export ssbu_dll_code = the DLL's part of the game code
    (game_code.py: our sources in the DLL and its compile settings), also in a section .ssbuid that the launcher reads
    without loading the DLL. Written and compiled again only when the code changes. Returns the code, None if it failed."""
    import game_code
    code = game_code.dll_code(HERE)
    src, obj = os.path.join(data_dir, 'game_code_dll.c'), os.path.join(data_dir, 'game_code_dll.obj')
    text = ('/* written by build.py (game_code.py): the code of the game DLL. No game content. */\n'
            '#ifdef _WIN32\n__declspec(dllexport) __attribute__((section(".ssbuid"))) const char ssbu_dll_code[] = "SSBU-GAME-CODE:%s";\n'
            '#else\n__attribute__((visibility("default"))) const char ssbu_dll_code[] = "SSBU-GAME-CODE:%s";\n#endif\n') % (code, code)
    try:
        old = open(src).read()
    except OSError:
        old = None
    if old != text:
        with open(src, 'w') as f:
            f.write(text)
    if not os.path.exists(obj) or os.path.getmtime(obj) < os.path.getmtime(src):
        r = subprocess.run([CLANG, '-c', '-O1', '-w'] + NOCRT_FLAGS + PLAT_FLAGS + [src, '-o', obj], capture_output=True, text=True, errors='replace')
        if r.returncode:
            print('FAILED game_code_dll.c\n%s' % (r.stdout + r.stderr)[-2000:])
            return None
    return code


def game_import_lib(objdir):
    """The exe's import library of the game DLL, made from nocrt\\ssbu_game.def (the DLL's exports), not by linking the
    DLL: the exe links without the game DLL, on a PC without any dump (scripts/make_release.py)."""
    import re
    with open(os.path.join(NOCRT_DIR, 'ssbu_game.def')) as f:
        text = re.sub(r'(?m)^LIBRARY\s+\S+', 'LIBRARY ' + GAME_DLL, f.read())
    d = os.path.join(objdir, 'ssbu_game_import.def')
    if not os.path.exists(d) or open(d).read() != text:
        with open(d, 'w') as f:
            f.write(text)
    return lld_def_lib(d, os.path.join(objdir, 'ssbu_game_import.lib'))


def game_stub(objdir):
    """(macOS, Linux) game_import_lib's counterpart: an empty library with the game library's name and the exports of
    nocrt/ssbu_game.def, to link the exe against. The real one is made on the player's computer and found beside the exe."""
    with open(os.path.join(NOCRT_DIR, 'ssbu_game.def')) as f:
        names = re.findall(r'(?m)^[ \t]+(\w+)', f.read().split('EXPORTS', 1)[1])
    d = os.path.join(objdir, 'stub')
    os.makedirs(d, exist_ok=True)
    src, lib = os.path.join(d, 'stub.c'), os.path.join(d, GAME_DLL)
    with open(src, 'w') as f:
        f.write(''.join('__attribute__((visibility("default"))) void %s(void) {}\n' % n for n in names))
    how = MACOS_MIN + ['-dynamiclib', '-Wl,-install_name,@rpath/' + GAME_DLL] if TARGET_MACOS else ['-shared', '-Wl,-soname,' + GAME_DLL]
    r = subprocess.run([CLANG, '-fPIC'] + how + [src, '-o', lib], capture_output=True, text=True, errors='replace')
    if r.returncode:
        raise SystemExit('the stand-in for the game library could not be linked:\n' + (r.stdout + r.stderr)[-2000:])
    return lib


GAME_CODE_FLAGS = []       # (online-mm 15/11) cmd_link: -DSSBU_EXE_CODE / -DSSBU_DLL_WANT for game_code.c


def compile_host(job):
    src, obj = job
    flags = CXX_FLAGS if src.endswith('.cpp') else HOST_FLAGS
    if os.path.basename(src) == 'game_code.c':
        flags = flags + GAME_CODE_FLAGS
    if os.path.basename(src) == 'zstd_native.c':     # (round 21) the vendored zstd 1.3.5 decoder (runtime/zstd135): library code, built -O2
        flags = flags + ['-O2']
    r = subprocess.run([CLANG, '-c'] + flags + [src, '-o', obj], capture_output=True, text=True)
    return src, r.returncode, (r.stdout + r.stderr)[-3000:]


VERSION_RC = r'''LANGUAGE 0x09, 0x01
%s
1 VERSIONINFO
FILEVERSION 0,2,0,0
PRODUCTVERSION 0,2,0,0
FILEFLAGSMASK 0x3f
FILEFLAGS 0x0
FILEOS 0x40004
FILETYPE 0x1
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904B0"
    BEGIN
      VALUE "CompanyName", "SSBU Arena\0"
      VALUE "FileDescription", "SSBU Arena\0"
      VALUE "ProductName", "SSBU Arena\0"
      VALUE "InternalName", "%s\0"
      VALUE "LegalCopyright", "GPL-3.0-or-later\0"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
'''


def arena_resource(objdir, exe):
    """the exe's Windows resources (llvm-rc, beside clang): the name Task Manager and Explorer show ("SSBU Arena", whatever
    the file is called: ssbu_native, the rollback or the menu host) and the Arena icon (arena.ico beside the build, else
    media\\arena.ico of the tree), when there is one. None when llvm-rc is missing: the exe is linked without them."""
    rc_exe = os.path.join(os.path.dirname(CLANG), 'llvm-rc.exe')
    if not os.path.exists(rc_exe):
        return None
    ico = next((p for p in (os.path.join(HERE, 'arena.ico'), os.path.join(HERE, '..', '..', 'media', 'arena.ico')) if os.path.exists(p)), None)
    rc, res = os.path.join(objdir, 'arena.rc'), os.path.join(objdir, 'arena.res')
    with open(rc, 'w', newline='\r\n') as f:
        f.write(VERSION_RC % ('1 ICON "%s"' % os.path.abspath(ico).replace('\\', '\\\\') if ico else '', os.path.splitext(exe)[0]))
    r = subprocess.run([rc_exe, '/fo', res, rc], capture_output=True, text=True, errors='replace')
    if r.returncode:
        print('arena.rc: llvm-rc failed, linked without the resources:\n' + (r.stdout + r.stderr)[-1500:])
        return None
    return res


def c_included(path, seen=None):
    """the .c files of HERE that a source includes (and those they include): nnfs.c has arcpack.c, which has arclink.c; rb_net.c the rb_*.c. An
    edit of one must rebuild the object of the source that includes it"""
    seen = set() if seen is None else seen
    with open(path, 'rb') as f:
        for n in re.findall(rb'^[ \t]*#[ \t]*include[ \t]+"([\w/]+\.c)"', f.read(), re.M):
            p = os.path.join(HERE, n.decode())
            if p not in seen and os.path.isfile(p):
                seen.add(p)
                c_included(p, seen)
    return seen


def cmd_link(host_only=False):
    if not host_only and build_game_dll():
        return 1
    exe = os.environ.get('RECOMP_EXE', 'ssbu_native.exe')      # parallel work: one exe name per worker
    out = os.path.join(HERE, exe)
    # (Arena) the R1 exe has its own objects (r1src/nncxxrt.c): one folder per exe name and kind, never a stale mix
    objdir = os.path.join(HERE, 'obj_host', os.path.splitext(exe)[0] + ('_ldn' if LDN_ONLINE else '') + ('_r1' if os.environ.get('RECOMP_R1') == '1' else ''))
    os.makedirs(objdir, exist_ok=True)
    t0 = time.time()
    newest_dep = max([os.path.getmtime(os.path.join(HERE, h)) for h in os.listdir(HERE) if h.endswith(('.h', '.inc'))] + [os.path.getmtime(os.path.join(HERE, 'build.py'))])
    if TARGET_POSIX:                                     # every host source includes plat/windows.h
        newest_dep = max([newest_dep] + [os.path.getmtime(os.path.join(HERE, 'plat', h)) for h in os.listdir(os.path.join(HERE, 'plat')) if h.endswith('.h')])
    # nvn_vk.c includes the other nvn_vk*.c files as one translation unit: an edit of one of them must rebuild nvn_vk.obj
    newest_vk = max(os.path.getmtime(os.path.join(HERE, n)) for n in os.listdir(HERE) if n.startswith('nvn_vk') and n.endswith('.c'))
    objs, jobs = [], []
    if not HAVE_IMGUI:
        print('settings menu: Dear ImGui not found in %s (IMGUI_ROOT): built without it (menu_stub.c; F1 does nothing)' % IMGUI)
    # RECOMP_R1=1: the rollback exe (ssbu_native_rb.exe, scripts/setup.py --rollback): its C++ runtime marks the pages it
    # writes (r1src/nncxxrt.c, R1_MARK), like the game DLL built with -DR1_MARK (ssbu_game_r1.dll) it imports
    r1 = os.environ.get('RECOMP_R1') == '1'
    if 'game_code.c' in HOST_SOURCES:
        # (online-mm 15/11) the exe's part of the game code and the DLL part it expects (game_code.py), compiled into game_code.c;
        # its object is made again when they change (stamp _game_code.txt beside it)
        import game_code
        exe_c, dll_c = game_code.exe_part(HERE, HOST_SOURCES), game_code.dll_part(HERE)
        sim, sim_set = game_code.sim_flags(exe_c, dll_c)      # (sim_version.py: one number on every system, for the proven builds only)
        GAME_CODE_FLAGS[:] = ['-DSSBU_EXE_CODE="%s"' % exe_c, '-DSSBU_DLL_WANT="%s"' % dll_c, '-DSSBU_SIM="%s"' % sim, '-DSSBU_SIM_SETTINGS="%s"' % sim_set]
        made = ' '.join([exe_c, dll_c] + ([sim, sim_set] if sim else []))
        stamp, obj = os.path.join(objdir, '_game_code.txt'), os.path.join(objdir, 'game_code.obj')
        try:
            have = open(stamp).read().strip()
        except OSError:
            have = None
        if have != made:
            if os.path.exists(obj):
                os.remove(obj)
            with open(stamp, 'w') as f:
                f.write(made + '\n')
        print('game code: exe e%s, expects the game DLL part d%s; %s' % (exe_c, dll_c, 'simulation %s with the DLL settings %s' % (sim, sim_set) if sim else 'not a proven build (sim_version.py): no common number'), flush=True)
    for n in HOST_SOURCES + ['gamedll.c'] + ([] if HAVE_IMGUI else ['menu_stub.c']):
        src, obj = os.path.join(HERE, 'r1src' if r1 and n == 'nncxxrt.c' else '', n), os.path.join(objdir, n[:-2] + '.obj')
        objs.append(obj)
        if not os.path.exists(obj) or os.path.getmtime(obj) < max([os.path.getmtime(src), newest_dep, newest_vk if n == 'nvn_vk.c' else 0] + [os.path.getmtime(p) for p in c_included(src)]):
            jobs.append((src, obj))
    for src in CXX_SOURCES:                          # U1: the settings menu (C++); imgui's own files depend on their source and menu_imconfig.h only
        obj = os.path.join(objdir, os.path.splitext(os.path.basename(src))[0] + '_cxx.obj')
        objs.append(obj)
        dep = newest_dep if src.endswith('menu.cpp') else os.path.getmtime(os.path.join(HERE, 'menu_imconfig.h'))
        if not os.path.exists(obj) or os.path.getmtime(obj) < max(os.path.getmtime(src), dep):
            jobs.append((src, obj))
    failed = 0
    with concurrent.futures.ThreadPoolExecutor(16) as pool:
        for src, code, err in pool.map(compile_host, jobs):
            if code:
                failed += 1
                print('FAILED %s\n%s' % (os.path.basename(src), err))
    if failed:
        return 1
    if TARGET_MACOS:          # host alone (build.py host): the game library's names are left to be found at load
        import mac_reserve
        game = [game_stub(objdir)] if host_only and PACKAGE else ['-Wl,-undefined,dynamic_lookup'] if host_only else [os.path.join(HERE, GAME_DLL)]
        r = subprocess.run([CLANG] + MACOS_MIN + objs + game + ['-Wl,-rpath,@executable_path'] + mac_reserve.LINK_FLAGS + LIBS + ['-o', out], capture_output=True, text=True, errors='replace')
        if r.returncode == 0:
            mac_reserve.reserve(out)      # the game's fixed addresses, set aside when the program is loaded
    elif TARGET_LINUX:
        game = [game_stub(objdir)] if host_only and PACKAGE else ['-Wl,--unresolved-symbols=ignore-in-object-files'] if host_only else ['-L', HERE, '-l:' + GAME_DLL]      # host alone: a compile + link check, not runnable
        r = subprocess.run([CLANG] + objs + game + ['-Wl,-rpath,$ORIGIN'] + LIBS + ['-o', out], capture_output=True, text=True, errors='replace')
    else:
        res = arena_resource(objdir, exe)
        r = subprocess.run([CLANG] + objs + (['-Wl,' + res] if res else []) + [game_import_lib(objdir), os.path.join(SDL_DIR, 'SDL3.lib')] + LIBS + debug_link_flags(out) + ['-o', out], capture_output=True, text=True, errors='replace')
    if r.returncode == 0 and not TARGET_POSIX:
        import shutil
        try:
            shutil.copy2(os.path.join(SDL_DIR, 'SDL3.dll'), os.path.join(HERE, 'SDL3.dll'))
        except PermissionError:                  # a running game holds the copy beside it (the same file): keep it
            if not os.path.exists(os.path.join(HERE, 'SDL3.dll')):
                raise
    print((r.stdout + r.stderr)[-4000:])                 # link.exe reports its errors on stdout
    if r.returncode == 0:
        print('linked %s: %.1f MB in %.1fs (%d host files recompiled)' % (out, os.path.getsize(out) / 1048576.0, time.time() - t0, len(jobs)))
    return r.returncode


if __name__ == '__main__':
    if sys.argv[1] == 'compile':
        args = [a for a in sys.argv[2:] if not a.startswith('--')]
        if not any(a.startswith('--opt=') for a in sys.argv) and '--plain' not in sys.argv:
            # the default: the optimised build (clang 9 -O1, functions over 20,000 statements unoptimised, 180 s per file
            # with automatic fallback; plan\phases\P3_performance.md section 4). --opt=<level> or --plain = this file's own compiler loop.
            import build_opt
            sys.exit(build_opt.cmd_main(int(args[0]) if args else 28))
        sys.exit(cmd_compile(int(args[0]) if args else 28, '--force' in sys.argv))
    if sys.argv[1] == 'nro':                 # run-time modules, one DLL each: python build.py nro <module> ... (build_nro.py)
        # default: the optimised modules, i.e. the folder nnro.c loads by default (build_opt.py: gen_nro_eh_o2, obj_nro_eh_o2,
        # nro_bin_eh_o2). --plain = build_nro.py's own -O0 loop into nro_bin_eh (run those with SSBU_NRO_BIN=nro_bin_eh).
        rest = [a for a in sys.argv[2:] if a != '--plain']
        if '--plain' not in sys.argv:
            import build_opt
            jobs = int(rest.pop(0)) if rest and rest[0].isdigit() else 28
            sys.exit(build_opt.cmd_nro(jobs, rest))
        import build_nro
        sys.exit(build_nro.main(rest))
    if sys.argv[1] == 'host':                # the exe alone, nothing of the game in it or needed (scripts/make_release.py)
        sys.exit(cmd_link(host_only=True))
    if sys.argv[1] == 'sdkparts':            # macOS: only the lifted SDK code's units (setup.py: beside the game's code)
        sys.exit(0 if compile_game_data(OBJ + '_data', '', True) else 1)
    if sys.argv[1] == 'gamedll':             # the game DLL alone, from the objects of compile (scripts/setup.py with a runtime package)
        sys.exit(build_game_dll())
    sys.exit(cmd_link())
