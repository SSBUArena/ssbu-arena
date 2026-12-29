"""The same fights with fixed pads on every system, a sum for every frame: do Windows, macOS and Linux count alike?

    python tools/dev/padfight.py run <out folder> [--mac | --linux] [--build <folder>] [--exe <name>] [--only 1,2,..]
    python tools/dev/padfight.py cmp <out folder A> <out folder B>
    ... run with --env NAME=VALUE (may be repeated: a variable more for the game) and --frames <n> (shorter fights, for a check that is slow)
    ... run / cmp with --roster: 21 short fights of four fighters, the whole roster (no Mii Fighters), about 1 minute each
    ... run / cmp with --plain: fights 1 and 3 with the same bots and no rollback machinery at all (Linux)
    python tools/dev/padfight.py run <out folder> --net host:<port> | join:<address>:<port> [--mac | --linux]    fights 1 and 3 as a real network match (3 with a delay made by the game itself)
    python tools/dev/padfight.py run <out folder> --net lobby:<address>:<port> --seat 1|2 [--mac | --linux]    the same through a lobby server of our own, as Arena plays online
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
FRAMES, PLAIN = 5400, False
# the whole roster: 4 fighters a fight, all loaded before it starts (1 and 2 the bots, 3 and 4 the game's own CPU players), 1,200 frames, no
# rollback, as fast as the computer can (no pacing: the frames do not depend on it), the six Ranked stages in turn
STAGES = ['battle_field', 'battle_field_s', 'end', 'poke_stadium2', 'animal_village', 'animal_city']
ROSTER = ('mario donkey link samus samusd yoshi kirby fox pikachu luigi ness captain purin peach daisy koopa ice_climber sheik '
          'zelda mariod pichu falco marth lucina younglink ganon mewtwo roy chrom gamewatch metaknight pit pitb szerosuit wario '
          'snake ike ptrainer diddy lucas sonic dedede pikmin lucario robot toonlink wolf murabito rockman wiifit rosetta littlemac '
          'gekkouga palutena pacman reflet shulk koopajr duckhunt ryu ken cloud kamui bayonetta inkling ridley simon richter krool '
          'shizue gaogaen packun jack brave buddy dolly master tantan pickel edge element demon trail mario').split()


def roster():
    """The roster's fights in place of the four above."""
    global FIGHTS, FRAMES
    FIGHTS = [(','.join('p%d=%s' % (k + 1, f) for k, f in enumerate(ROSTER[i:i + 4])) + ',cpu=9,stage=' + STAGES[i // 4 % 6], 0) for i in range(0, len(ROSTER), 4)]
    FRAMES = 1200                                         # (20 s: 21 fights in about 26 minutes, some 54 s each for the start and the menus)


QUIET = dict(OPENSMASH_BETA_DATA='0', OPENSMASH_SETUP_REPORTS='0', OPENSMASH_FORCED_UPDATE='0', SSBU_INSTALL_PATH_FILE='0',
             SSBU_ARENA_AUTO_REPORT='0', SSBU_ARENA_EXIT_REPORT='0', SSBU_ARENA_UPDATE='off', SSBU_BETA_DATA='0', SSBU_DISCORD='0', SSBU_NEWS='0',
             SSBU_ONLINE='off', SSBU_ONLINE_SERVER='127.0.0.1:9', SSBU_ONLINE_REGION_PROBE='0')      # (never the players' servers; a network fight says its own lobby)


def text(p):
    return open(p, errors='replace').read() if os.path.exists(p) else ''


# (SSBU_SHOW=0 on Windows: the window stands outside the screen. Its pictures are presented also when the monitor is off; those of a window on the screen are not then)
def overlay(y):
    """The ping text's cost (SSBU_OVL_TIME: drawn in every fight, measured every 600 presents): (what to print, too slow?). 29/12: on Windows it took
    13 ms a frame and nobody saw it, because the pictures of these fights were not presented. The limit: 0.3 ms a frame, processor + graphics card."""
    c = [(float(a), float(b)) for a, b in re.findall(r'^overlay text .*recording mean ([\d.]+) ms.*graphics card mean (-?[\d.]+) ms', y, re.M)]
    if not c:
        return 'ping text: NOT MEASURED (no picture presented, or fewer than 600)', False
    a, b = max(c, key=lambda k: k[0] + max(k[1], 0))
    return 'ping text, the worst of %d stretches of 600 presents: %.3f ms to record, %s; limit 0.3 together' % (len(c), a, '%.3f ms on the graphics card' % b if b >= 0 else 'the graphics card has no clock'), a + max(b, 0) > 0.3


def public(y):
    """net_relay.c says in one word which server a start went to: a test never plays on the servers of the players."""
    return ['A PUBLIC SERVER WAS USED'] if 'online server: PUBLIC' in y else []


def run(out, sysarg, build, exe, only, more={}):
    out = os.path.abspath(out)
    build = os.path.abspath(build or os.path.join(ROOT, {'--mac': 'build-macos', '--linux': 'build-linux'}.get(sysarg, 'build')))
    bad = 0
    for i, (match, late) in enumerate(FIGHTS, 1):
        if only and i not in only or PLAIN and late:
            continue
        o = os.path.join(out, str(i))
        os.makedirs(os.path.join(o, 'userdata'))
        at = lambda n: os.path.join(o, n)  # noqa: E731
        open(at('dlc_none.txt'), 'w').close()
        with open(at('match.txt'), 'w') as f:
            f.write(match + ',stock=9,items=off,hazards=off\n')
        env = dict(QUIET, SSBU_SHOW='1' if sysarg else '0', SSBU_OVL_TIME='12,133', SSBU_LOOSE_FILES='0', SSBU_COMPETITIVE='1', SSBU_COMPETITIVE_UI='1', SSBU_MENU='1', SSBU_REPLAY_MODES='',
                   SSBU_REPLAY_STATE='0', SSBU_DLC_LIST=at('dlc_none.txt'), SSBU_SKIP_MOVIES='1', SSBU_AUDIO_MUTE='1', SSBU_FIGHT_HEALTH='5',
                   SSBU_R1_LOG=at('r1.txt'), SSBU_RB_NET_LOG=at('rbn.txt'), SSBU_DEBUG_MATCH_LIST=at('match.txt'), SSBU_SEQ=SEQ,
                   SSBU_DEBUG_END=str(FRAMES), SSBU_RB='1', SSBU_RB_NET='loop,%d' % late, SSBU_RB_NET_DELAY='1', SSBU_RB_NET_BOT='7',
                   SSBU_RB_NET_BOT_RICH='1', SSBU_RB_NET_DETAIL='1', SSBU_RB_GENLOG='1', SSBU_FIGHT_HASH='1', SSBU_DETERMINISTIC='1',
                   SSBU_FIXED_SEED='1', SSBU_RB_NET_LOOP_SEED='0x5353425531', SSBU_ONLINE='off')
        if PLAIN:                                         # the same bots without the rollback machinery (Linux has none yet): the fighters' lines of game.log
            env = {k: v for k, v in env.items() if not k.startswith('SSBU_RB')}
            env.update(SSBU_RB='0', SSBU_PADFIX='7', SSBU_RB_NET_BOT_RICH='1', SSBU_RB_NET_LOOP_SEED='0x5353425531')
            if os.environ.get('SSBU_HOLD_TEST'):          # Linux: every so many ms all the game's threads held and let go (plat_posix.c): the fight must stay equal
                env['SSBU_HOLD_TEST'] = os.environ['SSBU_HOLD_TEST']
        elif FRAMES < 5400:
            env['SSBU_RB_NET_PACE'] = '0'
        if not sysarg:
            env.update(SSBU_R1_GAMEDLL='ssbu_game_r1.dll', SSBU_NRO_BIN='nro_bin_eh_o2r1', SSBU_RB_TLS='2')
        env.update(more)
        cmd = [sys.executable, os.path.join(ROOT, 'scripts', 'run.py'), '--build', build, '--userdata', at('userdata'), '--log', at('game.log'),
               '--seconds', '1200'] + ([sysarg] if sysarg else []) + (['--exe', exe] if exe else [])
        t = time.time()
        with open(at('run.txt'), 'w') as f:
            r = subprocess.run(cmd + [x for k, v in env.items() for x in ('--env', k + '=' + v)], cwd=o, env=dict(os.environ, **QUIET),
                               stdout=f, stderr=subprocess.STDOUT).returncode
        y, x, z = text(at('game.log')), text(at('r1.txt')), text(at('rbn.txt'))
        n = len(lines(y)) // (3 if 'ice_climber' in match else 2) if PLAIN else len(re.findall(r'^f \d+ h ', z, re.M))
        crash = [k for k in ('HOST EXCEPTION', 'GUEST TRAP', 'r1: CRASH') if k in y or k in x]
        impossible = re.findall(r'rollbacks impossible \(state not in the ring\) (\d+)', x)
        seeded = '[loopseed] fight set-up: seed' in y      # without it the fight hangs on what this system's menus drew: not to be compared with another system
        cost, slow = overlay(y)
        crash += public(y)
        ok = n >= FRAMES - 60 and not crash and not any(map(int, impossible)) and seeded and not slow
        bad += not ok
        print('fight %d (%s, pads %d late): %s: %d frames, exit %s, %.0f s%s; rollbacks %s, impossible %s' % (
            i, match, late, 'ok' if ok else 'NOT OK', n, r, time.time() - t, ''.join(', ' + k for k in crash) + ('' if seeded else ', THE FIXED SEED WAS NOT SET') + (', THE PING TEXT IS TOO SLOW' if slow else ''),
            re.findall(r'RB NET report: \d+ real frames, (\d+) rollbacks', x), impossible), flush=True)
        print('   ', cost)
        for w in re.findall(r'^.*(?:game code:|floating point mode|PAD CHECK|pad check of).*$', y, re.M)[:6]:
            print('   ', w[:240])
        for k in ('RB NET TIMING work per tick without rollback', 'RB NET TIMING work per tick with rollback', 'captures, .*planted', 'marks OFF|MARK: the game|MARK AUDIT: (?:needs|the learned)'):
            for w in re.findall(r'^.*(?:%s).*$' % k, x, re.M)[-1:]:      # (what a rollback costs, over the whole fight; SSBU_RB_MARK_AUDIT's count)
                print('   ', w[:300])
    with zipfile.ZipFile(os.path.join(out, 'result.zip'), 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('system.txt', platform.platform())
        for i in range(1, len(FIGHTS) + 1):
            for f in ('rbn.txt', 'r1.txt', 'game.log', 'run.txt'):
                p = os.path.join(out, str(i), f)
                if os.path.exists(p):
                    z.write(p, '%d/%s' % (i, f))
    print('RESULT:', 'all fights played' if not bad else '%d NOT OK' % bad, os.path.join(out, 'result.zip'))
    return bool(bad)


def net(who, out, sysarg, build, exe, only, seat=None, more={}):
    """One side of a real match over the network with rollback: who = host[:<port>] or join:<address>:<port>. The lobby is inside the host's
    game: no server. Or both lobby:<address>:<port>, with seat 1 and 2 (only the bots differ: the lobby pairs the two games and says who is
    player 1; both call out, so no firewall has to let anybody in). The two games must be told to trust each other (their code numbers differ on two systems): NETCODE, tests only."""
    out = os.path.abspath(out)
    build = os.path.abspath(build or os.path.join(ROOT, {'--mac': 'build-macos', '--linux': 'build-linux'}.get(sysarg, 'build')))
    bad = 0
    for i in (1, 3):
        if only and i not in only:
            continue
        o = os.path.join(out, str(i))
        os.makedirs(os.path.join(o, 'userdata'))
        at = lambda n: os.path.join(o, n)  # noqa: E731
        open(at('dlc_none.txt'), 'w').close()
        mode, _, rest = who.partition(':')
        addr, _, port = rest.rpartition(':')
        lobby = mode == 'lobby'
        port = port if lobby else str(int(port or 39561) + i)      # a port of its own for each fight; a lobby server: a code of its own
        p1, p2, stage = FIGHTS[i - 1][0].split(',')
        env = dict(QUIET, SSBU_SHOW='1' if sysarg else '0', SSBU_OVL_TIME='12,133', SSBU_LOOSE_FILES='0', SSBU_COMPETITIVE='1', SSBU_COMPETITIVE_UI='1', SSBU_MENU='1', SSBU_REPLAY_MODES='',
                   SSBU_REPLAY_STATE='0', SSBU_DLC_LIST=at('dlc_none.txt'), SSBU_SKIP_MOVIES='1', SSBU_AUDIO_MUTE='1', SSBU_FIGHT_HEALTH='5',
                   SSBU_R1_LOG=at('r1.txt'), SSBU_RB_NET_LOG=at('rbn.txt'), SSBU_DEBUG_MATCH='%s,%s,p2=human,%s,stock=9,items=off,hazards=off' % (p1, p2, stage),
                   SSBU_SEQ=SEQ, SSBU_DEBUG_END='90s', SSBU_RB='1', SSBU_RB_NET='net', SSBU_RB_NET_DELAY='1', SSBU_RB_NET_CHECK='1',
                   SSBU_RB_NET_BOT='7' if mode == 'host' or seat == '1' else '11', SSBU_RB_NET_BOT_RICH='1', SSBU_RB_NET_DETAIL='1', SSBU_FIGHT_HASH='1',
                   SSBU_ONLINE='host:' + port if mode == 'host' else 'join:%s:%s' % (addr, port), SSBU_ONLINE_STUN='off', SSBU_ONLINE_UPNP='off',
                   SSBU_GAME_CODE_TEST='padfight-net', SSBU_RB_NET_HS_WAIT='1200')      # (without it a game waits 120 s for the other one and then plays alone)
        if lobby:
            env.update(SSBU_ONLINE='%s:%s' % (addr, port), SSBU_ONLINE_CODE='padfight-%d' % i, SSBU_ONLINE_DIRECT='off', SSBU_RB_NET_FIND='1')
        if os.environ.get('SSBU_ONLINE_LOOPBACK') == '1':  # both games on this computer
            env['SSBU_ONLINE_LOOPBACK'] = '1'
        if i == 3:                                        # a home network alone hardly makes a rollback: 40 ms each way, 1 % lost, up to 5 ms of jitter, on both sides
            env['SSBU_NET_SIM'] = '40,1,5'
        if not sysarg:
            env.update(SSBU_R1_GAMEDLL='ssbu_game_r1.dll', SSBU_NRO_BIN='nro_bin_eh_o2r1', SSBU_RB_TLS='2')
        env.update(more)
        cmd = [sys.executable, os.path.join(ROOT, 'scripts', 'run.py'), '--build', build, '--userdata', at('userdata'), '--log', at('game.log'),
               '--seconds', '1500'] + ([sysarg] if sysarg else []) + (['--exe', exe] if exe else [])
        with open(at('run.txt'), 'w') as f:
            r = subprocess.run(cmd + [x for k, v in env.items() for x in ('--env', k + '=' + v)], cwd=o, env=dict(os.environ, **QUIET), stdout=f, stderr=subprocess.STDOUT).returncode
        y, x, z = text(at('game.log')), text(at('r1.txt')), text(at('rbn.txt'))
        n = len(re.findall(r'^f \d+ h ', z, re.M))
        crash = [k for k in ('HOST EXCEPTION', 'GUEST TRAP', 'r1: CRASH', 'DESYNC:', 'RESYNC') if k in y or k in x]
        impossible = re.findall(r'rollbacks impossible \(state not in the ring\) (\d+)', x)
        back = [int(k) for k in re.findall(r'RB NET: frame \d+: (\d+) rollbacks', x + y)][-1:]
        cost, slow = overlay(y)
        crash += public(y)
        ok = n >= 5000 and not crash and not any(map(int, impossible)) and (i == 1 or sum(back) >= 100) and not slow
        bad += not ok
        print('network fight %d, %s: %s: %d final frames, exit %s%s; rollbacks %s, impossible %s' % (i, mode + (' seat ' + seat if lobby else ''), 'ok' if ok else 'NOT OK', n, r, ', ' + ', '.join(crash) if crash else '',
              back, impossible[-1:]), flush=True)
        print('   ', cost)
        for w in re.findall(r'^.*(?:game code:|floating point mode|DESYNC|\[online\] on|the lobby refused|stage: the host picked|handshake \d+ FAILED|the lobby found|join: no answer).*$', y, re.M)[:12]:
            print('   ', re.sub(r'\d+\.\d+\.\d+\.\d+', '<address>', w)[:240])
    print('RESULT:', 'ok' if not bad else '%d NOT OK' % bad)
    return bool(bad)


def lines(y):
    return re.findall(r'^F (\d+ e -?\d+ st .*? H [0-9a-f]{16}) ', y, re.M)


def read(folder, i):
    if PLAIN:
        return {'raw lines': dict(enumerate(lines(text(os.path.join(folder, str(i), 'game.log')))[:-4], 1))}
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
        if PLAIN and late:
            continue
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
    global PLAIN, FRAMES
    if '--plain' in a:
        a.remove('--plain')
        PLAIN = True
    if '--roster' in a:
        a.remove('--roster')
        roster()
    if a[:1] == ['pairs'] and len(a) == 2:
        return pairs(a[1])
    if a[:1] == ['cmp'] and len(a) == 3:
        return cmp(a[1], a[2])
    if a[:1] != ['run'] or len(a) < 2:
        print(__doc__)
        return 2
    opt = lambda n: a[a.index(n) + 1] if n in a else None  # noqa: E731
    more = dict(a[i + 1].split('=', 1) for i, x in enumerate(a) if x == '--env')
    if '--net' in a:
        if opt('--net').startswith('lobby:') and opt('--seat') not in ('1', '2'):
            print(__doc__)
            return 2
        return net(opt('--net'), a[1], next((x for x in ('--mac', '--linux') if x in a), None), opt('--build'), opt('--exe'), [int(x) for x in (opt('--only') or '').split(',') if x], opt('--seat'), more=more)
    if '--frames' in a:
        FRAMES = int(opt('--frames'))
    return run(a[1], next((x for x in ('--mac', '--linux') if x in a), None), opt('--build'), opt('--exe'), [int(x) for x in (opt('--only') or '').split(',') if x], more)


if __name__ == '__main__':
    sys.exit(main())
