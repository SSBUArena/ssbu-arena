"""Test of the installer's repair of its own damaged files (fix/install-repair), without game files, a network or a build.

    python tests/install_repair_test.py

Checks: a half unpacked pip in deps\\python is put back once from its wheel and pip is asked once more; a whole pip that fails is
still a connection problem and nothing is replaced; another Python's pip is never touched; an empty, NUL-filled or cut state.json
counts as none (kept beside), a good one is read as before; save() leaves no half file; an empty manifest.json of the unpacked
runtime package has the package unpacked again; pip's pins are bootstrap.ps1's; SSBU_INSTALL_REPAIR=0: as before.
"""
import base64
import contextlib
import hashlib
import io
import json
import os
import re
import sys
import tempfile
import types
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'scripts'))
import install  # noqa: E402
import setup  # noqa: E402

fails = 0


def check(what, ok):
    global fails
    print(('ok    ' if ok else 'FAIL  ') + what)
    fails += 0 if ok else 1


def write(p, data):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'wb') as f:
        f.write(data)


def quiet(fn, *a):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        try:
            r = fn(*a)
        except (install.Stop, setup.Fail, ValueError) as e:
            r = e
    return r, out.getvalue()


# ------------------------------------------------------------------------------------------------------------------ pip
FILES = {'pip/__init__.py': b'', 'pip/__main__.py': b'main', 'pip/_vendor/rich/__init__.py': b'rich', 'pip/_vendor/requests/a.py': b'a'}
INFO = 'pip-26.2.1.dist-info/'


def wheel(path):
    rows = ['%s,sha256=%s,%d' % (n, base64.urlsafe_b64encode(hashlib.sha256(d).digest()).decode().rstrip('='), len(d)) for n, d in FILES.items()]
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with zipfile.ZipFile(path, 'w') as z:
        for n, d in FILES.items():
            z.writestr(n, d)
        z.writestr(INFO + 'RECORD', '\n'.join(rows + [INFO + 'RECORD,,']) + '\n')
    with open(path, 'rb') as f:
        return hashlib.sha256(f.read()).hexdigest()


def pip_case(tmp, hurt, answers, private=True, on='1', have_wheel=True):
    """step_packages with a pip hurt by hurt(site folder); answers: pip's exit codes -> (result, its words, pip runs, site folder, downloads)"""
    repo = tempfile.mkdtemp(dir=tmp)
    whl = os.path.join(repo, 'build', 'downloads', install.PIP_NAME)
    sha = wheel(whl)
    site_dir = os.path.join(repo, 'deps', 'python', 'Lib', 'site-packages')
    with zipfile.ZipFile(whl) as z:
        z.extractall(site_dir)
    write(os.path.join(site_dir, 'numpy', 'mine.py'), b'other')
    write(os.path.join(repo, 'deps', 'python', 'python313._pth'), b'python313.zip\r\n.\r\n#import site\r\n')
    hurt(site_dir)
    kept = os.path.join(repo, 'kept.whl')
    os.replace(whl, kept)
    if have_wheel:
        write(whl, open(kept, 'rb').read())
    runs, loads = [], []

    def stream(cmd, **kw):
        runs.append(cmd)
        return answers[len(runs) - 1], []

    def save(url, dst, timeout=120):
        loads.append(url)
        write(dst, open(kept, 'rb').read())
    was = {k: getattr(install, k) for k in ('REPO', 'DEPS', 'PIP_SHA', 'PKGS', 'stream', 'in_private_python')}
    was_save, path = install.https.save, list(sys.path)
    install.REPO, install.DEPS, install.PIP_SHA, install.PKGS = repo, os.path.join(repo, 'deps'), sha, ['no_such_package_xyz']
    install.stream, install.in_private_python, install.https.save = stream, lambda: private, save
    os.environ['SSBU_INSTALL_REPAIR'] = on
    try:
        r, said = quiet(install.step_packages, types.SimpleNamespace(a=types.SimpleNamespace(dry_run=False)))
    finally:
        for k, v in was.items():
            setattr(install, k, v)
        install.https.save, sys.path[:] = was_save, path
        os.environ.pop('SSBU_INSTALL_REPAIR')
    return r, said, len(runs), site_dir, loads


def no_rich(d):
    os.remove(os.path.join(d, 'pip', '_vendor', 'rich', '__init__.py'))


def cut(d):                            # stopped while it was unpacked: no list of files yet
    no_rich(d)
    os.remove(os.path.join(d, *(INFO + 'RECORD').split('/')))
    os.rmdir(os.path.join(d, INFO.rstrip('/')))


def zeros(d):
    write(os.path.join(d, 'pip', '__main__.py'), b'\0\0\0\0')


def whole(d):
    pass


def pip_tests(tmp):
    for name, hurt in (('a file missing', no_rich), ('half unpacked', cut), ('a file of zeros', zeros)):
        r, said, runs, d, loads = pip_case(tmp, hurt, [1, 0])
        check('pip, %s: put back and asked once more' % name, isinstance(r, tuple) and r[0] == 'done' and runs == 2 and not install.pip_damage(d) and not loads)
        check('   the other packages stay, site-packages and the script folder are on',
              os.path.isfile(os.path.join(d, 'numpy', 'mine.py')) and os.path.isfile(os.path.join(d, 'ssbu_scriptdir.pth'))
              and '\nimport site' in open(os.path.join(d, '..', '..', 'python313._pth')).read())
    r, said, runs, d, loads = pip_case(tmp, cut, [1, 0], have_wheel=False)
    check('pip, no wheel kept: downloaded once, its SHA-256 checked', isinstance(r, tuple) and len(loads) == 1 and runs == 2)
    r, said, runs, d, loads = pip_case(tmp, no_rich, [1, 1])
    check('pip fails after the repair too: one repair only, then the stop', isinstance(r, install.Stop) and runs == 2 and 'internet' in r.hint)
    r, said, runs, d, loads = pip_case(tmp, whole, [1])
    check('a whole pip that fails: the connection, as before', isinstance(r, install.Stop) and runs == 1 and 'internet' in r.hint and 'damaged' not in said)
    r, said, runs, d, loads = pip_case(tmp, no_rich, [1], private=False)
    check("another Python's pip: not touched", isinstance(r, install.Stop) and runs == 1 and install.pip_damage(d))
    r, said, runs, d, loads = pip_case(tmp, no_rich, [1], on='0')
    check('SSBU_INSTALL_REPAIR=0: as before', isinstance(r, install.Stop) and runs == 1 and install.pip_damage(d))
    with open(os.path.join(HERE, '..', 'scripts', 'bootstrap.ps1'), encoding='utf-8') as f:
        ps = f.read()
    pins = [re.search(r"(?m)^\$%s = '([^']+)'" % k, ps).group(1) for k in ('pipName', 'pipUrl', 'pipSha')]
    check("the pins are bootstrap.ps1's", pins == [install.PIP_NAME, install.PIP_URL, install.PIP_SHA] and install.SCRIPT_DIR_PTH in ps)


# ----------------------------------------------------------------------------------------------------- state.json, manifest.json
def state_tests(tmp):
    p = os.path.join(tmp, 'st', 'state.json')
    good = {'done': {'deps': 1}, 'game_version': '13.0.5'}
    for name, data in (('empty', b''), ('zeros', b'\0' * 300), ('cut', json.dumps(good).encode()[:20]), ('a list', b'[]'), ('not text', b'\x81\xff')):
        write(p, data)
        r, said = quiet(setup.read_state, p)
        check('state.json, %s: none, kept beside' % name, r == {} and not os.path.exists(p) and open(p + '.damaged', 'rb').read() == data and 'damaged' in said)
    check('no state.json: none, nothing said', quiet(setup.read_state, p) == ({}, ''))
    cx = types.SimpleNamespace(build=os.path.dirname(p), state_file=p, state=good)
    setup.Ctx.save(cx)
    check('save, then read: the same, no .tmp left', quiet(setup.read_state, p) == (good, '') and not os.path.exists(p + '.tmp'))
    if os.name == 'nt':
        cx.state = dict(good, mode='package')
        with open(p):                        # (Windows does not replace a file another program has open)
            setup.Ctx.save(cx)
        check('save while another program reads it: written all the same', setup.read_state(p) == cx.state)
    write(p, b'')
    os.environ['SSBU_INSTALL_REPAIR'] = '0'
    r, said = quiet(setup.read_state, p)
    os.environ.pop('SSBU_INSTALL_REPAIR')
    check('SSBU_INSTALL_REPAIR=0: the error, as before', isinstance(r, ValueError) and os.path.exists(p))


def manifest_tests(tmp):
    build, z = os.path.join(tmp, 'b'), os.path.join(tmp, 'ssbu-runtime-x.zip')
    with zipfile.ZipFile(z, 'w') as f:
        f.writestr('manifest.json', json.dumps({'files': {}, 'target': 'none'}))     # (refused after it was read: enough here)
    cx = types.SimpleNamespace(build=build, linux=False, mac=False, posix=False)
    mf = os.path.join(build, 'runtime', 'manifest.json')
    r0 = str(quiet(setup.load_runtime, cx, z)[0])
    good = open(mf, 'rb').read()
    for name, data in (('empty', b''), ('zeros', b'\0' * 50)):
        write(mf, data)
        r = str(quiet(setup.load_runtime, cx, z)[0])
        check('manifest.json, %s: the package is unpacked again' % name, r == r0 and 'it is for none' in r and open(mf, 'rb').read() == good)
    write(mf, b'')
    r = str(quiet(setup.load_runtime, cx, os.path.dirname(mf))[0])
    check('a package folder given with an empty manifest.json: refused in plain words', r.startswith('runtime package refused: manifest.json'))


with tempfile.TemporaryDirectory() as t:
    if os.name == 'nt':
        pip_tests(t)
    state_tests(t)
    manifest_tests(t)
print('%d failed' % fails if fails else 'all ok')
sys.exit(1 if fails else 0)
