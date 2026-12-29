"""The common number of the three systems (tools/lifter/sim_version.py): given to proven builds only. No game needed.

    python tests/sim_version_test.py          (the program's part: on Windows with clang, RECOMP_CLANG)"""
import importlib.util
import os
import subprocess
import sys
import tempfile

R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(R, 'tools', 'lifter'))
sys.dont_write_bytecode = True
import game_code  # noqa: E402

W, L, M = 'e11111111d22222222aaaa', 'e11111111d22222222bbbb', 'e11111111d22222222cccc'
bad = 0


def check(what, ok):
    global bad
    bad += not ok
    print('%s: %s' % ('ok' if ok else 'FAIL', what))


def refused(args, p):
    try:
        game_code.freeze(args, p)
    except SystemExit:
        return True
    return False


with tempfile.TemporaryDirectory() as tmp:
    p, src = os.path.join(tmp, 'sim_version.py'), open(os.path.join(R, 'tools', 'lifter', 'sim_version.py'), encoding='utf-8').read()

    def table():
        s = importlib.util.spec_from_file_location('sim_version', p)
        m = importlib.util.module_from_spec(s)
        exec(open(p, encoding='utf-8').read(), m.__dict__)
        sys.modules['sim_version'] = m
        return m
    open(p, 'w', encoding='utf-8').write(src)
    first = table().VERSION
    game_code.freeze(['windows=' + W, 'linux=' + L, 'macos=' + M], p)
    v = str(table().VERSION)
    f = lambda e, d, t: game_code.sim_flags(e, d, {'RECOMP_TARGET': t} if t else {})  # noqa: E731
    check('the same number on the three systems, each with its settings', v == str(first) and [f('11111111', '22222222', t) for t in ('', 'linux', 'macos')] == [(v, 'aaaa'), (v, 'bbbb'), (v, 'cccc')])
    check('other sources of the program or of the library: none', f('11111112', '22222222', '') == f('11111111', '22222223', 'linux') == ('', ''))
    game_code.freeze(['--raise', 'windows=' + W, 'macos=' + M], p)
    check('raised; a system without a proof has none', table().VERSION == first + 1 and f('11111111', '22222222', 'linux') == ('', '') and f('11111111', '22222222', '')[0] == str(first + 1))
    was = open(p, encoding='utf-8').read()
    check('refused: games of different sources, a system that does not exist, a code cut short', all(refused(a, p) for a in (
        ['windows=' + W, 'linux=e11111111d22222223bbbb'], ['windows=' + W, 'linux2=' + L], ['windows=' + W[:-1]], [])) and open(p, encoding='utf-8').read() == was)
    if os.name == 'nt':
        clang = os.environ.get('RECOMP_CLANG', r'C:\llvm-9.0.0\bin\clang.exe')
        cc = lambda *a: subprocess.run([clang, '-w', '-O1', *a], check=True, capture_output=True, cwd=tmp)  # noqa: E731
        open(os.path.join(tmp, 'd.c'), 'w').write('__declspec(dllexport) const char ssbu_dll_code[] = "SSBU-GAME-CODE:" CODE;\n')
        open(os.path.join(tmp, 'm.c'), 'w').write('#include <windows.h>\n#include <stdio.h>\nconst char *game_code(void);\nint main(void) { LoadLibraryA("ssbu_game_r1.dll"); printf("=%s\\n", game_code()); return 0; }\n')
        c = os.path.join(R, 'runtime', 'game_code.c')
        ex = ['-DSSBU_EXE_CODE="11111111"', '-DSSBU_DLL_WANT="22222222"']
        cc('m.c', c, *ex, '-DSSBU_SIM="7"', '-DSSBU_SIM_SETTINGS="aaaa"', '-o', 'proven.exe')
        cc('m.c', c, *ex, '-DSSBU_SIM=""', '-DSSBU_SIM_SETTINGS=""', '-o', 'other.exe')
        cc('m.c', c, *ex, '-o', 'old.exe')

        def says(exe, dll, **env):
            if dll:
                cc('-shared', 'd.c', '-DCODE="%s"' % dll, '-o', 'ssbu_game_r1.dll')
            elif os.path.exists(os.path.join(tmp, 'ssbu_game_r1.dll')):
                os.remove(os.path.join(tmp, 'ssbu_game_r1.dll'))
            return subprocess.run([os.path.join(tmp, exe)], capture_output=True, text=True, cwd=tmp, env=dict(os.environ, **env)).stdout.rsplit('=', 1)[1].strip()
        check('the proven program with its library: sim7', says('proven.exe', 'd22222222aaaa') == 'sim7')
        check('its library with other settings: the long code', says('proven.exe', 'd22222222bbbb') == 'e11111111d22222222bbbb')
        check('a library of other sources: the long code', says('proven.exe', 'd22222223aaaa') == 'e11111111d22222223aaaa')
        check('no library: the long code', says('proven.exe', None) == 'e11111111d-none')
        check('a program that is not proven, or built without the number: the long code', says('other.exe', 'd22222222aaaa') == says('old.exe', 'd22222222aaaa') == W)
        check('SSBU_GAME_CODE_SIM=0: the long code; the test text still wins', says('proven.exe', 'd22222222aaaa', SSBU_GAME_CODE_SIM='0') == W and says('proven.exe', 'd22222222aaaa', SSBU_GAME_CODE_TEST='x') == 'x')
print('RESULT:', 'ok' if not bad else '%d FAILED' % bad)
sys.exit(bool(bad))
