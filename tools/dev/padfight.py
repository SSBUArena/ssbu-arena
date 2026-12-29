"""The same fights with fixed pads on every system, a sum for every frame: do Windows, macOS and Linux count alike?

    python tools/dev/padfight.py run <out folder> [--mac | --linux] [--build <folder>] [--exe <name>] [--only 1,2,..]
    python tools/dev/padfight.py cmp <out folder A> <out folder B>
    python tools/dev/padfight.py pairs <out folder>            one system against itself: fights 1 and 2, 3 and 4 are the same fight, two starts

Each fight: both players are bots of a fixed seed (the pads depend on the frame's number alone), fixed seeds and clocks for the
random numbers (SSBU_RB_NET_LOOP_SEED: set at the fight set-up as the handshake does), no items, 5,400 frames (90 s). No network: SSBU_RB_NET=loop,<n> is one game whose other player's pads come n frames
late; loop,0 has no rollback at all, loop,4 has one at almost every change of the pads. Kept for every frame: the sum of the fighters'
lines and pads ("f" of rbn.txt), those lines in clear ("d": status, motion, place, damage, the scripts' random generator), the
game's global generators (GENLOG of r1.txt). What the sums do not see: the stage, items, what is only drawn.
run: about 2.5 minutes a fight, one after the other; the results are in <out>/result.zip. Nothing is sent anywhere."""
import os
import platform
import re
import subprocess
import sys
import time
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SEQ = ('@movie @draws:36-44/30 30:Z @draws:700-800/40 60:W 60:Z 240:W 60:Z 240:W 20:d/6 40:W 30:Z 300:W @draws:250-330/40 30:Z '
       '@draws:150-230/40 30:u/30 20:r/10 30:Z 90 @untilmark:dmsetup1:Z/60')
FIGHTS = [('p1=mario,p2=fox,stage=battle_field', 0), ('p1=mario,p2=fox,stage=battle_field', 4),
          ('p1=ice_climber,p2=cloud,stage=poke_stadium2', 0), ('p1=ice_climber,p2=cloud,stage=poke_stadium2', 4)]
FRAMES = 5400
QUIET = dict(OPENSMASH_BETA_DATA='0', OPENSMASH_SETUP_REPORTS='0', OPENSMASH_FORCED_UPDATE='0', SSBU_INSTALL_PATH_FILE='0',
             SSBU_ARENA_AUTO_REPORT='0', SSBU_ARENA_EXIT_REPORT='0', SSBU_ARENA_UPDATE='off', SSBU_BETA_DATA='0', SSBU_DISCORD='0', SSBU_NEWS='0')


def text(p):
    return open(p, errors='replace').read() if os.path.exists(p) else ''


def run(out, sysarg, build, exe, only):
    out = os.path.abspath(out)
    build = os.path.abspath(build or os.path.join(ROOT, {'--mac': 'build-macos', '--linux': 'build-linux'}.get(sysarg, 'build')))
    bad = 0
    for i, (match, late) in enumerate(FIGHTS, 1):
        if only and i not in only:
            continue
        o = os.path.join(out, str(i))
        os.makedirs(os.path.join(o, 'userdata'))
        at = lambda n: os.path.join(o, n)  # noqa: E731
        open(at('dlc_none.txt'), 'w').close()
        with open(at('match.txt'), 'w') as f:
            f.write(match + ',stock=9,items=off,hazards=off\n')
        env = dict(QUIET, SSBU_SHOW='1', SSBU_LOOSE_FILES='0', SSBU_COMPETITIVE='1', SSBU_COMPETITIVE_UI='1', SSBU_MENU='1', SSBU_REPLAY_MODES='',
                   SSBU_REPLAY_STATE='0', SSBU_DLC_LIST=at('dlc_none.txt'), SSBU_SKIP_MOVIES='1', SSBU_AUDIO_MUTE='1', SSBU_FIGHT_HEALTH='5',
                   SSBU_R1_LOG=at('r1.txt'), SSBU_RB_NET_LOG=at('rbn.txt'), SSBU_DEBUG_MATCH_LIST=at('match.txt'), SSBU_SEQ=SEQ,
                   SSBU_DEBUG_END=str(FRAMES), SSBU_RB='1', SSBU_RB_NET='loop,%d' % late, SSBU_RB_NET_DELAY='1', SSBU_RB_NET_BOT='7',
                   SSBU_RB_NET_BOT_RICH='1', SSBU_RB_NET_DETAIL='1', SSBU_RB_GENLOG='1', SSBU_FIGHT_HASH='1', SSBU_DETERMINISTIC='1',
                   SSBU_FIXED_SEED='1', SSBU_RB_NET_LOOP_SEED='0x5353425531', SSBU_ONLINE='off')
        if not sysarg:
            env.update(SSBU_R1_GAMEDLL='ssbu_game_r1.dll', SSBU_NRO_BIN='nro_bin_eh_o2r1', SSBU_RB_TLS='2')
        cmd = [sys.executable, os.path.join(ROOT, 'scripts', 'run.py'), '--build', build, '--userdata', at('userdata'), '--log', at('game.log'),
               '--seconds', '1200'] + ([sysarg] if sysarg else []) + (['--exe', exe] if exe else [])
        t = time.time()
        with open(at('run.txt'), 'w') as f:
            r = subprocess.run(cmd + [x for k, v in env.items() for x in ('--env', k + '=' + v)], cwd=o, env=dict(os.environ, **QUIET),
                               stdout=f, stderr=subprocess.STDOUT).returncode
        y, x, z = text(at('game.log')), text(at('r1.txt')), text(at('rbn.txt'))
        n = len(re.findall(r'^f \d+ h ', z, re.M))
        crash = [k for k in ('HOST EXCEPTION', 'GUEST TRAP', 'r1: CRASH') if k in y or k in x]
        impossible = re.findall(r'rollbacks impossible \(state not in the ring\) (\d+)', x)
        ok = n >= FRAMES - 60 and not crash and not any(map(int, impossible))
        bad += not ok
        print('fight %d (%s, pads %d late): %s: %d frames, exit %s, %.0f s%s; rollbacks %s, impossible %s' % (
            i, match, late, 'ok' if ok else 'NOT OK', n, r, time.time() - t, ', ' + ', '.join(crash) if crash else '',
            re.findall(r'RB NET report: \d+ real frames, (\d+) rollbacks', x), impossible), flush=True)
        for w in re.findall(r'^.*(?:game code:|floating point mode|PAD CHECK|pad check of).*$', y, re.M)[:6]:
            print('   ', w[:240])
    with zipfile.ZipFile(os.path.join(out, 'result.zip'), 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('system.txt', platform.platform())
        for i in range(1, len(FIGHTS) + 1):
            for f in ('rbn.txt', 'r1.txt', 'game.log', 'run.txt'):
                p = os.path.join(out, str(i), f)
                if os.path.exists(p):
                    z.write(p, '%d/%s' % (i, f))
    print('RESULT:', 'all fights played' if not bad else '%d NOT OK' % bad, os.path.join(out, 'result.zip'))
    return bool(bad)


def read(folder, i):
    z = text(os.path.join(folder, str(i), 'rbn.txt'))
    z = z[:z.rfind('\n') + 1]                           # the last line may be cut where the game ended
    f = {int(a): h for a, h in re.findall(r'^f (\d+) h ([0-9a-f]+)', z, re.M)}
    d = {int(a): t for a, t in re.findall(r'^d (\d+) (.*)$', z, re.M)}
    g = {int(a): t for a, t in re.findall(r'^r1: GENLOG frame (\d+) \w+: (.*)$', text(os.path.join(folder, str(i), 'r1.txt')), re.M)}
    d.pop(max(d, default=0), None)
    return {'sum': f, 'fighters': d, 'global generators': g}


def pads_only(t):
    return t.split(' | ')[0]


def pairs(a):
    """One system against itself: 1 and 2, 3 and 4 are the same fight in two separate starts, without and with rollbacks."""
    bad = 0
    for i in (1, 3):
        A, B = read(a, i), read(a, i + 1)
        for k in A:
            both = sorted(set(A[k]) & set(B[k]))
            d = [n for n in both if A[k][n] != B[k][n]]
            bad += bool(d) or len(both) < FRAMES - 60
            print('fights %d and %d, %s: %d frames in both, %d differ%s' % (i, i + 1, k, len(both), len(d), ', the first %d' % d[0] if d else ''))
    print('RESULT:', 'IDENTICAL' if not bad else 'NOT identical, or frames missing')
    return bool(bad)


def cmp(a, b):
    bad = 0
    for i, (match, late) in enumerate(FIGHTS, 1):
        A, B = read(a, i), read(b, i)
        for k in A:
            x, y = A[k], B[k]
            both = sorted(set(x) & set(y))
            d = [n for n in both if x[n] != y[n]]
            print('fight %d (%s, pads %d late), %s: %d frames in both, %d differ%s' % (i, match, late, k, len(both), len(d), ', the first %d' % d[0] if d else ''))
            bad += bool(d) or len(both) < FRAMES - 60
            if d and k != 'sum':
                n = d[0]
                for m in (n - 1, n):
                    print('    %d A %s\n    %d B %s' % (m, x.get(m), m, y.get(m)))
                if k == 'fighters':
                    p = [m for m in both if pads_only(x[m]) != pads_only(y[m])]
                    print('    pads differ in %d frames%s' % (len(p), ', the first %d' % p[0] if p else ''))
    print('RESULT:', 'IDENTICAL' if not bad else 'NOT identical, or frames missing')
    return bool(bad)


def main():
    a = sys.argv[1:]
    if a[:1] == ['pairs'] and len(a) == 2:
        return pairs(a[1])
    if a[:1] == ['cmp'] and len(a) == 3:
        return cmp(a[1], a[2])
    if a[:1] != ['run'] or len(a) < 2:
        print(__doc__)
        return 2
    opt = lambda n: a[a.index(n) + 1] if n in a else None  # noqa: E731
    return run(a[1], next((x for x in ('--mac', '--linux') if x in a), None), opt('--build'), opt('--exe'), [int(x) for x in (opt('--only') or '').split(',') if x])


if __name__ == '__main__':
    sys.exit(main())
