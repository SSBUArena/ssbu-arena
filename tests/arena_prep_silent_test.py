"""Test: a hidden game that hangs while it prepares the shaders does not keep the launcher waiting (Core.StartPrepare, 3 minutes
without a "##prep" line), and one that speaks is waited for, however long its percentage stands still. A made-up install in a
temporary folder and a made-up game; no game runs, nothing goes on the network.

    dotnet build tools/launcher/arena -c Release
    python tests/arena_prep_silent_test.py [path of SSBU Arena.exe]
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import os_v2_test as t  # noqa: E402

CSC = os.path.expandvars(r'%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe')
FAKE = '''using System; using System.Threading;
class P { static int Main() {
  string m = Environment.GetEnvironmentVariable("FAKE_PREP");
  Console.WriteLine("a game that boots"); Console.Out.Flush();
  if (m == "speaks") { for (int i = 0; i < 24; i++) { Console.WriteLine("##prep {\\"state\\":\\"running\\",\\"phase\\":\\"shaders\\",\\"pct\\":90,\\"eta\\":60,\\"done\\":5,\\"total\\":9}"); Console.Out.Flush(); Thread.Sleep(500); } return 0; }
  for (;;) { Console.WriteLine("sound: frame"); Console.Out.Flush(); Thread.Sleep(500); } } }'''


def main():
    tmp = tempfile.mkdtemp(prefix='prep_silent_')
    try:
        root = os.path.join(tmp, 'SSBU Arena')
        exe = t.make_install(root)
        work = os.path.join(root, 'build', 'work')
        src, fake = os.path.join(tmp, 'fake.cs'), os.path.join(work, 'fake_prep.exe')
        t.write(src, FAKE)
        subprocess.run([CSC, '/nologo', '/out:' + fake, src], check=True)
        with open(fake, 'ab') as f:
            f.write(b'SSBU_PREPARE_ONLY')                # what tells the launcher that this game can
        t.ENV.update(SSBU_ARENA_PREP_EXE='fake_prep.exe', SSBU_ARENA_PREP_SILENCE='5', FAKE_PREP='mute', SSBU_ONLINE='off')
        t0 = time.time()
        rc, ls, out = t.run(exe, '--action', 'prepare-shaders')
        s = time.time() - t0
        t.check('a mute game: closed after its 5 s, not started again (%.0f s)' % s, 5 <= s < 15 and 'did not answer' in str(t.last(ls)), out)
        n = subprocess.run(['tasklist', '/fi', 'imagename eq fake_prep.exe', '/nh'], capture_output=True, text=True).stdout
        t.check('no hidden game is left', 'fake_prep' not in n, n)
        shutil.rmtree(os.path.join(root, 'build', 'cache'), ignore_errors=True)
        t.ENV['FAKE_PREP'] = 'speaks'
        t0 = time.time()
        rc, ls, out = t.run(exe, '--action', 'prepare-shaders')
        s = time.time() - t0
        t.check('a game whose percentage stands still for 12 s but speaks: waited for (%.0f s)' % s, rc == 0 and s >= 12, out)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print('RESULT:', 'OK' if not t.fails else '%d FAILED' % t.fails)
    return 1 if t.fails else 0


if __name__ == '__main__':
    sys.exit(main())
