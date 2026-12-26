"""For the tests of single runtime functions without the game: takes a function (or a line) out of the runtime's own source by its first
words, so that a test always compiles what the game is built from, and compiles + runs a small Windows program around it."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CLANG = os.environ.get('RECOMP_CLANG') or r'C:\llvm-9.0.0\bin\clang.exe'
HAVE = os.name == 'nt' and os.path.exists(CLANG)


def source(name):
    return (ROOT / 'runtime' / name).read_text(encoding='utf-8', errors='replace').split('\n')


def cut(name, start):
    """The function that begins with `start`: one line, or up to the first line that begins with its closing brace. (Not a declaration.)"""
    ls = source(name)
    hit = [i for i, l in enumerate(ls) if l.startswith(start) and '{' in l]
    if len(hit) != 1:
        raise AssertionError(f'{name}: {len(hit)} functions begin with {start!r}')
    i = j = hit[0]
    if ls[i].count('{') != ls[i].count('}'):
        j = next(k for k in range(i + 1, len(ls)) if ls[k].startswith('}'))
    return '\n'.join(ls[i:j + 1]) + '\n'


def region(name, start, end):
    """The lines from the one that begins with `start` up to (not with) the next one that begins with `end`."""
    ls = source(name)
    i = [k for k, l in enumerate(ls) if l.startswith(start)]
    if len(i) != 1:
        raise AssertionError(f'{name}: {len(i)} lines begin with {start!r}')
    j = next(k for k in range(i[0] + 1, len(ls)) if ls[k].startswith(end))
    return '\n'.join(ls[i[0]:j]) + '\n'


def run(code, *args, env=None, flags=('-O1',)):
    """Compiles `code` as the exe's sources are (static C library) and runs it once for each tuple of args; returns the outputs."""
    out = []
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
        c, exe = os.path.join(d, 't.c'), os.path.join(d, 't.exe')
        Path(c).write_text(code, encoding='utf-8')
        r = subprocess.run([CLANG, *flags, '-w', '-fno-strict-aliasing', '-I', str(ROOT / 'runtime'), c, '-o', exe], capture_output=True, text=True, errors='replace')
        if r.returncode:
            raise AssertionError(r.stdout + r.stderr)
        for a, e in args or [((), {})]:
            r = subprocess.run([exe, *map(str, a)], capture_output=True, text=True, timeout=60, env={**os.environ, **(env or {}), **e})
            if r.returncode:
                raise AssertionError(f'exit {r.returncode}: {r.stdout}{r.stderr}')
            out.append(r.stdout.strip())
    return out
