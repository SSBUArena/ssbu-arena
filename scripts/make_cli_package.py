#!/usr/bin/env python3
"""What OpenSmash Ultimate's Ranked card downloads on Linux and macOS (docs_for_opensmash/ARENA.md 10): the sources of one commit,
with tools/arena_cli in them, as one archive.

    python scripts/make_cli_package.py <out folder> [--version 0.2.95] [--systems macos,linux] [--commit HEAD]

Writes ssbu-arena-src-<commit>.tar.gz, arena-release.json and SHA256SUMS: a release of these systems alone, for a test with
OPENSMASH_ARENA_RELEASE_DIR=<out folder>. scripts/arena_release.py puts the same archive in the real release.
--systems: the ones this release is for. On a system that is not named the card says that SSBU Arena is not there yet.
Only what git has in the commit: nothing else of this folder, no game content."""
import argparse
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tarfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SYSTEMS = ('macos', 'linux')
MUST = ('tools/arena_cli/arena.py', 'tools/arena_cli/online.py', 'scripts/setup.py', 'runtime/net_region.h', 'scripts/linux/install_deps.sh')


def git(*a):
    r = subprocess.run(['git', '-C', REPO] + list(a), capture_output=True)
    if r.returncode:
        sys.exit('git %s: %s' % (a[0], r.stderr.decode('utf-8', 'replace').strip()))
    return r.stdout


def make(out, commit='HEAD', systems=SYSTEMS):
    """the archive in the folder out -> (its path, arena-release.json's entry "cli")"""
    commit = git('rev-parse', '--verify', commit + '^{commit}').decode().strip()
    src = git('-c', 'core.autocrlf=false', '-c', 'core.eol=lf', 'archive', '--format=tar', commit)
    path = os.path.join(out, 'ssbu-arena-src-%s.tar.gz' % commit[:10])
    os.makedirs(out, exist_ok=True)
    names, info = set(), json.dumps({'commit': commit}).encode()
    with tarfile.open(fileobj=io.BytesIO(src)) as t, tarfile.open(path, 'w:gz', compresslevel=9) as z:
        for m in t:
            data = t.extractfile(m).read() if m.isfile() else None
            if m.issym() or m.islnk() or m.name.startswith('/') or '..' in m.name.split('/'):
                sys.exit('%s: not a plain file or folder' % m.name)
            if m.name.endswith('.sh') and b'\r\n' in data:
                sys.exit('%s has Windows line ends: it would not run' % m.name)
            names.add(m.name)
            m.uid = m.gid = 0
            m.uname = m.gname = ''
            z.addfile(m, io.BytesIO(data) if data is not None else None)
        v = tarfile.TarInfo('version.json')                    # (inst.commit_of: there is no .git in it)
        v.size, v.mode = len(info), 0o644
        z.addfile(v, io.BytesIO(info))
    missing = [n for n in MUST if n not in names]
    if missing:
        sys.exit('not in the commit: ' + ', '.join(missing))
    with open(path, 'rb') as f:
        sha = hashlib.sha256(f.read()).hexdigest()
    return path, {'file': os.path.basename(path), 'sha256': sha, 'systems': list(systems)}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('out')
    ap.add_argument('--version')
    ap.add_argument('--systems', default=','.join(SYSTEMS))
    ap.add_argument('--commit', default='HEAD')
    a = ap.parse_args()
    systems = [s for s in a.systems.split(',') if s]
    if not systems or set(systems) - set(SYSTEMS):
        ap.error('--systems: ' + ','.join(SYSTEMS))
    path, cli = make(a.out, a.commit, systems)
    commit = git('rev-parse', a.commit + '^{commit}').decode().strip()
    version = a.version or re.search(r'<Version>\s*([0-9.]+)', git('show', commit + ':tools/launcher/arena/ArenaLauncher.csproj').decode('utf-8-sig'))[1]
    rel = os.path.join(a.out, 'arena-release.json')
    with open(rel, 'w', newline='\n') as f:
        json.dump({'version': version, 'commit': commit, 'cli': cli, 'protocol': 2, 'min_protocol': 1, 'required': False}, f, indent=1)
    with open(os.path.join(a.out, 'SHA256SUMS'), 'w', newline='\n') as f:
        for p in (path, rel):
            with open(p, 'rb') as g:
                f.write('%s  %s\n' % (hashlib.sha256(g.read()).hexdigest(), os.path.basename(p)))
    print('%s  %.1f MB  %s  (version %s, for %s)' % (path, os.path.getsize(path) / 1e6, cli['sha256'], version, ', '.join(systems)))


if __name__ == '__main__':
    main()
