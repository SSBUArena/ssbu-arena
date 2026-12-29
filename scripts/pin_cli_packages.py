#!/usr/bin/env python3
"""Writes tools/arena_cli/requirements.txt: the Python packages SSBU Arena's setup installs on macOS and Linux (ready.py), each at one
version with the SHA-256 of every wheel a player can get (Python 3.10 to 3.15, Apple Silicon and x86-64 Linux with glibc).
python scripts/pin_cli_packages.py   (run by us when a version changes; the hashes come from pypi.org)"""
import json
import os
import re
import urllib.request

# (package, version, for which Python); lz4 is not here: it has no wheel for 3.15, so the download brings its own (own_lz4)
PINS = [('numpy', '2.2.6', 'python_version < "3.12"'), ('numpy', '2.6.0', 'python_version >= "3.12"'),
        ('zstandard', '0.25.0', 'python_version < "3.11"'), ('zstandard', '0.26.0', 'python_version >= "3.11"'),
        ('Pillow', '11.3.0', 'python_version < "3.11"'), ('Pillow', '13.0.0', 'python_version >= "3.11"'), ('pycryptodome', '3.23.0', '')]
WHEEL = re.compile(r'-(cp310-cp310|cp311-cp311|cp312-cp312|cp313-cp313|cp314-cp314|cp315-cp315|cp3\d-abi3)-(macosx_\d+_\d+_(arm64|universal2)|.*manylinux.*_x86_64)\.whl$')


def main():
    out = ['# What SSBU Arena\'s setup installs on macOS and Linux (tools/arena_cli/ready.py), only the ones that are missing, into its own folder.',
           '# Made by scripts/pin_cli_packages.py: do not edit by hand.']
    for name, version, when in PINS:
        with urllib.request.urlopen('https://pypi.org/pypi/%s/%s/json' % (name, version), timeout=60) as r:
            urls = json.load(r)['urls']
        want = sorted((u['filename'], u['digests']['sha256']) for u in urls if WHEEL.search(u['filename']))
        if not any('macosx' in f for f, _h in want) or not any('manylinux' in f for f, _h in want):
            raise SystemExit('%s %s: no wheel for one of the systems' % (name, version))
        out.append('%s==%s%s \\' % (name, version, ' ; ' + when if when else ''))
        out += ['    --hash=sha256:%s%s' % (h, ' \\' if i < len(want) - 1 else '') for i, (_f, h) in enumerate(want)]
        print('%-12s %-7s %-26s %2d wheels: %s' % (name, version, when, len(want), ' '.join(sorted({WHEEL.search(f)[1].split('-')[0] for f, _h in want}))))
    path = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'tools', 'arena_cli', 'requirements.txt')
    with open(path, 'w', newline='\n') as f:
        f.write('\n'.join(out) + '\n')


if __name__ == '__main__':
    main()
