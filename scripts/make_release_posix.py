#!/usr/bin/env python3
"""The prebuilt runtime for macOS and Linux (scripts/make_release.py's counterpart): SSBU Arena's program without anything of the
game, with its libraries, so that a player needs neither Homebrew nor development packages. Only the game library is still made on
the player's computer, from the player's own game (scripts/setup.py --runtime).

    python3 scripts/make_release_posix.py [--out dist] [--work /tmp/arena-runtime] [--llvm <folder with bin/clang>] [--allow-dirty]
    python3 scripts/make_release_posix.py --audit <package.zip>          only the checks of a finished package

Run it on the system it is for. It needs clang, cmake, ninja, make, pkg-config, perl (OpenSSL's configure), Python with Pillow and
deps/suyu (scripts/linux/install_deps.sh, scripts/macos/install_mac.sh). Linux: on a system whose glibc is the oldest one to support
(GLIBC_MAX: Ubuntu 22.04's), with the development packages of X11, Wayland, PipeWire and PulseAudio that SDL's docs/README-linux.md
names: it finds those libraries when the game runs. On x86-64, nasm too (FFmpeg).

Linked into the program, from the sources in SOURCES (each checked by its SHA-256): SDL3, FreeType, OpenSSL's libcrypto, FFmpeg (the
VP9 and Vorbis decoders and the Matroska reader alone, under the LGPL), Dear ImGui. Beside it: ssbu_glslang (glslang and
SPIRV-Tools), libopus, lz4 (for the install) and, on macOS, the Vulkan loader and MoltenVK (Linux has its own Vulkan loader, with its drivers); on
Linux LLVM's opt and llc, for the players whose compiler has not them.

Everything is built in --work, outside of anybody's home folder: FFmpeg and OpenSSL write their folder into their libraries. The
checks (audit) refuse a package with a path of a home folder or this user's name in it, a library that a clean system does not have,
a newer glibc or macOS than promised, or a file nobody named."""
import argparse
import getpass
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.request
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [os.path.join(REPO, 'scripts'), os.path.join(REPO, 'tools', 'vk')]
import make_release                                                                # noqa: E402  (audit_skip, git)
import seed_mac                                                                    # noqa: E402
import setup                                                                       # noqa: E402

MAC = sys.platform == 'darwin'
GLIBC_MAX = (2, 35)                                  # Ubuntu 22.04, and the sysroot of OpenSmash's build kit
MAC_MIN = '14.4'                                     # setup.MAC_MIN
VULKAN = '1.4.370.0'
KHRONOS = 'https://github.com/KhronosGroup/'
GLSLANG = [('glslang', KHRONOS + 'glslang/archive/refs/tags/16.6.0.tar.gz', '9c09b901149c729df745057dafa815278aaa101b84d2b6e14f16a42de52f97f2'),
           ('SPIRV-Tools', KHRONOS + 'SPIRV-Tools/archive/ef96ed763b43b59b33b31b362f09a02b729fa1c9.tar.gz', '82c62146083fd558735a3171cf97cfc47903ca7d368482e87f94bd44883c0f00'),
           ('SPIRV-Headers', KHRONOS + 'SPIRV-Headers/archive/496543121ce6419f23d6fa5d7194ba66c36212d2.tar.gz', 'a9bb9c48713245eacf97cc539b6f1d45405a92d8813f8b82e635f0a085ee9898')]
# name: (version, address, SHA-256, its licence's file(s), the licence, what it is used for)
SOURCES = {
    'SDL3': ('3.4.22', 'https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz',
             '60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427', ['LICENSE.txt'], 'Zlib', 'window, controllers, sound'),
    'FreeType': ('2.15.0', 'https://downloads.sourceforge.net/project/freetype/freetype2/2.15.0/freetype-2.15.0.tar.xz',
                 '93cd47eb719c325107f2d3cf087d06299e944c3b48a40b55537302304dea1dd5', ['LICENSE.TXT', 'docs/FTL.TXT'], 'FreeType License (FTL)', 'fonts'),
    'OpenSSL': ('3.5.10', 'https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz',
                '809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03', ['LICENSE.txt'], 'Apache-2.0', 'checksums (libcrypto)'),
    'FFmpeg': ('8.1.3', 'https://ffmpeg.org/releases/ffmpeg-8.1.3.tar.xz',
               '7138d28c96d9d3e3af4ee3d8cad72741f8ffb40da90c1112235dea3ecd3178a3', ['COPYING.LGPLv2.1', 'LICENSE.md'], 'LGPL-2.1-or-later', 'the movies: VP9 and Vorbis only, no GPL part'),
    'Opus': ('1.6.1', 'https://ftp.osuosl.org/pub/xiph/releases/opus/opus-1.6.1.tar.gz',
             '6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1', ['COPYING'], 'BSD-3-Clause', 'music and sounds'),
    'lz4': ('1.10.0', 'https://github.com/lz4/lz4/releases/download/v1.10.0/lz4-1.10.0.tar.gz',
            '537512904744b35e232912055ccf8ec66d768639ff3abe5788d90d792ec5f48b', ['lib/LICENSE'], 'BSD-2-Clause', "opens the game's program files at the install (tools/arena_cli/own_lz4)"),
    'glslang': ('16.6.0', GLSLANG[0][1], GLSLANG[0][2], ['LICENSE.txt'], 'BSD-3-Clause and others (LICENSE-glslang.txt)', 'shaders'),
    'SPIRV-Tools': (GLSLANG[1][1].split('/')[-1][:10], GLSLANG[1][1], GLSLANG[1][2], ['LICENSE'], 'Apache-2.0', 'shaders'),
}
SOURCES_MAC = {
    'Vulkan-Loader': (VULKAN, KHRONOS + 'Vulkan-Loader/archive/refs/tags/vulkan-sdk-%s.tar.gz' % VULKAN,
                      '9cee8f35624609197e5d9893867bd49b6be2c527099925bf782c916883abaff3', ['LICENSE.txt'], 'Apache-2.0', 'finds MoltenVK'),
    'MoltenVK': ('1.4.2', KHRONOS + 'MoltenVK/releases/download/v1.4.2/MoltenVK-macos.tar',
                 'f95765a6229cb7b915990a2890ce12ebe36a730b021545d3d52ae69ce4c4024e', ['LICENSE'], 'Apache-2.0', 'Vulkan on Metal (its own build, unchanged)'),
}
# opt and llc for the players whose compiler comes without them (OpenSmash's build kit): the kit's own LLVM (its kit_parts.json;
# tools/arena_cli/ready.py KIT_FILE), because they read what its clang writes. x86-64 alone
LLVM_TOOLS = ('opt', 'llc')
SOURCES_LINUX = {
    'LLVM': ('23.1.8', 'https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.8/llvm-project-23.1.8.src.tar.xz',
             '3c29e3e3f31b01df916fabbbf3590bb1901e6e88f96daa1891f9722a33916433', ['llvm/LICENSE.TXT'], 'Apache-2.0 WITH LLVM-exception', 'opt and llc: they compile the game library'),
}
HEADERS = ('vulkan-sdk-' + VULKAN, KHRONOS + 'Vulkan-Headers/archive/refs/tags/vulkan-sdk-%s.tar.gz' % VULKAN, 'e5c30210ffe513138552c12f5e3cc98224c9982df6ed93a4b7c76e7a8524ac1e')
IMGUI = ('1.91.9b', 'https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9b.tar.gz', '8e1bbc76c71d74fef2fb85db7e7ca8eba13d6a86623c54992b60162db554ffdb')
EXE = setup.LINUX_EXE
ICD = 'MoltenVK_icd.json'
# what a program of the package may ask of the system it runs on
SYSTEM = {'linux': re.compile(r'^(libc|libm|libdl|libpthread|librt|libGL)\.so\.\d$|^ld-linux-x86-64\.so\.2$'),
          'macos': re.compile(r'^(/usr/lib/|/System/Library/Frameworks/)')}
# the shader lists of tools/vk: without them the preparation makes too much (what Arena never shows) and too little (pipelines in a fight)
MAC_SEED = 'pipes_seed_mac.bin'
LISTS = {'linux': {make_release.SKIP, make_release.SEED}, 'macos': {make_release.SKIP, MAC_SEED}}
NAMES = {'linux': {EXE, 'ssbu_glslang.so', 'libopus.so.0', 'liblz4.so', *LISTS['linux'], *LLVM_TOOLS},
         'macos': {EXE, 'ssbu_glslang.dylib', 'libopus.0.dylib', 'liblz4.dylib', 'libvulkan.1.dylib', 'libMoltenVK.dylib', ICD, *LISTS['macos']}}
TEXTS = re.compile(r'^(manifest\.json|README\.txt|THIRD-PARTY\.txt|LICENSE-[A-Za-z0-9_.-]+\.txt)$')


def say(s=''):
    print(s, flush=True)


def run(argv, cwd=None, env=None, log=None):
    """a program; its output in the log, shown when it fails"""
    r = subprocess.run(argv, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = r.stdout.decode('utf-8', 'replace')
    if log:
        with open(log, 'a', encoding='utf-8') as f:
            f.write('\n$ %s\n%s' % (' '.join(argv), out))
    if r.returncode:
        sys.exit('%s failed (exit %d):\n%s' % (' '.join(argv[:3]), r.returncode, out[-4000:]))
    return out


# ---------------------------------------------------------------------------------------------------------- the libraries
class Libraries:
    """the static libraries (and the few shared ones) built from the pinned sources into work/lib"""
    def __init__(self, work, clang):
        self.work, self.clang, self.root = work, clang, os.path.join(work, 'lib')
        self.log = os.path.join(work, 'libraries.log')
        self.licences = os.path.join(work, 'licences')
        flags = '-O2 -ffile-prefix-map=%s=.' % work + (' -mmacosx-version-min=' + MAC_MIN if MAC else ' -fPIC')
        cxx = clang + '++'
        self.env = dict(os.environ, CC=clang, CXX=cxx if os.path.exists(cxx) else 'clang++', CFLAGS=flags, CXXFLAGS=flags, MACOSX_DEPLOYMENT_TARGET=MAC_MIN)
        for v in ('CPATH', 'LIBRARY_PATH', 'LDFLAGS', 'CPPFLAGS'):
            self.env.pop(v, None)
        self.jobs = str(os.cpu_count() or 4)

    def source(self, name, url, want, dest=None, only=None):
        """the archive downloaded, checked and unpacked (only: the folders of it that are needed) -> its folder"""
        arc = os.path.join(self.work, 'downloads', '%s-%s' % (name, url.split('/')[-1]))
        os.makedirs(os.path.dirname(arc), exist_ok=True)
        if not os.path.isfile(arc) or setup.sha256_file(arc) != want:
            say('  downloading %s' % url)
            with urllib.request.urlopen(url, timeout=120) as r, open(arc + '.part', 'wb') as f:
                shutil.copyfileobj(r, f)
            os.replace(arc + '.part', arc)
        got = setup.sha256_file(arc)
        if got != want:
            sys.exit('%s: SHA-256 %s, expected %s' % (arc, got, want))
        dest = dest or os.path.join(self.work, 'src', name)
        shutil.rmtree(dest, ignore_errors=True)
        with tarfile.open(arc) as t:
            safe = {'filter': 'data'} if hasattr(tarfile, 'data_filter') else {}
            t.extractall(dest + '.x', members=(m for m in t if not only or m.name.split('/')[1:2] in only), **safe)
        tops = os.listdir(dest + '.x')
        if len(tops) != 1:
            sys.exit('%s: expected one folder in it, found %s' % (arc, tops))
        os.replace(os.path.join(dest + '.x', tops[0]), dest)
        os.rmdir(dest + '.x')
        return dest

    def pinned(self, name, table=SOURCES, only=None):
        _v, url, sha, files, _l, _u = table[name]
        d = self.source(name, url, sha, only=only)
        os.makedirs(self.licences, exist_ok=True)
        with open(os.path.join(self.licences, 'LICENSE-%s.txt' % name), 'wb') as f:
            for i, n in enumerate(files):
                with open(os.path.join(d, n), 'rb') as g:
                    f.write((b'\n\n' if i else b'') + g.read())
        return d

    def cmake(self, src, *options):
        bld = src + '.build'
        shutil.rmtree(bld, ignore_errors=True)
        args = ['cmake', '-G', 'Ninja', '-S', src, '-B', bld, '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_INSTALL_PREFIX=' + self.root, '-DCMAKE_INSTALL_LIBDIR=lib',
                '-DCMAKE_PREFIX_PATH=' + self.root, '-DCMAKE_POSITION_INDEPENDENT_CODE=ON', '-DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local', '-DBUILD_SHARED_LIBS=OFF']
        if MAC:
            args += ['-DCMAKE_OSX_DEPLOYMENT_TARGET=' + MAC_MIN, '-DCMAKE_OSX_ARCHITECTURES=arm64']
        run(args + list(options), env=self.env, log=self.log)
        run(['cmake', '--build', bld, '--parallel', self.jobs], env=self.env, log=self.log)
        run(['cmake', '--install', bld], env=self.env, log=self.log)

    def once(self, name, make):
        """made one time for these pins (work/lib/<name>.done)"""
        key = json.dumps([SOURCES.get(name) or SOURCES_MAC.get(name) or SOURCES_LINUX.get(name) or name, HEADERS, self.env['CFLAGS'], self.clang])
        mark = os.path.join(self.root, name + '.done')
        if os.path.isfile(mark) and open(mark).read() == key and (name == 'headers' or os.path.isfile(os.path.join(self.licences, 'LICENSE-%s.txt' % name))):
            say('  %-14s made earlier' % name)
            return
        t0 = time.time()
        make()
        with open(mark, 'w') as f:
            f.write(key)
        say('  %-14s %.0f s' % (name, time.time() - t0))

    def build(self):
        os.makedirs(self.root, exist_ok=True)
        for name, make in (('headers', self.headers), ('SDL3', self.sdl), ('FreeType', self.freetype), ('OpenSSL', self.openssl), ('FFmpeg', self.ffmpeg),
                           ('Opus', self.opus), ('lz4', self.lz4), ('glslang', self.glslang)) + ((('Vulkan-Loader', self.loader), ('MoltenVK', self.moltenvk)) if MAC else (('LLVM', self.llvm),)):
            self.once(name, make)

    def headers(self):
        self.cmake(self.source('Vulkan-Headers', *HEADERS[1:]), '-DVULKAN_HEADERS_ENABLE_TESTS=OFF')

    def sdl(self):
        self.cmake(self.pinned('SDL3'), '-DSDL_SHARED=OFF', '-DSDL_STATIC=ON', '-DSDL_TEST_LIBRARY=OFF', '-DSDL_TESTS=OFF', '-DSDL_EXAMPLES=OFF', '-DSDL_INSTALL=ON',
                   *([] if MAC else ['-DSDL_X11=ON', '-DSDL_WAYLAND=ON', '-DSDL_PIPEWIRE=ON', '-DSDL_PULSEAUDIO=ON', '-DSDL_ALSA=ON']))
        if not MAC:            # SDL leaves out in silence what it has no headers for
            with open(os.path.join(self.work, 'src', 'SDL3.build', 'include-config-release', 'build_config', 'SDL_build_config.h')) as f:
                have = f.read()
            for n in ('SDL_VIDEO_DRIVER_X11', 'SDL_VIDEO_DRIVER_WAYLAND', 'SDL_VIDEO_VULKAN', 'SDL_AUDIO_DRIVER_PIPEWIRE', 'SDL_AUDIO_DRIVER_PULSEAUDIO', 'SDL_AUDIO_DRIVER_ALSA',
                      'SDL_JOYSTICK_HIDAPI', 'HAVE_LIBUDEV_H'):
                if not re.search(r'(?m)^#define %s\b' % n, have):
                    sys.exit('SDL3 was built without %s: install its development package (SDL docs/README-linux.md), remove %s and run again' % (n, self.root))

    def freetype(self):
        self.cmake(self.pinned('FreeType'), *['-DFT_DISABLE_%s=TRUE' % n for n in ('ZLIB', 'BZIP2', 'PNG', 'HARFBUZZ', 'BROTLI', 'HVF')])

    def openssl(self):
        d = self.pinned('OpenSSL')
        run(['perl', 'Configure', 'darwin64-arm64-cc' if MAC else 'linux-x86_64', 'no-shared', 'no-module', 'no-tests', 'no-apps', 'no-docs', 'no-ssl3', '--prefix=' + self.root,
             '--libdir=lib', '--openssldir=/etc/ssl'] + self.env['CFLAGS'].split(), cwd=d, env={k: v for k, v in self.env.items() if k not in ('CFLAGS', 'CXXFLAGS')}, log=self.log)
        run(['make', '-j' + self.jobs, 'build_libs'], cwd=d, env=self.env, log=self.log)
        run(['make', 'install_dev'], cwd=d, env=self.env, log=self.log)

    def ffmpeg(self):
        d = self.pinned('FFmpeg')
        bld = d + '.build'
        shutil.rmtree(bld, ignore_errors=True)
        os.makedirs(bld)
        run([os.path.join(d, 'configure'), '--prefix=' + self.root, '--cc=' + self.clang, '--extra-cflags=' + self.env['CFLAGS'], '--enable-static', '--disable-shared', '--enable-pic',
             '--disable-programs', '--disable-doc', '--disable-debug', '--disable-autodetect', '--disable-network', '--disable-everything', '--disable-avdevice', '--disable-avfilter',
             '--enable-avformat', '--enable-avcodec', '--enable-swscale', '--enable-swresample', '--enable-pthreads', '--enable-demuxer=matroska', '--enable-decoder=vp9,vorbis',
             '--enable-parser=vp9,vorbis', '--enable-bsf=vp9_superframe_split'] + (['--extra-ldflags=-mmacosx-version-min=' + MAC_MIN] if MAC else []), cwd=bld, env=self.env, log=self.log)
        with open(os.path.join(bld, 'config.h')) as f:
            config = f.read()
        if '#define CONFIG_GPL 0' not in config or '#define CONFIG_NONFREE 0' not in config:
            sys.exit('FFmpeg was not configured under the LGPL alone')
        run(['make', '-j' + self.jobs], cwd=bld, env=self.env, log=self.log)
        run(['make', 'install'], cwd=bld, env=self.env, log=self.log)

    def opus(self):
        self.cmake(self.pinned('Opus'), '-DOPUS_BUILD_SHARED_LIBRARY=ON', '-DBUILD_SHARED_LIBS=ON', '-DCMAKE_INSTALL_NAME_DIR=@rpath')

    def lz4(self):
        """its one file of the block format, as a shared library for tools/arena_cli/own_lz4: no player needs a system's or PyPI's"""
        d, name = os.path.join(self.pinned('lz4'), 'lib'), 'liblz4' + ('.dylib' if MAC else '.so')
        how = ['-dynamiclib', '-arch', 'arm64', '-Wl,-install_name,@rpath/' + name] if MAC else ['-shared', '-Wl,-soname,' + name, '-Wl,-s']
        run([self.clang] + self.env['CFLAGS'].split() + how + ['lz4.c', '-o', os.path.join(self.root, 'lib', name)], cwd=d, env=self.env, log=self.log)

    def glslang(self):
        d = self.pinned('glslang')
        shutil.move(self.pinned('SPIRV-Tools'), os.path.join(d, 'External', 'spirv-tools'))
        self.source(*GLSLANG[2], dest=os.path.join(d, 'External', 'spirv-tools', 'external', 'spirv-headers'))
        self.cmake(d, '-DENABLE_OPT=ON', '-DGLSLANG_TESTS=OFF', '-DENABLE_GLSLANG_BINARIES=OFF', '-DSPIRV_SKIP_TESTS=ON', '-DSPIRV_SKIP_EXECUTABLES=ON', '-DSPIRV_WERROR=OFF',
                   '-DGLSLANG_ENABLE_INSTALL=ON')

    def llvm(self):
        """opt and llc alone (minutes to half an hour; once), with nothing of the system but glibc"""
        d = self.pinned('LLVM', SOURCES_LINUX, only=(['llvm'], ['cmake'], ['third-party'], ['libc']))
        bld = d + '.build'
        shutil.rmtree(bld, ignore_errors=True)
        off = ['-DLLVM_%s=OFF' % n for n in ('INCLUDE_TESTS', 'INCLUDE_BENCHMARKS', 'INCLUDE_EXAMPLES', 'INCLUDE_DOCS', 'INCLUDE_UTILS', 'ENABLE_ZLIB', 'ENABLE_ZSTD', 'ENABLE_LIBXML2',
                                             'ENABLE_LIBEDIT', 'ENABLE_LIBPFM', 'ENABLE_CURL', 'ENABLE_HTTPLIB', 'ENABLE_ASSERTIONS', 'ENABLE_PLUGINS', 'ENABLE_BINDINGS')]
        run(['cmake', '-G', 'Ninja', '-S', os.path.join(d, 'llvm'), '-B', bld, '-DCMAKE_BUILD_TYPE=Release', '-DLLVM_TARGETS_TO_BUILD=X86', '-DLLVM_STATIC_LINK_CXX_STDLIB=ON',
             '-DCMAKE_EXE_LINKER_FLAGS=-static-libstdc++ -static-libgcc'] + off, env=self.env, log=self.log)
        run(['cmake', '--build', bld, '--parallel', self.jobs, '--target', *LLVM_TOOLS], env=self.env, log=self.log)
        for n in LLVM_TOOLS:
            dst = os.path.join(self.root, 'lib', n)
            shutil.copyfile(os.path.join(bld, 'bin', n), dst)
            os.chmod(dst, 0o755)
            run(['strip', dst])
            if 'LLVM version ' + SOURCES_LINUX['LLVM'][0] not in run([dst, '--version']):
                sys.exit('%s does not say the LLVM it was made from' % n)
        shutil.rmtree(bld)                                  # (gigabytes; the two programs are kept)

    def loader(self):
        self.cmake(self.pinned('Vulkan-Loader', SOURCES_MAC), '-DVULKAN_HEADERS_INSTALL_DIR=' + self.root, '-DBUILD_TESTS=OFF', '-DUPDATE_DEPS=OFF', '-DSYSCONFDIR=/etc',
                   '-DCMAKE_INSTALL_NAME_DIR=@rpath')

    def moltenvk(self):
        d = os.path.join(self.pinned('MoltenVK', SOURCES_MAC), 'MoltenVK', 'dynamic', 'dylib', 'macOS')
        run(['lipo', os.path.join(d, 'libMoltenVK.dylib'), '-thin', 'arm64', '-output', os.path.join(self.root, 'lib', 'libMoltenVK.dylib')], log=self.log)
        with open(os.path.join(d, ICD)) as f:
            icd = json.load(f)
        icd['ICD']['library_path'] = './libMoltenVK.dylib'
        with open(os.path.join(self.root, 'lib', ICD), 'w') as f:
            json.dump(icd, f, indent=1)


# ---------------------------------------------------------------------------------------------------------------- the exe
def link_shim(cx, root):
    """ssbu_glslang: everything of glslang in it, nothing of it shown outside but the functions the exe asks for"""
    libs = [os.path.join(root, 'lib', 'lib%s.a' % n) for n in ('glslang', 'glslang-default-resource-limits', 'SPIRV', 'MachineIndependent', 'GenericCodeGen', 'OSDependent',
                                                               'SPIRV-Tools-opt', 'SPIRV-Tools')]
    libs = [p for p in libs if os.path.isfile(p)]             # (glslang 16 has the inner ones in libglslang.a)
    name = 'ssbu_glslang' + ('.dylib' if MAC else '.so')
    how = (['-dynamiclib', '-mmacosx-version-min=' + MAC_MIN, '-Wl,-install_name,@rpath/' + name, '-Wl,-S,-x', '-Wl,-load_hidden,' + libs[0]] + ['-Wl,-load_hidden,' + p for p in libs[1:]] + ['-lc++']
           if MAC else ['-shared', '-Wl,-soname,' + name, '-Wl,--exclude-libs,ALL', '-Wl,--start-group'] + libs + ['-Wl,--end-group', '-Wl,-Bstatic', '-lstdc++', '-Wl,-Bdynamic', '-static-libgcc', '-lm',
                                                                                                                   '-lpthread', '-Wl,-s'])
    cx.run('link', [cx.tools['clang'], '-O2', '-fPIC', '-ffile-prefix-map=%s=.' % cx.work, '-I' + os.path.join(root, 'include'), 'vk_glslang_shim.c', '-o', name] + how)
    return name


def build_exe(work, libs, a):
    """the sources staged as setup.py does, and the exe alone (build.py host) -> the context"""
    args = argparse.Namespace(target='macos' if MAC else 'linux', build=os.path.join(work, 'exe'), logs=None, jobs=None, nocrt=False, runtime=None, llvm=a.llvm, llvm19=None, imgui=a.imgui, tools_only=True)
    shutil.rmtree(args.build, ignore_errors=True)
    cx = setup.Ctx(args)
    os.makedirs(cx.work)
    setup.step_stage(cx)
    imgui = libs.source('imgui', *IMGUI[1:]) if not a.imgui else os.path.abspath(a.imgui)
    shutil.copyfile(os.path.join(imgui, 'LICENSE.txt'), os.path.join(libs.licences, 'LICENSE-imgui.txt'))
    suyu = a.suyu or os.environ.get('SUYU_ROOT') or os.path.join(REPO, 'deps', 'suyu')
    if not os.path.isfile(os.path.join(suyu, 'src', 'core', 'hle', 'service', 'mii', 'types', 'raw_data.cpp')):
        sys.exit('deps/suyu is not there (scripts/linux/install_deps.sh --no-system or scripts/macos/install_mac.sh fetches it), or name it with --suyu')
    cx.tools.update(clang=libs.clang, vulkan=libs.root, imgui=imgui, suyu=suyu)
    pc = os.path.join(libs.root, 'lib', 'pkgconfig')
    os.environ['PKG_CONFIG_LIBDIR'] = pc                    # only the libraries made here: nothing of this computer is found
    os.environ.pop('PKG_CONFIG_PATH', None)
    setup.host_headers(cx)
    with open(os.path.join(REPO, 'tools', 'lifter', 'sdklift_roots.txt'), encoding='utf-8', errors='replace') as f:
        header = setup.install_header(f.read())
    with open(os.path.join(cx.work, 'sdklift_install.h'), 'w', newline='\n') as f:
        f.write(header)
    for name, var in (('fake_whitelist.h', 'audit_whitelist'), ('fake_openlist.h', 'audit_openlist')):
        with open(os.path.join(cx.work, name), 'w', newline='\n') as f:
            f.write(setup.STUB_LIST % var)
    for n in ('sdkdata.c', 'nro_registry.c', 'sdklift_gen.c', 'eh_tests.h', 'imports_all.txt'):
        if os.path.exists(os.path.join(cx.work, n)):
            sys.exit('%s is in the staged sources: it is made from a game and must not be (remove it)' % n)
    say('building %s ...' % EXE)
    env = {k: v for k, v in setup.build_env(cx).items() if k != 'RECOMP_NRO_SUFFIX'}
    out = cx.run('link', [sys.executable, 'build.py', 'host'], env=dict(env, RECOMP_EXE=EXE, RECOMP_PACKAGE='1'))
    say('  ' + next((l for l in out.splitlines() if l.startswith('linked ')), 'built'))
    for l in out.splitlines():
        if l.startswith('game code:'):
            say('  ' + l)
    link_shim(cx, libs.root)
    return cx


# -------------------------------------------------------------------------------------------------------------- the checks
def elf(path):
    """an ELF file's (needed libraries, soname, run path, newest GLIBC_x.y it asks for), without binutils"""
    import struct
    with open(path, 'rb') as f:
        d = f.read()
    if d[:5] != b'\x7fELF\x02':
        raise ValueError('not a 64-bit ELF file')
    shoff, = struct.unpack_from('<Q', d, 0x28)
    size, n = struct.unpack_from('<2H', d, 0x3a)
    heads = [struct.unpack_from('<2I4Q2I2Q', d, shoff + i * size) for i in range(n)]
    text = lambda off: d[off:d.index(b'\0', off)].decode('ascii', 'replace')      # noqa: E731
    needed, soname, rpath, glibc = [], None, None, (0, 0)
    for _name, kind, _fl, _ad, off, length, link, _info, _al, _en in heads:
        if kind == 6:                                       # SHT_DYNAMIC
            strings = heads[link][4]
            for at in range(off, off + length, 16):
                tag, val = struct.unpack_from('<2Q', d, at)
                if tag == 0:
                    break
                if tag == 1:
                    needed.append(text(strings + val))
                elif tag == 14:
                    soname = text(strings + val)
                elif tag in (15, 29):
                    rpath = text(strings + val)
        elif kind == 0x6ffffffe:                            # SHT_GNU_verneed
            strings, at = heads[link][4], off
            while True:
                _v, cnt, _file, aux, nxt = struct.unpack_from('<2H3I', d, at)
                b = at + aux
                for _ in range(cnt):
                    _h, _f, _o, name, more = struct.unpack_from('<I2H2I', d, b)
                    m = re.match(r'GLIBC_(\d+)\.(\d+)', text(strings + name))
                    if m:
                        glibc = max(glibc, (int(m[1]), int(m[2])))
                    b += more
                if not nxt:
                    break
                at += nxt
    return needed, soname, rpath, glibc


def macho(path):
    """a thin arm64 Mach-O file's (needed libraries, its own name, run paths, oldest macOS), without otool"""
    import struct
    with open(path, 'rb') as f:
        d = f.read()
    if struct.unpack_from('<2I', d, 0) != (0xfeedfacf, 0x100000c):
        raise ValueError('not an arm64 Mach-O file')
    at, needed, name, rpaths, oldest = 32, [], None, [], (0, 0)
    for _ in range(struct.unpack_from('<I', d, 16)[0]):
        cmd, size = struct.unpack_from('<2I', d, at)
        def text():
            s = at + struct.unpack_from('<I', d, at + 8)[0]
            return d[s:at + size].split(b'\0')[0].decode()
        if cmd in (0xc, 0x80000018, 0x8000001f, 0x20):      # LOAD, WEAK, REEXPORT, LAZY
            needed.append(text())
        elif cmd == 0xd:
            name = text()
        elif cmd == 0x8000001c:
            rpaths.append(text())
        elif cmd in (0x24, 0x32):                            # VERSION_MIN_MACOSX, BUILD_VERSION
            v, = struct.unpack_from('<I', d, at + (8 if cmd == 0x24 else 12))
            oldest = (v >> 16, v >> 8 & 255)
        at += size
    return needed, name, rpaths, oldest


HOME = re.compile(rb'(?:/Users/(?!Shared\b)|/home/|/var/home/|[A-Za-z]:\\Users\\)[A-Za-z0-9._-]+|/opt/homebrew|/usr/local/(?:lib|opt|Cellar)')


def audit(folder, target, mine=()):
    """what is wrong with a package's folder ([] = nothing). mine: words that must not be in it (this user's name, the home folder)"""
    bad, names = [], set(os.listdir(folder))
    game = 'ssbu_game_eh_o1' + ('.dylib' if target == 'macos' else '.so')
    for n in sorted(NAMES[target] - names):
        bad.append('%s is missing' % n)
    for n in sorted(names - NAMES[target]):
        if not TEXTS.match(n):
            bad.append('%s: nobody named this file' % n)
    for n in sorted(names):
        with open(os.path.join(folder, n), 'rb') as f:
            d = f.read()
        own = {b'/opt/homebrew', b'/usr/local/lib'} if n == EXE else set()      # (plat_posix.c and display.c look there after the package's own)
        for m in sorted({x.group(0) for x in HOME.finditer(d)} - own):
            bad.append('%s holds the path %s' % (n, m.decode()))
        for w in mine:
            if len(w) > 3 and re.search(rb'(?<![A-Za-z0-9])' + re.escape(w.encode()) + rb'(?![A-Za-z0-9])', d, re.I):
                bad.append('%s holds a word of this computer (%s)' % (n, 'the user name or the home folder'))
        if n not in NAMES[target] or n == ICD or n in LISTS[target]:
            continue
        try:
            needed, _own, where, version = (macho if target == 'macos' else elf)(os.path.join(folder, n))
        except (ValueError, IndexError) as e:
            bad.append('%s: %s' % (n, e))
            continue
        for lib in needed:
            base = lib.split('/')[-1]
            if not SYSTEM[target].match(lib) and not (base == game and n == EXE) and not (lib.startswith('@rpath/') and base in names):
                bad.append('%s needs %s, which a clean system does not have' % (n, lib))
        if n == EXE:
            if game not in [x.split('/')[-1] for x in needed]:
                bad.append('%s does not ask for %s' % (n, game))
            if (where or '') not in ('$ORIGIN', ['@executable_path']):
                bad.append('%s looks for its libraries in %s' % (n, where))
        most = GLIBC_MAX if target == 'linux' else tuple(int(x) for x in MAC_MIN.split('.'))
        if version > most:
            bad.append('%s needs %s %d.%d, newer than %d.%d' % ((n, 'glibc' if target == 'linux' else 'macOS') + version + most))
    if make_release.SKIP in names:
        bad += make_release.audit_skip(os.path.join(folder, make_release.SKIP))
    if make_release.SEED in names and target == 'linux':
        bad += make_release.audit_seed(os.path.join(folder, make_release.SEED))[0]
    if MAC_SEED in names and target == 'macos':
        bad += seed_mac.check(os.path.join(folder, MAC_SEED))
    missing = [n for n in third_party(target) if 'LICENSE-%s.txt' % n not in names]
    if missing:
        bad.append('no licence text of %s' % ', '.join(missing))
    return bad


def third_party(target):
    return dict(SOURCES, **(SOURCES_MAC if target == 'macos' else SOURCES_LINUX), imgui=(*IMGUI, [], 'MIT', 'the settings menu'))


def third_party_text(target):
    out = ['What is in this package besides SSBU Arena\'s own program (GPL-3.0-or-later, LICENSE-ssbu-arena.txt; its source is the commit in',
           'manifest.json). Each was built unchanged from the source named here by scripts/make_release_posix.py of that commit, which is also',
           'how to build this package again with another version of one of them (the LGPL asks for that: FFmpeg).', '']
    for n, (version, url, sha, _f, licence, use) in third_party(target).items():
        out += ['%s %s: %s' % (n, version, use), '    licence: %s (LICENSE-%s.txt)' % (licence, n), '    source:  %s' % url, '    SHA-256: %s' % sha, '']
    return '\n'.join(out)


def audit_zip(path):
    import tempfile
    with tempfile.TemporaryDirectory() as d, zipfile.ZipFile(path) as z:
        if any('/' in n or '\\' in n or n.startswith('.') for n in z.namelist()):
            return ['a file in a folder']
        z.extractall(d)
        with open(os.path.join(d, 'manifest.json')) as f:
            m = json.load(f)
        wrong = ['%s is not what manifest.json says' % n for n, i in m['files'].items() if setup.sha256_file(os.path.join(d, n)) != i['sha256']]
        return wrong + audit(d, m['target'])


# ------------------------------------------------------------------------------------------------------------- the package
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', default=os.path.join(REPO, 'dist'))
    ap.add_argument('--work', default='/tmp/arena-runtime', help='scratch folder, kept for the next time (default /tmp/arena-runtime; not in a home folder)')
    ap.add_argument('--llvm', help='folder with bin/clang (default: the PATH\'s; macOS: Apple\'s)')
    ap.add_argument('--suyu'), ap.add_argument('--imgui')
    ap.add_argument('--allow-dirty', action='store_true', help='a tree with uncommitted changes (testing only)')
    ap.add_argument('--audit', metavar='ZIP', help='only check this package')
    a = ap.parse_args()
    if a.audit:
        bad = audit_zip(a.audit)
        say('\n'.join('AUDIT: ' + b for b in bad) or 'audit: nothing wrong')
        return 1 if bad else 0
    if not (MAC or sys.platform.startswith('linux')):
        sys.exit('run it on the system the package is for: macOS or Linux (Windows: make_release.py)')
    t0, work, target = time.time(), os.path.abspath(a.work), 'macos' if MAC else 'linux'
    home = os.path.expanduser('~')
    if HOME.search((os.path.realpath(work) + '/x').encode()) or (len(home) > 1 and os.path.realpath(work).startswith(os.path.realpath(home) + '/')):
        sys.exit('--work %s is in a home folder: its path would be in the package' % work)
    if ' ' in work:
        sys.exit('--work: a folder without spaces (FFmpeg\'s configure)')
    commit, dirty = make_release.git('rev-parse', 'HEAD'), bool(make_release.git('status', '--porcelain', '--untracked-files=no'))
    if dirty and not a.allow_dirty:
        sys.exit('the tree has uncommitted changes: a release is built from a commit (--allow-dirty to test)')
    missing = [n for n in ['cmake', 'ninja', 'make', 'pkg-config', 'perl'] + ([] if MAC else ['nasm']) if not shutil.which(n)]
    if missing:
        sys.exit('not found: %s' % ', '.join(missing))
    clang = os.path.join(a.llvm, 'bin', 'clang') if a.llvm else '/usr/bin/clang' if MAC else shutil.which('clang')
    if not clang or not os.path.exists(clang):
        sys.exit('clang not found (--llvm)')
    os.makedirs(work, exist_ok=True)
    say('libraries, in %s:' % work)
    libs = Libraries(work, clang)
    libs.build()
    cx = build_exe(work, libs, a)

    pkg = os.path.join(work, 'package')
    shutil.rmtree(pkg, ignore_errors=True)
    os.makedirs(pkg)
    for n in sorted(NAMES[target] - LISTS[target]):
        src = os.path.join(cx.work, n)
        shutil.copyfile(src if os.path.isfile(src) else os.path.join(libs.root, 'lib', n), os.path.join(pkg, n))      # (libopus.so.0 is a link: its content)
        os.chmod(os.path.join(pkg, n), 0o755 if n == EXE or n in LLVM_TOOLS else 0o644)
        if n.endswith('.dylib') and n != 'ssbu_glslang.dylib':
            run(['strip', '-x', os.path.join(pkg, n)])
            run(['codesign', '-s', '-', '-f', os.path.join(pkg, n)])
        elif n.startswith('libopus.so'):
            run(['strip', '--strip-unneeded', os.path.join(pkg, n)])
    for n in sorted(LISTS[target]):
        shutil.copyfile(os.path.join(REPO, 'tools', 'vk', n), os.path.join(pkg, n))
    for n in os.listdir(libs.licences):
        shutil.copyfile(os.path.join(libs.licences, n), os.path.join(pkg, n))
    shutil.copyfile(os.path.join(REPO, 'LICENSE'), os.path.join(pkg, 'LICENSE-ssbu-arena.txt'))
    with open(os.path.join(pkg, 'THIRD-PARTY.txt'), 'w') as f:
        f.write(third_party_text(target))
    with open(os.path.join(pkg, 'README.txt'), 'w') as f:
        f.write('Prebuilt runtime of SSBU Arena for %s (our own code and the libraries of THIRD-PARTY.txt; nothing of the game is in it).\n'
                'scripts/setup.py --target %s --runtime <this folder or zip> uses it, and makes the game library from your own game.\n'
                'manifest.json lists the files and their SHA-256.\n' % ('macOS' if MAC else 'Linux', target))
    manifest = {
        'format': 1, 'name': 'ssbu-arena runtime', 'target': target, 'source_commit': commit, 'source_dirty': dirty, 'tree_digest': setup.tree_digest(), 'tree_files': setup.tree_files(),
        'game_data_version': setup.game_data_version(), 'game_dll': setup.game_lib(cx), 'game_builds': sorted(setup.GAME_BUILDS.values()), 'built': time.strftime('%Y-%m-%d %H:%M'),
        'toolchain': {'clang': subprocess.run([clang, '--version'], capture_output=True, text=True).stdout.splitlines()[0]}, 'settings_menu': True,
        'llvm': None if MAC else SOURCES_LINUX['LLVM'][0],
        'files': {n: {'sha256': setup.sha256_file(os.path.join(pkg, n)), 'size': os.path.getsize(os.path.join(pkg, n))} for n in sorted(os.listdir(pkg))}}
    with open(os.path.join(pkg, 'manifest.json'), 'w') as f:
        json.dump(manifest, f, indent=1)

    bad = audit(pkg, target, mine=(getpass.getuser(), home))
    if bad:
        for b in bad:
            say('AUDIT: ' + b)
        sys.exit('the package failed the checks: nothing written to %s' % a.out)
    say('audit: %d files, nothing of this computer, nothing a clean system lacks' % len(os.listdir(pkg)))
    os.makedirs(a.out, exist_ok=True)
    path = os.path.join(a.out, 'ssbu-runtime-%s-%s.zip' % (target, commit[:10] or 'local'))
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
        for n in sorted(os.listdir(pkg)):
            z.write(os.path.join(pkg, n), n)
    for n in sorted(os.listdir(pkg), key=lambda n: -os.path.getsize(os.path.join(pkg, n)))[:8]:
        say('  %-24s %6.1f MB' % (n, os.path.getsize(os.path.join(pkg, n)) / 1e6))
    say('package: %s  (%.1f MB, %.0f s)\nsha256:  %s' % (path, os.path.getsize(path) / 1e6, time.time() - t0, setup.sha256_file(path)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
