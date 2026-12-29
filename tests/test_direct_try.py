"""test_direct_try.py: a direct path between two players that opens, does not open, or breaks the game's connection to the lobby.
Two small programs (net_try_client.c: the game's own runtime/net_relay.c, no game files) and a small lobby in here. About 25 seconds.

  python3 test_direct_try.py                          every case on this PC, on 127.0.0.1
  python3 test_direct_try.py --host [its address]     two PCs of one home, first PC: the lobby and one player
  python3 test_direct_try.py --join <first PC>        ... second PC: the other player (start it within 2 minutes)
      --port N   the lobby's UDP port (39661)

It needs a C compiler (CC, or clang / cc); on macOS and Linux also pkg-config with sdl3 and openssl, as the game's own build. No address is printed."""
import argparse, os, platform, shutil, socket, struct, subprocess, sys, tempfile, threading, time
H = os.path.dirname(os.path.abspath(__file__)); W = os.name == 'nt'; MAC = platform.system() == 'Darwin'
RT = os.path.join(H, '..', 'runtime')
JOIN, WELCOME, REJECT, PING, PONG, DATA, LEAVE = range(1, 8); PEERS, RB = 11, 16
NAME, BUILD = 32, 40
NOWHERE = ('240.0.0.1', 9)              # (no system sends there)


def build(d):
    exe = os.path.join(d, 'net_try_client' + ('.exe' if W else ''))
    src = os.path.join(H, 'net_try_client.c')
    if W:
        cc = os.environ.get('CC') or shutil.which('clang-cl') or sys.exit('CC = clang-cl.exe, please')
        root = os.environ.get('WINSYSROOT')
        cmd = [cc] + (['/winsysroot' + root] if root else []) + ['/O1', '/MT', '-w', '-D_CRT_SECURE_NO_WARNINGS', src, '/Fe' + exe, '/Fo' + exe[:-4] + '.obj', '/link',
               'ws2_32.lib', 'advapi32.lib', 'user32.lib', 'shell32.lib', 'ole32.lib']
    else:
        cc = os.environ.get('CC') or shutil.which('clang') or shutil.which('cc') or sys.exit('no C compiler')
        pkg = subprocess.run(['pkg-config', '--cflags', '--libs', 'sdl3', 'openssl'], capture_output=True, text=True).stdout.split()
        cmd = [cc, '-O1', '-w'] + (['-mmacosx-version-min=14.4'] if MAC else []) + ['-include', 'plat/plat_pre.h', '-I', 'plat', src, 'plat_posix.c', '-o', exe] + pkg + ([] if MAC else ['-lm', '-ldl', '-lpthread'])
    r = subprocess.run(cmd, cwd=RT, capture_output=True, text=True)
    if r.returncode:
        sys.exit('the test program does not compile:\n' + (r.stdout + r.stderr)[-3000:])
    return exe


class Lobby(threading.Thread):
    """places, PINGs, a pair's traffic, and the introduction; nothing else of the real one. tell(me, other) = the address `me` gets for `other`."""
    def __init__(self, host, port, tell=None, mute_after=None):
        super().__init__(daemon=True)
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); self.s.settimeout(0.05)
        self.s.bind((host, port)); self.port = self.s.getsockname()[1]
        self.tell, self.mute_after = tell, mute_after
        self.c = []; self.muted = set(); self.met = {}; self.heard = {}; self.lost = 0; self.back = {}; self.end = False

    def at(self, a): return next((c for c in self.c if c['at'] == a), None)
    def pair(self, c): return next((o for o in self.c if o is not c and o['code'] == c['code']), None)

    def run(self):
        while not self.end:
            try: p, a = self.s.recvfrom(65536)
            except (socket.timeout, OSError): continue
            if len(p) < 4 or p[:3] != b'SU\x01': continue
            now = time.monotonic()
            if self.mute_after is not None and any(c['first'] and c['at0'] == a and now - self.met.get(c['code'], now) > self.mute_after for c in self.c):
                self.muted.add(a)           # the lobby hears that connection no more
            if a in self.muted: self.lost += 1; continue
            k = p[3]
            if k == JOIN and len(p) >= 12 + 2 * NAME + BUILD + 7:
                nonce, code = p[4:12], p[12:12 + NAME].rstrip(b'\0')
                c = next((c for c in self.c if c['nonce'] == nonce), None)
                if not c:
                    n = sum(1 for o in self.c if o['code'] == code)
                    if n > 1: continue
                    c = dict(nonce=nonce, code=code, ip=0x0A0D0002 + n, cookie=os.urandom(8), first=n == 0, name=p[12 + NAME:12 + 2 * NAME], v=0, seen=None, at0=a); self.c.append(c)
                elif c['at'] != a: self.back[c['ip']] = now
                c['at'] = a; c['direct'] = p[12 + 2 * NAME + BUILD + 6] & 1
                self.s.sendto(b'SU\x01\x02' + nonce + struct.pack('>I', c['ip']) + c['cookie'], a); continue
            c = self.at(a)
            if not c: continue
            k2 = (c['code'], c['ip']); self.heard[k2] = self.heard.get(k2, 0) + 1
            o = self.pair(c)
            if k == PING:
                self.s.sendto(b'SU\x01\x05' + p[12:20] + struct.pack('>HH', len(self.c), 1), a)
                both = o and c['direct'] and o['direct']
                if both: self.met.setdefault(c['code'], now)
                if both or c['v']:
                    seen = None
                    if both:
                        ip, port = self.tell(c, o) if self.tell else o['at']
                        seen = struct.pack('>I', o['ip']) + o['name'] + socket.inet_aton(ip) + struct.pack('>HIH', port, 0, 0) + b'secret' + c['code'][-2:].rjust(2, b'0')
                    if seen != c['seen'] or not c['v']: c['v'] += 1; c['seen'] = seen
                    self.s.sendto(b'SU\x01\x0b' + struct.pack('>IB', c['v'], 1 if seen else 0) + (seen or b''), a)
            elif o and k == DATA: self.s.sendto(p, o['at'])
            elif o and k == RB and len(p) > 16: self.s.sendto(b'SU\x01\x10' + struct.pack('>I', c['ip']) + p[16:], o['at'])


def player(exe, d, server, code, name, secs, wait=20, **env):
    e = {k: v for k, v in os.environ.items() if not k.upper().startswith(('SSBU_', 'OPENSMASH_'))}
    e.update(SSBU_ONLINE='lobby', SSBU_ONLINE_SERVER=server, SSBU_ONLINE_CODE=code, SSBU_ONLINE_NAME=name, SSBU_ONLINE_DIRECT='1', SSBU_ONLINE_BUILD='test', SSBU_ONLINE_UPNP='0', SSBU_ONLINE_STUN='0')
    e.update({k: v for k, v in env.items() if v is not None})
    out = open(os.path.join(d, code + '_' + name + '.txt'), 'w+', encoding='utf-8', errors='replace')
    return subprocess.Popen([exe, str(secs), str(wait)], cwd=d, env=e, stdout=out, stderr=subprocess.STDOUT), out


def result(pr):
    p, out = pr; p.wait(timeout=200); out.seek(0); text = out.read(); out.close()
    r = next((l for l in text.splitlines() if l.startswith('RESULT ')), '')
    return dict((k, int(v)) for k, v in (x.split('=') for x in r.split()[1:])), text


LINE = '40,1,5'
def cases(exe, d):
    closed = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); closed.bind(('127.0.0.1', 0)); gone = closed.getsockname(); closed.close()
    dead = lambda c, o: gone
    all_ = [  # name, what the lobby tells, mute after, environment, seconds, what must be true of (a, b, lobby)
        ('opens', None, None, {}, 6, lambda a, b, l: 0 <= a['opened_ms'] < 1500 and 0 <= b['opened_ms'] < 1500 and a['direct_now'] and b['direct_now']),
        ('opens on a long line', None, None, dict(SSBU_NET_SIM=LINE), 8, lambda a, b, l: 0 <= a['opened_ms'] < 2500 and 0 <= b['opened_ms'] < 2500 and a['direct_now'] and b['direct_now']),
        ('one address is wrong: learnt', lambda c, o: gone if c['first'] else o['at'], None, {}, 6, lambda a, b, l: a['direct_now'] and b['direct_now']),
        ('the same without learning: not open', lambda c, o: gone if c['first'] else o['at'], None, dict(SSBU_ONLINE_DIRECT_LEARN='0'), 6, lambda a, b, l: a['opened_ms'] < 0 and b['opened_ms'] < 0 and b['longest_gap_ms'] < 1000),
        ('closed door: by the lobby', dead, None, {}, 12, lambda a, b, l: a['opened_ms'] < 0 and max(a['longest_gap_ms'], b['longest_gap_ms']) < 1000 and not a['rescued'] and not b['rescued']),
        ('closed door on a long line', dead, None, dict(SSBU_NET_SIM=LINE), 12, lambda a, b, l: a['opened_ms'] < 0 and max(a['longest_gap_ms'], b['longest_gap_ms']) < 1000 and not a['rescued'] and not b['rescued']),
        ('the system refuses the sends', lambda c, o: NOWHERE, None, {}, 12, lambda a, b, l: a['not_sent_players'] > 0 and max(a['longest_gap_ms'], b['longest_gap_ms']) < 1000 and not a['rescued']),
        ('the lobby hears it no more: saved', dead, 5.0, {}, 14, lambda a, b, l: a['rescued'] and l.back and b['longest_gap_ms'] < 4500 and b['quiet_at_end_ms'] < 500 and a['quiet_at_end_ms'] < 500),
        ('the same on a long line', dead, 5.0, dict(SSBU_NET_SIM=LINE), 14, lambda a, b, l: a['rescued'] and l.back and b['longest_gap_ms'] < 4500 and b['quiet_at_end_ms'] < 500 and a['quiet_at_end_ms'] < 500),
        ('the same without the mend: lost', dead, 5.0, dict(SSBU_ONLINE_DIRECT_RESCUE='0'), 14, lambda a, b, l: not l.back and b['quiet_at_end_ms'] > 6000),
    ]
    run = []
    for i, (name, tell, mute, env, secs, good) in enumerate(all_):
        l = Lobby('127.0.0.1', 0, tell, mute); l.start()
        env = dict(env, SSBU_ONLINE_LOOPBACK='1')
        run.append((name, good, l, [player(exe, d, '127.0.0.1:%d' % l.port, 'case%02d' % i, n, secs, **env) for n in ('a', 'b')]))
    bad = 0
    for name, good, l, ps in run:
        (a, ta), (b, tb) = result(ps[0]), result(ps[1]); l.end = True
        if l.c and l.c[0]['name'].rstrip(b'\0') == b'b': a, b, ta, tb = b, a, tb, ta          # (a = the one that was there first: the one the cases are about)
        ok = bool(a and b and a['heard'] and b['heard'] and good(a, b, l)); bad += not ok
        print('%-4s %-36s opened %s/%s ms, longest silence %s/%s ms' % ('ok' if ok else 'FAIL', name, a.get('opened_ms'), b.get('opened_ms'), a.get('longest_gap_ms'), b.get('longest_gap_ms')))
        if not ok: print('--- a\n%s\n--- b\n%s' % (ta[-3500:], tb[-3500:]))
    print('%d of %d ok' % (len(run) - bad, len(run)))
    return bad


def home(exe, d, own, host, port):
    lobby = None
    if own is not None:
        lobby = Lobby(own or '0.0.0.0', port); lobby.start(); host = own
    if not host:
        u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)      # (this PC's own home address: the one the other PC reaches; nothing is sent)
        try: u.connect(('192.168.255.254', 9)); host = u.getsockname()[0]
        except OSError: host = '127.0.0.1'
        u.close()
    if lobby:
        print('the lobby is on: start the other PC now with  --join <this PC\'s home address>', flush=True)
    me = 'mac' if MAC else 'windows' if W else 'linux'
    bad = 0
    ps = [(code, player(exe, d, '%s:%d' % (host, port), code, me, 40, 150, **env)) for code, env in (('plain', {}), ('longline', dict(SSBU_NET_SIM=LINE)))]
    was = {}
    while any(p.poll() is None for _, (p, _) in ps):
        time.sleep(1)
        if lobby and lobby.met:
            print('lobby heard in this second: ' + '; '.join('%s %s %d' % (c['code'].decode(), c['name'].rstrip(b'\0').decode('ascii', 'replace'), lobby.heard.get((c['code'], c['ip']), 0) - was.get((c['code'], c['ip']), 0)) for c in lobby.c), flush=True)
            was = dict(lobby.heard)
    for code, pr in ps:
        r, text = result(pr); text = text.replace(host, '<the lobby>')
        ok = bool(r and r['heard'] and r['quiet_at_end_ms'] < 2000 and r['longest_gap_ms'] < 4500); bad += not ok
        print('==== %s: %s, direct path %s\n%s' % (code, 'ok' if ok else 'FAIL', 'opened after %d ms' % r['opened_ms'] if r and r['opened_ms'] >= 0 else 'NOT opened', text))
    if lobby: time.sleep(3)
    return bad


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('--host', nargs='?', const=''); ap.add_argument('--join'); ap.add_argument('--port', type=int, default=39661); a = ap.parse_args()
    d = tempfile.mkdtemp(prefix='direct_try_')
    try:
        exe = build(d)
        return 1 if (home(exe, d, a.host, a.join, a.port) if a.host is not None or a.join else cases(exe, d)) else 0
    finally: shutil.rmtree(d, ignore_errors=True)


if __name__ == '__main__': sys.exit(main())
