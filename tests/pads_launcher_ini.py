# SPDX-License-Identifier: GPL-3.0-or-later
"""The GameCube pads against a controllers.ini the launcher really wrote (runtime/nnpad_sdl.c kind_cfg / launcher_line).

    python tests/pads_launcher_ini.py LAUNCHER.exe OUTDIR [GAME.exe]

A made-up install in a temporary folder gets the game's own default controllers.ini and the launcher given, which saves its settings
there (--settings-set, no window, the same Core.Save as the window and PLAY): OUTDIR/default.ini, nothing chosen on the Controls page;
OUTDIR/changed.ini, ZR = left trigger and L = right shoulder chosen. With GAME.exe: the pad self-test (made-up SDL pads, no game) with
these files. The launcher is built by: dotnet build tools/launcher/arena -c Release"""
import ast, json, os, re, shutil, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KINDS = ('xbox', 'playstation', 'switch', 'generic')


def default_ini():
    """g_default_ini of runtime/nnpad_sdl.c, what the game writes when there is no file"""
    s = open(os.path.join(ROOT, 'runtime', 'nnpad_sdl.c'), encoding='utf-8').read()
    body = re.search(r'g_default_ini\s*=(.*?);\n', s, re.S).group(1)
    return ''.join(ast.literal_eval(x) for x in re.findall(r'"(?:[^"\\]|\\.)*"', body)).encode()


def save(exe, ini, what):
    env = {**os.environ, 'SSBU_ARENA_UPDATE': 'off', 'SSBU_ARENA_AUTO_REPORT': '0', 'SSBU_ARENA_EXIT_REPORT': '0', 'SSBU_INSTALL_PATH_FILE': '0'}
    r = subprocess.run([exe, '--settings-set'], input=json.dumps(what), env=env, capture_output=True, text=True, timeout=60)
    assert r.returncode == 0 and '"ok":true' in r.stdout.replace(' ', ''), (r.returncode, r.stdout, r.stderr)
    return open(ini, 'rb').read()


def section(text, name):
    m = re.search(r'(?ms)^\[type %s\]\s*$(.*?)(?=^\[|\Z)' % name, text)
    return dict(re.findall(r'(?m)^map\.(\w+)\s*=\s*(\S+)', m.group(1))) if m else {}


def make(launcher, out):
    os.makedirs(out, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='arena_pads_') as t:
        exe, ini = os.path.join(t, 'SSBU Arena.exe'), os.path.join(t, 'build', 'config', 'controllers.ini')
        for f, b in (('scripts/setup.py', b''), ('build/work/ssbu_native.exe', b'SSBU_ONLINE'), ('build/config/controllers.ini', default_ini())):
            os.makedirs(os.path.dirname(os.path.join(t, f)), exist_ok=True)
            open(os.path.join(t, f), 'wb').write(b)
        shutil.copy2(launcher, exe)
        a = save(exe, ini, {'deadzone': 12})
        # what the Controls page chose is what the launcher reads from [type xbox] at its next start, and writes for every kind
        t0 = a.decode('ascii')
        i = t0.index('[type xbox]')
        t1 = t0[:i] + t0[i:].replace('map.zr = righttrigger', 'map.zr = lefttrigger', 1).replace('map.l = leftshoulder', 'map.l = rightshoulder', 1)
        assert t1 != t0
        open(ini, 'wb').write(t1.encode('ascii'))
        b = save(exe, ini, {'deadzone': 10})
    for name, data, zr, l in (('default.ini', a, 'righttrigger', 'leftshoulder'), ('changed.ini', b, 'lefttrigger', 'rightshoulder')):
        for k in KINDS:
            m = section(data.decode('ascii').replace('\r\n', '\n'), k)
            assert len(m) == 12 and m['zr'] == zr and m['l'] == l, (name, k, m)
        assert not re.search(rb'(?mi)^\s*\[type gamecube\]', data)
        open(os.path.join(out, name), 'wb').write(data)
        print('%s: %d bytes, 12 lines in each of %s' % (name, len(data), ', '.join(KINDS)))


if __name__ == '__main__':
    make(sys.argv[1], sys.argv[2])
    if len(sys.argv) > 3:
        g = os.path.abspath(sys.argv[3])
        r = subprocess.run([g], cwd=os.path.dirname(g), env={**os.environ, 'SSBU_PAD_SELFTEST': '1', 'SSBU_PAD_SELFTEST_INI': os.path.abspath(sys.argv[2])},
                           capture_output=True, text=True, errors='replace', timeout=300)
        print(r.stdout)
        bad = 'FAIL' in r.stdout or 'PASS' not in r.stdout
        print('RESULT:', 'NOT OK' if bad else 'ok')
        sys.exit(bad)
