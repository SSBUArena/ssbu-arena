"""--play online of tools/arena_cli: the pass OpenSmash's launcher hands over, and the lobby the game plays on. What Handoff.cs,
TicketInfo, PipeCommand (OsProtocol.cs) and Regions.cs do on Windows.

A pass (lobby ticket) lets whoever has it play as that player until it expires. It comes on standard input (--ticket-stdin: a line
with the pass, or {"cmd":"ticket","t":...}; a newer one may follow at any time) or in SSBU_ARENA_HANDOFF_TICKET (one, no renewal).
Never on a command line, never in a line, a log or a crash report. The game gets it in its environment and in a file only this user
can read, which it looks at again when a renewed one is written there; the file is removed when the game ends."""
import json
import os
import re
import select
import socket
import struct
import threading
import time

import inst
import save
import settings
from proto import Stop

ENV = 'SSBU_ARENA_HANDOFF_TICKET'
PASS = re.compile(r'[0-9a-fA-F-]{36}\|[^|\r\n]{1,64}\|\d+(\|[^|\s]{1,128}){0,6}\.[0-9a-fA-F]{64}')


def scrub(text):
    """any pass in a text (a log, a crash report) becomes <pass>"""
    return PASS.sub('<pass>', text)


# --------------------------------------------------------------------------------------------------------------- the pass
class Ticket:
    """"<user id>|<name>|<expiry>[|<issued>][|key=value...].<HMAC>": only its shape and times are looked at, the signature is the lobby's"""
    def __init__(self, text):
        self.text = text = text.strip()
        body, _, mac = text.rpartition('.')
        p = body.split('|')
        if not (len(text) <= 512 and re.fullmatch(r'[0-9a-fA-F]{64}', mac) and 3 <= len(p) <= 8 and re.fullmatch(r'[0-9A-Za-z-]{8,64}', p[0])
                and p[1].strip() and len(p[1]) <= 64 and p[1].isprintable() and re.fullmatch(r'[0-9]{1,18}', p[2])):
            raise ValueError('not a lobby ticket')
        self.uid, self.name, self.expiry, self.issued = p[0], p[1], int(p[2]), 0
        for i, f in enumerate(p[3:]):
            if i == 0 and re.fullmatch(r'[0-9]{1,18}', f):
                self.issued = int(f)
            elif not re.fullmatch(r'[^\s|=]+=[^\s|]*', f) or len(f) > 128:
                raise ValueError('not a lobby ticket')

    def usable(self, left=60):
        now = time.time()
        return self.expiry - now >= left and self.issued <= now + 300

    def __repr__(self):                                       # (never the pass, whoever prints this)
        return '<pass>'


class Pipe:
    """what the launcher hands over; read in the background for as long as the game runs"""
    def __init__(self, note):
        self.note, self.ticket, self.mastery, self.avatar = note, None, None, None
        self.first = threading.Event()

    def take(self, text, where):
        """a pass is kept when it is usable, of the same player and newer than the one there"""
        why = None
        try:
            t = Ticket(text)
            have = self.ticket
            if not t.usable(120):
                why = "expired, or issued in the future: is this computer's clock right?"
            elif have and have.uid != t.uid:
                why = 'of another player'
            elif not have or t.expiry > have.expiry:
                self.ticket = t
                self.note('online pass from the %s taken (expires %s)' % (where, time.strftime('%H:%M', time.localtime(t.expiry))))
        except ValueError as e:
            why = str(e)
        if why:
            self.note('an online pass from the %s was not taken: %s' % (where, why))
        self.first.set()

    def line(self, s):
        """one line of the pipe; what is not known is left out, and only its kind is noted"""
        s = s.strip()
        if not s:
            return
        if s[0] != '{':
            return self.take(s, 'pipe')
        try:
            d = json.loads(s)
            cmd = d.get('cmd')
            if cmd == 'ticket':
                self.take(str(d['t']), 'pipe')
            elif cmd == 'mastery':
                self.mastery = [x.strip() for x in d['lines'] if isinstance(x, str) and len(x) <= 200 and
                                re.fullmatch(r'[a-z][a-z0-9_]{0,22}( [!-~]+){1,16}', x.strip())][:2000]
                self.note('mastery points from the pipe: %d lines' % len(self.mastery))
            elif cmd == 'avatar' and re.fullmatch(r'[a-z0-9_]{1,32}', d['name']):
                self.avatar = d['name']
                self.note('profile icon from the pipe: ' + self.avatar)
            else:
                self.note('a line of the pipe was left out')
        except (ValueError, KeyError, TypeError, RecursionError):
            self.note('a line of the pipe was left out')

    def from_environment(self):
        """then out of the environment: nothing started from here inherits it"""
        t = os.environ.pop(ENV, None)
        if t:
            self.take(t, 'environment')

    def read(self, fd=0):
        """os.read and not sys.stdin: this thread may still wait in it when the program ends"""
        def run():
            rest = b''
            while True:
                try:
                    b = os.read(fd, 65536)
                except OSError:
                    b = b''
                *lines, rest = (rest + b).split(b'\n')
                if not b:                                      # closed: the last line may have no end
                    lines, rest = [rest], b''
                for x in lines:
                    self.line(x.decode('utf-8', 'replace'))
                if not b:
                    return self.first.set()
                if len(rest) > 1 << 20:
                    rest = b''
        threading.Thread(target=run, daemon=True).start()

    def current(self):
        t = self.ticket
        if not (t and t.usable()):
            raise Stop(56, 'No usable online pass was handed over (missing, expired or not a lobby ticket): get a fresh one, then start again '
                           '(--ticket-stdin), or play with --offline')
        return t


class PassFile:
    """the pass of the running game, in a file it looks at every 5 s"""
    def __init__(self, path, pipe, out):
        self.path, self.pipe, self.out, self.have, self.warned = path, pipe, out, None, False

    def write(self, ticket):
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        self.remove()
        fd = os.open(self.path + '.part', os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, 'w') as f:
            f.write(ticket.text)
        os.replace(self.path + '.part', self.path)
        self.have = ticket

    def renew(self):
        """called while the game runs (inst.run's until: never true): a newer pass goes to it at once"""
        t = self.pipe.ticket
        if t is not self.have and t.usable():
            try:
                self.write(t)
            except OSError as e:
                self.have = t                                  # (said once; the next renewal tries again)
                self.out.note('the renewed pass could not be written: %s' % e.strerror)
                return
            self.warned = False
            self.out.info('online pass renewed', renewed=True, expires=t.expiry)
        elif not self.warned and self.have.expiry - time.time() < 600:
            self.warned = True
            self.out.info('the online pass expires within 10 minutes: write a renewed ticket on the pipe', expiring=True)

    def remove(self):
        for p in (self.path, self.path + '.part'):
            try:
                os.unlink(p)
            except OSError:
                pass


# ------------------------------------------------------------------------------------------------------------- the lobbies
class Regions:
    """the lobby servers as the game has them (runtime/net_region.h): (id, name, host), and the measure's numbers"""
    def __init__(self, tree):
        with open(os.path.join(tree, 'runtime', 'net_region.h'), encoding='utf-8') as f:
            t = f.read()
        names = dict(re.findall(r'#define (\w+) "([^"]+)"', t))
        rows = re.search(r'k_net_regions\[\] = \{(.*?)\n\};', t, re.S)[1]
        self.table = [tuple(x[1:-1] if x[0] == '"' else names[x] for x in m) for m in
                      re.findall(r'\{\s*("[^"]*"|\w+)\s*,\s*("[^"]*"|\w+)\s*,\s*("[^"]*"|\w+)\s*\}', rows)]
        self.port, self.keep, self.samples, self.gap, self.timeout = (int(re.search(r'#define NET_REGION_%s (\d+)' % n, t)[1])
                                                                      for n in ('PORT', 'KEEP_MS', 'SAMPLES', 'GAP_MS', 'TIMEOUT_MS'))

    def by_id(self, rid):
        return next((i for i, r in enumerate(self.table) if r[0] == (rid or '').strip().lower()), -1)

    def choose(self, ms, last):
        """the nearest; the last pick stays unless another is more than `keep` ms closer; nobody answered: the last pick, else the first"""
        there = [i for i, m in enumerate(ms) if m >= 0]
        if not there:
            return max(last, 0)
        best = min(there, key=lambda i: ms[i])
        return last if last >= 0 and 0 <= ms[last] <= ms[best] + self.keep else best

    def look_up(self, limit=1.5):
        """every name at once, one that does not resolve in time is left out"""
        found = [None] * len(self.table)

        def one(i, host):
            try:
                found[i] = socket.getaddrinfo(host, self.port, socket.AF_INET, socket.SOCK_DGRAM)[0][4]
            except OSError:
                pass
        threads = [threading.Thread(target=one, args=(i, r[2]), daemon=True) for i, r in enumerate(self.table)]
        for t in threads:
            t.start()
        end = time.perf_counter() + limit
        for t in threads:
            t.join(max(0, end - time.perf_counter()))
        return list(found)

    def measure(self):
        """each lobby's median round trip in ms, -1: no answer. A join without a pass, which the lobby refuses at once (net_relay.c
        net_region_measure)"""
        socks, sent, took = {}, {}, [[] for _ in self.table]
        try:
            for i, at in enumerate(self.look_up()):
                if at:
                    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                    socks[s] = i
                    try:
                        s.connect(at)
                    except OSError:
                        del socks[s]
                        s.close()
            t0, asked, left = time.perf_counter(), 0, len(socks) * self.samples
            while left > 0 and time.perf_counter() - t0 <= self.timeout / 1000:
                if asked < self.samples and time.perf_counter() - t0 >= asked * self.gap / 1000:
                    asked += 1
                    for s in socks:
                        nonce = os.urandom(8)
                        sent[nonce] = time.perf_counter()
                        try:
                            s.send(b'SU\1\1' + nonce + struct.pack('<32s32s40s7x2sH', b'region-probe', b'region-probe', b'ssbu-recomp-ldn1', b'CV', 3))
                        except OSError:
                            pass
                for s in select.select(list(socks), [], [], 0.005)[0]:
                    try:
                        b = s.recv(256)
                    except OSError:                            # ("port unreachable" comes back as an error)
                        continue
                    at = sent.pop(b[4:12], None) if len(b) >= 12 and b[:3] == b'SU\1' and b[3] in (2, 3) else None
                    if at is None:
                        continue
                    took[socks[s]].append((time.perf_counter() - at) * 1000)
                    left -= 1
                    if b[3] == 2 and len(b) >= 24:              # a lobby without accounts took the probe in: it leaves at once
                        s.send(b'SU\1\7' + b[16:24])
        except OSError:
            pass
        finally:
            for s in socks:
                s.close()
        return [int(sorted(m)[(len(m) - 1) // 2] + 0.5) if m else -1 for m in took]


def server(tree, st, note):
    """-> (host:port, Auto picked it, its name for the log): the server set by hand, the region chosen, or the nearest one"""
    ini, gfx = st.path(settings.LAUNCHER), st.path(settings.GFX)
    hand = (os.environ.get('SSBU_ONLINE_SERVER') or settings.ini_get(ini, None, 'online_server') or '').strip()
    if hand:
        if not re.fullmatch(r'[^\s:]+:\d{1,5}', hand):
            raise Stop(50, 'the online server set by hand must be address:port')
        return hand, False, 'a server set by hand'
    r = Regions(tree)
    env = os.environ.get('SSBU_ONLINE_REGION', '').strip()
    at = r.by_id(env or st.get('region'))
    auto = at < 0
    if auto:
        at = 0
        if os.environ.get('SSBU_ONLINE_REGION_PROBE', '').strip().lower() not in ('0', 'off', 'no', 'false'):
            last = r.by_id(settings.ini_get(gfx, None, 'online_region_last'))
            ms = r.measure()
            at = r.choose(ms, last)
            note('regions: ' + ', '.join('%s %s' % (x[1], '%d ms' % m if m >= 0 else 'no answer') for x, m in zip(r.table, ms)))
            if at != last and max(ms) >= 0:
                settings.ini_set(gfx, None, {'online_region_last': r.table[at][0]})
    return '%s:%d' % (r.table[at][2], r.port), auto, ('Auto (%s)' if auto else '%s') % r.table[at][1]


# ------------------------------------------------------------------------------------------------ what the game is started with
def mastery_file(it):
    return os.path.join(it.build, 'cache', 'mastery.txt')


def write_mastery(it, lines, note):
    """the player's points as the game reads them (runtime/online_mastery.c); none handed over: no file, the game shows "-" """
    try:
        if os.path.exists(mastery_file(it)):
            os.unlink(mastery_file(it))
        if lines is not None:
            os.makedirs(os.path.dirname(mastery_file(it)), exist_ok=True)
            with open(mastery_file(it), 'w', encoding='ascii', newline='\n') as f:
                f.write("# my_opensmash_mastery (from OpenSmash Ultimate's launcher): fighter key, total\n" + ''.join(x + '\n' for x in lines))
    except OSError as e:
        note('mastery: not written (%s)' % e.strerror)


def profile_icon(it, name, tools, note):
    """the player's icon in the save (Core.WriteProfileIcon): the game shows it in its rooms. The icons' numbers are read from the
    game's files once"""
    path, numbers = save.save_file(it.settings.saves()), os.path.join(it.build, 'cache', 'profile_icons.txt')
    try:
        if not os.path.isfile(numbers) and inst.run([tools.python, 'tools/ui/extract_fighter_icons.py', '--arc', os.path.join(it.dump, 'romfs', 'data.arc'),
                                                     '--numbers', numbers], note, env=tools.env(), cwd=it.tree) != 0:
            return note('profile icon: the numbers could not be read')
        with open(numbers, encoding='utf-8') as f:
            n = dict(x.strip().split('=') for x in f if '=' in x).get(name)
        note('profile icon %s: %s' % (name, 'unknown' if n is None else 'set' if save.set_icon(path, int(n)) else 'not set'))
    except (OSError, ValueError) as e:
        note('profile icon: %s' % e)


def game_env(it, pipe, passes, where, auto):
    """Core.Launch's online part: our lobby only, always with rollback; the rooms' straight path is graphics.ini's (rooms_direct, the setting rooms_relay)"""
    t = pipe.current()
    passes.write(t)
    env = dict(SSBU_ONLINE=where, SSBU_ONLINE_REGION_AUTO='1' if auto else '0', SSBU_ONLINE_TICKET=t.text, SSBU_ONLINE_TICKET_FILE=passes.path,
               SSBU_ONLINE_NAME=t.name, SSBU_NICKNAME=t.name, SSBU_ONLINE_CODE='public',
               SSBU_NET_MAXPING=it.settings.get('max_ping').replace('off', '0'),
               SSBU_NET_PING='1' if it.settings.get('ping') == 'true' else '0', SSBU_RB_NET='net',
               SSBU_RB='1')                                    # (hostrt.c: on Linux and macOS rollback is off unless asked for)
    if os.path.isfile(mastery_file(it)):
        env['SSBU_MASTERY_FILE'] = mastery_file(it)
    return env
