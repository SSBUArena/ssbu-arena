#!/usr/bin/env python3
"""Make an SSBU Arena release: what the launcher (tools/launcher/arena/Updater.cs) updates players to.

    python scripts/arena_release.py <version> [--publish] [--against build\\work] [--notes "text"] [make_release.py options]

A release is one commit of this repository plus its files on GitHub Releases (tag v<version>):
    SSBU-Arena.exe          the launcher, the only thing a player downloads
    ssbu-runtime-<c>.zip    the prebuilt runtime of the commit (scripts/make_release.py: our code only, audited)
    arena-release.json      {"version", "commit", "launcher": {"file", "sha256"}, "runtime": {"file", "sha256"},
                             "protocol", "min_protocol", "required"}
                            (os-protocol-v2) protocol / min_protocol: the hand-off protocol of this launcher (OsProtocol.cs:
                            --os-status says the same); required (--required): OpenSmash Ultimate's card says the update is
                            needed, not only offered (a protocol change, or a fix the ranked server will ask for)
    ssbu-arena-macos-<c>.tar.gz, ssbu-arena-linux-<c>.tar.gz   (--cli-runtime macos=<zip> --cli-runtime linux=<zip>) the sources of
                            the release commit with that system's prebuilt program (scripts/make_cli_package.py; the zips are made
                            before, on each system, by scripts/make_release_posix.py); "cli" in arena-release.json. Without a
                            system's zip the release is not for that system
    SHA256SUMS              (os-light) "<sha256>  <file>" of the files above, the sha256sum format: what another program that
                            downloads SSBU-Arena.exe (OpenSmash Ultimate's launcher) checks it against
At every start the launcher reads arena-release.json of the latest release: a higher version replaces the launcher, another
commit runs scripts/install.py (the sources go to the release's commit, scripts/update.py follows the latest release; the
runtime comes from RUNTIME_RELEASE in scripts/install.py, SHA-256 checked; only what changed is rebuilt here).

Steps (the tree must be clean, on the commit to release):
 0. tools/port/ga_check.py: every game address the runtime names has its 13.0.5 / 13.0.2 entry (else no release).
 1. scripts/make_release.py builds and audits the runtime package of HEAD (dist\\).
 2. a release commit: scripts/install.py RUNTIME_RELEASE = (the package's URL on the release, its SHA-256) and the launcher's
    <Version> in ArenaLauncher.csproj. Neither file is part of the tree digest (setup.py STAGE_PLAN), so the package stays valid.
 3. the launcher built from that commit (dotnet build), dist\\SSBU-Arena.exe; dist\\arena-release.json.
 4. only with --publish: push to the arena remote's main, tag v<version>, `gh release create` with the four files.
Without --publish everything stays local (the release commit too): look, then run again with --publish (step 1-3 are redone).
No game content in this file.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GITHUB = 'ssbuarena/ssbu-arena'
DIST = os.path.join(REPO, 'dist')
PROJ = os.path.join(REPO, 'tools', 'launcher', 'arena')


def say(s=''):
    print(s, flush=True)


def run(argv, **kw):
    say('$ ' + ' '.join(argv))
    r = subprocess.run(argv, cwd=REPO, text=True, capture_output=True, errors='replace', **kw)
    if r.returncode:
        sys.exit('failed (exit %d):\n%s' % (r.returncode, (r.stdout + r.stderr)[-3000:]))
    return r.stdout


def git(*a):
    return run(['git'] + list(a)).strip()


def sha256(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def arena_remote():
    for line in git('remote', '-v').splitlines():
        p = line.split()
        if len(p) >= 2 and re.search(r'github\.com[:/]+%s(\.git)?$' % re.escape(GITHUB), p[1], re.I):
            return p[0]
    sys.exit('no git remote points at github.com/%s' % GITHUB)


def protocol_info(required=False, proj=None):
    """(os-protocol-v2) the hand-off protocol of the launcher in this tree, read from OsProtocol.cs (Protocol, MinProtocol), and
    whether OpenSmash must ask for the update: the keys arena-release.json adds"""
    path = os.path.join(proj or PROJ, 'OsProtocol.cs')
    with open(path, encoding='utf-8') as f:
        src = f.read()
    m = re.search(r'public const int Protocol = (\d+), MinProtocol = (\d+);', src)
    if not m:
        sys.exit('Protocol / MinProtocol not found in %s' % path)
    return {'protocol': int(m.group(1)), 'min_protocol': int(m.group(2)), 'required': bool(required)}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('version', help='x.y.z (higher than the last release: the launchers compare it)')
    ap.add_argument('--publish', action='store_true', help='push, tag and create the GitHub release')
    ap.add_argument('--notes', default='', help='release notes (players see them on the release page)')
    ap.add_argument('--cli-runtime', action='append', default=[], metavar='SYSTEM=ZIP', help='macos=<zip>, linux=<zip> (make_release_posix.py\'s, '
                    'of the same sources): the release is for that system too')
    ap.add_argument('--required', action='store_true', help='(os-protocol-v2) arena-release.json "required": true: OpenSmash '
                    'Ultimate says the update is needed before SSBU Arena plays from it (default: offered)')
    ap.add_argument('--asset', action='append', default=[], help='another file for the release (repeatable): e.g. a build tool zip '
                    'that scripts/install.py TOOLS points at on this tag (its URL and sha256 must already be in install.py)')
    a, extra = ap.parse_known_args()
    if not re.fullmatch(r'\d+\.\d+\.\d+', a.version):
        sys.exit('version must look like 0.2.0')
    tag = 'v' + a.version
    import make_cli_package
    cli = make_cli_package.systems(a.cli_runtime)
    if None in cli.values():
        sys.exit('--cli-runtime: a release needs the program (none is for tests)')
    if git('status', '--porcelain', '--untracked-files=no'):
        sys.exit('the tree has uncommitted changes: commit them first')
    if a.publish and not shutil.which('gh'):
        sys.exit('--publish needs the GitHub CLI (gh), signed in')
    if subprocess.run(['git', 'rev-parse', '-q', '--verify', 'refs/tags/' + tag], cwd=REPO, capture_output=True).returncode == 0:
        sys.exit('tag %s exists already' % tag)
    base = git('rev-parse', 'HEAD')
    for system, path in cli.items():                       # (before the long steps: made from these sources?)
        make_cli_package.program(path, system, make_cli_package.sources(base))

    # 0. every game address the runtime names has its 13.0.5 / 13.0.2 entry (issue #10: a missing one stops those games)
    chk = subprocess.run([sys.executable, os.path.join(REPO, 'tools', 'port', 'ga_check.py')], cwd=REPO, capture_output=True, text=True)
    say(chk.stdout.strip()[-3000:])
    if chk.returncode:
        sys.exit('tools/port/ga_check.py failed: a game address has no 13.0.5 / 13.0.2 entry in runtime/hostrt.c (docs/VERSIONS.md)')

    # 1. the runtime package of this commit
    out = run([sys.executable, os.path.join('scripts', 'make_release.py'), '--out', DIST] + extra)
    say(out[-1500:])
    pkg = os.path.join(DIST, 'ssbu-runtime-%s.zip' % base[:10])         # make_release.py's name for it
    if not os.path.isfile(pkg):
        sys.exit('make_release.py did not write %s' % pkg)
    pkg_name, pkg_sha = os.path.basename(pkg), sha256(pkg)
    url = 'https://github.com/%s/releases/download/%s/%s' % (GITHUB, tag, pkg_name)

    # 2. the release commit
    ip = os.path.join(REPO, 'scripts', 'install.py')
    with open(ip, encoding='utf-8') as f:
        src = f.read()
    new, n = re.subn(r'^RUNTIME_RELEASE = \([^()]*\)', 'RUNTIME_RELEASE = (%r, %r)' % (url, pkg_sha), src, count=1, flags=re.M)
    if n != 1:
        sys.exit('RUNTIME_RELEASE not found in scripts/install.py')
    with open(ip, 'w', encoding='utf-8', newline='\n') as f:
        f.write(new)
    cp = os.path.join(PROJ, 'ArenaLauncher.csproj')
    with open(cp, encoding='utf-8') as f:
        c = f.read()
    c, n = re.subn(r'<Version>[^<]*</Version>', '<Version>%s</Version>' % a.version, c)
    if n != 1:
        sys.exit('<Version> not found in ArenaLauncher.csproj')
    with open(cp, 'w', encoding='utf-8', newline='\n') as f:
        f.write(c)
    git('add', ip, cp)
    who = ['-c', 'user.name=%s' % (git('log', '-1', '--format=%an') or 'SSBU Arena'), '-c', 'user.email=%s' % git('log', '-1', '--format=%ae')]
    git(*(who + ['commit', '-q', '-m', 'Release %s: prebuilt runtime %s' % (tag, base[:10])]))
    commit = git('rev-parse', 'HEAD')

    # 3. the launcher and the release description
    run(['dotnet', 'build', PROJ, '-c', 'Release', '-v', 'q', '-nologo'])
    exe = os.path.join(DIST, 'SSBU-Arena.exe')
    shutil.copy2(os.path.join(PROJ, 'bin', 'Release', 'net48', 'SSBU Arena.exe'), exe)
    # the launcher is the only file a player downloads: .NET Framework 4.8 (in Windows 10 / 11) and nothing beside it, so it
    # may import only mscoree.dll, and its build may need no DLL of its own (one would not reach the player)
    import importlib.util
    spec = importlib.util.spec_from_file_location('make_release', os.path.join(REPO, 'scripts', 'make_release.py'))
    mr = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mr)
    bad, seen = mr.audit_imports([exe])
    say('imports of SSBU-Arena.exe: %s' % ' '.join(seen.get('SSBU-Arena.exe', [])))
    if seen.get('SSBU-Arena.exe') and [d.lower() for d in seen['SSBU-Arena.exe']] != ['mscoree.dll']:
        bad.append('SSBU-Arena.exe is not a plain .NET Framework exe (imports %s)' % seen['SSBU-Arena.exe'])
    extra = [n for n in os.listdir(os.path.join(PROJ, 'bin', 'Release', 'net48')) if n.lower().endswith('.dll')]
    if extra:
        bad.append('the launcher build needs DLLs that are not shipped: %s' % ', '.join(extra))
    if bad:
        sys.exit('the launcher failed the import audit:\n  ' + '\n  '.join(bad))
    info = {'version': a.version, 'commit': commit, 'launcher': {'file': 'SSBU-Arena.exe', 'sha256': sha256(exe)},
            'runtime': {'file': pkg_name, 'sha256': pkg_sha, 'source_commit': base}}
    info.update(protocol_info(a.required))      # (os-protocol-v2)
    files = [exe, pkg]
    if cli:
        more, info['cli'] = make_cli_package.make(DIST, commit, cli)
        files += more
    rel_json = os.path.join(DIST, 'arena-release.json')
    files.append(rel_json)
    with open(rel_json, 'w', newline='\n') as f:
        json.dump(info, f, indent=1)
    sums = os.path.join(DIST, 'SHA256SUMS')
    with open(sums, 'w', newline='\n') as f:
        for p in files:
            f.write('%s  %s\n' % (sha256(p), os.path.basename(p)))
    say('')
    say('release %s: commit %s (runtime from %s)' % (tag, commit[:10], base[:10]))
    for p in files + [sums]:
        say('  %-24s %8.1f KB  %s' % (os.path.basename(p), os.path.getsize(p) / 1024.0, sha256(p)))

    # 4. publish
    if not a.publish:
        say('\nNot published (no --publish). The release commit stays here: `git reset --hard %s` drops it.' % base[:10])
        return 0
    remote = arena_remote()
    run(['git', 'push', remote, 'HEAD:main'])
    run(['git'] + who + ['tag', '-a', tag, '-m', 'SSBU Arena ' + a.version])
    run(['git', 'push', remote, tag])
    notes = a.notes or ('SSBU Arena %s. Download **SSBU-Arena.exe** only: it installs and updates everything else.' % a.version)
    for f in a.asset:
        if not os.path.isfile(f):
            sys.exit('--asset %s: no such file' % f)
    run(['gh', 'release', 'create', tag, '--repo', GITHUB, '--title', 'SSBU Arena ' + a.version, '--notes', notes] + files + [sums] + a.asset)
    say('published: https://github.com/%s/releases/tag/%s' % (GITHUB, tag))
    return 0


if __name__ == '__main__':
    sys.exit(main())
