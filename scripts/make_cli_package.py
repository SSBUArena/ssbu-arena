#!/usr/bin/env python3
"""What OpenSmash Ultimate's Ranked card downloads on Linux and macOS (docs_for_opensmash/ARENA.md 10): one archive per system, the
sources of one commit (tools/arena_cli in them) and SSBU Arena's program for that system in prebuilt/.

    python scripts/make_cli_package.py <out folder> macos=<ssbu-runtime-macos-….zip> linux=<ssbu-runtime-linux-….zip>
                                       [--version 0.2.95] [--commit HEAD]

The zips are scripts/make_release_posix.py's, made on each system from the same sources (checked here, file by file). A system
without one is not in the release: the card says that SSBU Arena is not there yet. macos=none: an archive of the sources alone, only for
a test on a computer that has the build tools (arena.py --tools).

Writes ssbu-arena-<system>-<commit>.tar.gz, arena-release.json and SHA256SUMS: a release of these systems alone, for a test with
OPENSMASH_ARENA_RELEASE_DIR=<out folder>. scripts/arena_release.py puts the same archives in the real release.
Only what git has in the commit and what the zip's manifest.json names: nothing else of this folder, no game content."""
import argparse
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tarfile
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SYSTEMS = ('macos', 'linux')
MUST = ('tools/arena_cli/arena.py', 'tools/arena_cli/online.py', 'tools/arena_cli/ready.py', 'tools/arena_cli/requirements.txt', 'scripts/setup.py', 'runtime/net_region.h', 'scripts/linux/install_deps.sh')
RUN = ('prebuilt/ssbu_native', 'prebuilt/opt', 'prebuilt/llc')


def git(*a):
    r = subprocess.run(['git', '-C', REPO] + list(a), capture_output=True)
    if r.returncode:
        sys.exit('git %s: %s' % (a[0], r.stderr.decode('utf-8', 'replace').strip()))
    return r.stdout


def sources(commit):
    """the commit's files: [(tarfile entry, content or None for a folder)]"""
    out = []
    with tarfile.open(fileobj=io.BytesIO(git('-c', 'core.autocrlf=false', '-c', 'core.eol=lf', 'archive', '--format=tar', commit))) as t:
        for m in t:
            if m.issym() or m.islnk() or m.name.startswith('/') or '..' in m.name.split('/'):
                sys.exit('%s: not a plain file or folder' % m.name)
            data = t.extractfile(m).read() if m.isfile() else None
            if m.name.endswith('.sh') and b'\r\n' in data:
                sys.exit('%s has Windows line ends: it would not run' % m.name)
            out.append((m, data))
    names = {m.name for m, _d in out}
    lacking = [n for n in MUST if n not in names]
    if lacking:
        sys.exit('not in the commit: ' + ', '.join(lacking))
    if 'prebuilt' in {n.split('/')[0] for n in names}:
        sys.exit('the commit has a folder prebuilt')
    return out


def program(path, system, files):
    """the runtime zip's files, checked: whole, for this system and made from these sources"""
    with zipfile.ZipFile(path) as z:
        got = {n: z.read(n) for n in z.namelist()}
    m = json.loads(got['manifest.json'])
    if m.get('target') != system:
        sys.exit('%s is for %s, not for %s' % (path, m.get('target'), system))
    if set(got) != set(m['files']) | {'manifest.json'} or any('/' in n or '\\' in n or n.startswith('.') for n in got):
        sys.exit('%s: its files are not the ones manifest.json names' % path)
    bad = [n for n, i in m['files'].items() if hashlib.sha256(got[n]).hexdigest() != i['sha256']]
    if bad:
        sys.exit('%s: not what manifest.json says: %s' % (path, ', '.join(bad)))
    here = {e.name: d for e, d in files if d is not None}
    other = [n for n, h in m['tree_files'].items() if n not in here or hashlib.sha256(here[n].replace(b'\r\n', b'\n')).hexdigest() != h]
    if other:
        sys.exit('%s was made from other sources than this commit: %d file(s) differ (%s)' % (path, len(other), ', '.join(sorted(other)[:4])))
    return got


def pack(out, commit, system, runtime, files):
    """one system's archive -> (its path, its entry in arena-release.json)"""
    path = os.path.join(out, 'ssbu-arena-%s-%s.tar.gz' % (system, commit[:10]))
    more = {'prebuilt/' + n: d for n, d in program(runtime, system, files).items()} if runtime else {}
    more['version.json'] = json.dumps({'commit': commit}).encode()                       # (inst.commit_of: there is no .git in it)
    with tarfile.open(path, 'w:gz', compresslevel=9) as z:
        for m, data in files:
            m.uid = m.gid = 0
            m.uname = m.gname = ''
            z.addfile(m, io.BytesIO(data) if data is not None else None)
        for n, data in sorted(more.items()):
            e = tarfile.TarInfo(n)
            e.size, e.mode = len(data), 0o755 if n in RUN else 0o644
            z.addfile(e, io.BytesIO(data))
    with open(path, 'rb') as f:
        return path, {'file': os.path.basename(path), 'sha256': hashlib.sha256(f.read()).hexdigest()}


def make(out, commit, runtimes):
    """runtimes: {system: the runtime zip, or None = sources alone} -> (the archives' paths, arena-release.json's entry "cli")"""
    commit = git('rev-parse', '--verify', commit + '^{commit}').decode().strip()
    os.makedirs(out, exist_ok=True)
    files, paths, cli = sources(commit), [], {}
    for system in SYSTEMS:
        if system in runtimes:
            path, cli[system] = pack(out, commit, system, runtimes[system], files)
            paths.append(path)
    return paths, cli


def systems(args):
    """['macos=a.zip', …] -> {'macos': 'a.zip'}"""
    out = {}
    for x in args:
        name, eq, path = x.partition('=')
        if name not in SYSTEMS or not eq or name in out:
            sys.exit('%s: write macos=<zip> or linux=<zip>, each once' % x)
        if path != 'none' and not os.path.isfile(path):
            sys.exit('%s: no such file' % path)
        out[name] = None if path == 'none' else path
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('out')
    ap.add_argument('systems', nargs='+', metavar='system=zip')
    ap.add_argument('--version')
    ap.add_argument('--commit', default='HEAD')
    a = ap.parse_args()
    paths, cli = make(a.out, a.commit, systems(a.systems))
    commit = git('rev-parse', a.commit + '^{commit}').decode().strip()
    version = a.version or re.search(r'<Version>\s*([0-9.]+)', git('show', commit + ':tools/launcher/arena/ArenaLauncher.csproj').decode('utf-8-sig'))[1]
    rel = os.path.join(a.out, 'arena-release.json')
    with open(rel, 'w', newline='\n') as f:
        json.dump({'version': version, 'commit': commit, 'cli': cli, 'protocol': 2, 'min_protocol': 1, 'required': False}, f, indent=1)
    with open(os.path.join(a.out, 'SHA256SUMS'), 'w', newline='\n') as f:
        for p in paths + [rel]:
            with open(p, 'rb') as g:
                f.write('%s  %s\n' % (hashlib.sha256(g.read()).hexdigest(), os.path.basename(p)))
    for p, (system, e) in zip(paths, cli.items()):
        print('%s  %.1f MB  %s  (version %s, %s)' % (p, os.path.getsize(p) / 1e6, e['sha256'], version, system))


if __name__ == '__main__':
    main()
