#!/usr/bin/env python3
"""tools/arena_cli/online.py (the pass, the regions) and scripts/make_cli_package.py, on every system: no game, no network but
127.0.0.1. python tests/arena_cli_online_test.py"""
import json
import os
import re
import shutil
import socket
import struct
import sys
import tarfile
import tempfile
import threading
import time
import types
import unittest

sys.dont_write_bytecode = True
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [os.path.join(REPO, 'tools', 'arena_cli'), os.path.join(REPO, 'scripts')]
if sys.platform == 'win32':
    sys.modules.setdefault('fcntl', types.ModuleType('fcntl'))                      # (proto.Lock's, not used here)

import arena                                                                        # noqa: E402
import inst                                                                         # noqa: E402
import make_cli_package                                                             # noqa: E402
import online                                                                       # noqa: E402
import proto                                                                        # noqa: E402
import save                                                                         # noqa: E402
import settings                                                                     # noqa: E402

UID = '0123abcd-0000-4000-8000-00000000000%d'


def ticket(secs=3600, who=1, name='Some One', extra=''):
    now = int(time.time())
    return '%s|%s|%d|%d%s.%s' % (UID % who, name, now + secs, now, extra, 'ab' * 32)


class Said:
    """an Out that keeps what is said"""
    def __init__(self):
        self.lines = []

    def note(self, s):
        self.lines.append(s)

    def info(self, msg, **kv):
        self.lines.append(json.dumps(dict(kv, msg=msg)))


class Pass(unittest.TestCase):
    def setUp(self):
        self.said = Said()
        self.pipe = online.Pipe(self.said.note)

    def test_shape(self):
        for good in (ticket(), ticket(extra='|pid=x7'), '%s|A|%d.%s' % (UID % 1, time.time() + 99, 'AB' * 32)):
            self.assertTrue(online.Ticket(good + '\n').usable(), good)
        for bad in ('', 'x', ticket()[:-1], ticket().replace('|Some One|', '| |'), ticket(extra='|a b'), ticket(extra='|x' * 6), ticket(name='a\x07b'),
                    'a|b|c.' + 'ab' * 32):
            self.assertRaises(ValueError, online.Ticket, bad)
        self.assertFalse(online.Ticket(ticket(30)).usable())
        self.assertEqual(repr(online.Ticket(ticket())), '<pass>')
        self.assertEqual(online.scrub('a %s b' % ticket(extra='|pid=1')), 'a <pass> b')

    def test_pipe(self):
        first, newer = ticket(1000), ticket(2000)
        r, w = os.pipe()
        self.pipe.read(r)
        lines = [{'cmd': 'mastery', 'lines': ['mario 12', 'bad;line', 'x' * 300, 5]}, {'cmd': 'avatar', 'name': 'icon_12'}, {'cmd': 'avatar', 'name': '../x'},
                 {'cmd': 'other'}, [], {'cmd': 'ticket', 't': first}]
        os.write(w, ('\n'.join(json.dumps(x) for x in lines) + '\nrubbish\n').encode())
        self.assertTrue(self.pipe.first.wait(5))
        self.assertEqual((self.pipe.mastery, self.pipe.avatar, self.pipe.current().text), (['mario 12'], 'icon_12', first))
        os.write(w, (ticket(3000, 2) + '\n' + ticket(500) + '\n' + newer).encode())  # another player's, an older one, then a newer one without an end
        os.close(w)
        for _ in range(100):
            if self.pipe.ticket.text == newer:
                break
            time.sleep(0.05)
        self.assertEqual(self.pipe.ticket.text, newer)
        self.assertFalse([x for x in self.said.lines if 'abab' in x or UID[:8] in x], 'a pass in the log')

    def test_none(self):
        for text in (None, ticket(60), 'nothing'):
            pipe = online.Pipe(self.said.note)
            if text:
                pipe.line(text)
            with self.assertRaises(proto.Stop) as e:
                pipe.current()
            self.assertEqual(e.exception.code, 56)

    def test_environment(self):
        os.environ[online.ENV] = t = ticket()
        self.pipe.from_environment()
        self.assertEqual((self.pipe.current().text, os.environ.get(online.ENV)), (t, None))

    def test_file(self):
        d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, d)
        p = os.path.join(d, 'cache', 'online_pass.txt')
        f = online.PassFile(p, self.pipe, self.said)

        def read():
            with open(p) as g:
                return g.read()
        first, newer = ticket(500), ticket(5000)
        self.pipe.line(first)
        f.write(self.pipe.current())
        self.assertEqual(read(), first)
        if os.name == 'posix':
            self.assertEqual(os.stat(p).st_mode & 0o777, 0o600)
        self.assertFalse(f.renew()), self.assertFalse(f.renew())                    # (never true: that would end the game)
        self.assertEqual(len([x for x in self.said.lines if 'expiring' in x]), 1)
        self.pipe.line(newer)
        self.assertFalse(f.renew())
        self.assertEqual(read(), newer)
        self.assertTrue([x for x in self.said.lines if '"renewed": true' in x])
        f.remove()
        self.assertEqual(os.listdir(os.path.dirname(p)), [])


class Lobby(threading.Thread):
    """answers a join without a pass as the lobby does (REJECT; accept: WELCOME), late by `delay`"""
    def __init__(self, delay=0.0, accept=False):
        super().__init__(daemon=True)
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(('127.0.0.1', 0))
        self.delay, self.accept, self.got = delay, accept, []
        self.start()

    def run(self):
        while True:
            try:
                b, at = self.s.recvfrom(512)
            except OSError:
                return
            self.got.append(b)
            if b[3] == 1:
                time.sleep(self.delay)
                self.s.sendto(b'SU\1' + (b'\2' if self.accept else b'\3') + b[4:12] + b'\0\0\0\0' + b'cookie!!', at)


class Region(unittest.TestCase):
    def setUp(self):
        self.r = online.Regions(REPO)

    def test_same_as_the_launcher(self):
        with open(os.path.join(REPO, 'tools', 'launcher', 'arena', 'Regions.cs'), encoding='utf-8-sig') as f:
            t = f.read()
        self.assertGreaterEqual(len(self.r.table), 3)
        for rid, name, host in self.r.table:
            self.assertIn('"%s"' % rid, t), self.assertIn('"%s"' % name, t), self.assertIn('"%s"' % host, t)
        self.assertIn(str(self.r.port), t)
        self.assertEqual([x[0] for x in self.r.table], [c[0] for c in settings.BY_ID['region']['choices'] if c[0] != 'auto'])

    def test_choose(self):
        n = len(self.r.table)
        ms = lambda *a: list(a) + [-1] * (n - len(a))                                # noqa: E731
        self.assertEqual(self.r.choose(ms(), -1), 0)
        self.assertEqual(self.r.choose(ms(), 2), 2)
        self.assertEqual(self.r.choose(ms(50, 30), -1), 1)
        self.assertEqual(self.r.choose(ms(50, 30), 0), 1)
        self.assertEqual(self.r.choose(ms(30 + self.r.keep, 30), 0), 0)
        self.assertEqual(self.r.choose(ms(50, 30), 2), 1)

    def test_measure(self):
        near, far, open_ = Lobby(), Lobby(0.05), Lobby(accept=True)
        for x in (near, far, open_):
            self.addCleanup(x.s.close)
        self.r.table = [('far', 'Far', ''), ('near', 'Near', ''), ('open', 'Open', ''), ('gone', 'Gone', '')]
        self.r.look_up = lambda: [far.s.getsockname(), near.s.getsockname(), open_.s.getsockname(), None]
        ms = self.r.measure()
        self.assertTrue(ms[0] >= 30 > ms[1] >= 0 and ms[2] >= 0 and ms[3] == -1, ms)
        self.assertEqual((len(near.got), len(near.got[0])), (self.r.samples, struct.calcsize('<4sQ32s32s40s7x2sH')))
        time.sleep(0.1)
        self.assertIn(b'SU\1\7cookie!!', open_.got)

    def test_server(self):
        d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, d)
        st, said, old = settings.Settings(os.path.join(d, 'config'), os.path.join(d, 'saves')), Said(), online.Regions.measure
        os.makedirs(os.path.join(d, 'config'))
        self.addCleanup(setattr, online.Regions, 'measure', old)
        online.Regions.measure = lambda self: [90, 20] + [-1] * (len(self.table) - 2)
        for k in ('SSBU_ONLINE_SERVER', 'SSBU_ONLINE_REGION', 'SSBU_ONLINE_REGION_PROBE'):
            os.environ.pop(k, None)
        table = self.r.table
        self.assertEqual(online.server(REPO, st, said.note), ('%s:%d' % (table[1][2], self.r.port), True, 'Auto (%s)' % table[1][1]))
        self.assertEqual(settings.ini_get(st.path(settings.GFX), None, 'online_region_last'), table[1][0])
        self.assertFalse([x for x in said.lines if any(h in x for _i, _n, h in table)], 'an address in the log')
        st.set('region', table[2][0])
        self.assertEqual(online.server(REPO, st, said.note)[:2], ('%s:%d' % (table[2][2], self.r.port), False))
        os.environ['SSBU_ONLINE_SERVER'] = 'nowhere'
        self.addCleanup(os.environ.pop, 'SSBU_ONLINE_SERVER')
        self.assertRaises(proto.Stop, online.server, REPO, st, said.note)


class Play(unittest.TestCase):
    """arena.py --play, all but the game: what it is started with, and that the pass is nowhere else"""
    def setUp(self):
        self.d = d = os.path.realpath(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, d)
        for p in ('data/config', 'build/cache', 'build/work', 'logs'):
            os.makedirs(os.path.join(d, *p.split('/')))
        self.online, self.game, self.r = True, self.plays, None
        it = types.SimpleNamespace(
            root=d, tree=REPO, build=os.path.join(d, 'build'), dump=d, work=d, exe=os.path.join(d, 'build', 'work', 'ssbu_native'), mark={}, info={'version': '1.0', 'commit': 'c'},
            settings=settings.Settings(os.path.join(d, 'data', 'config'), os.path.join(d, 'data', 'saves')), path=lambda *p: os.path.join(d, *p),
            has_online=lambda: self.online, check_files=lambda: [], menu_missing=lambda: False, menu_other_language=lambda: False, link=lambda name: d, shaders_ready=lambda: True, shaders_state=lambda: 'ready', make_save=lambda note: True,
            game_env=lambda show, **more: dict(os.environ, **more), start=lambda env, line, **how: self.game(env, line, **how))
        self.it, self.kirby = it, os.path.join(d, 'loading_kirby.png')            # (work is d here)
        with open(self.kirby, 'wb') as f:
            f.write(b'picture')
        for m, n, v in ((arena, 'installed', lambda: it), (arena, 'alone', lambda *a: []), (inst, 'lock', lambda n: types.SimpleNamespace(held=lambda: False)),
                        (arena.setup_run.shared, 'status', lambda d: None), (online.Regions, 'measure', lambda s: [5] + [-1] * (len(s.table) - 1)),
                        (os, 'uname', lambda: types.SimpleNamespace(release='1')), (settings.Settings, 'before_play', lambda s: None)):
            had = hasattr(m, n)
            self.addCleanup(setattr, m, n, getattr(m, n)) if had else self.addCleanup(delattr, m, n)
            setattr(m, n, v)
        self.env = None

    def plays(self, env, line, tied, until, started):
        self.env = env
        started(7)
        if until:
            with open(env['SSBU_ONLINE_TICKET_FILE']) as f:
                self.in_file = f.read()
            self.write(json.dumps({'cmd': 'ticket', 't': self.newer}) + '\n')
            for _ in range(100):
                self.assertFalse(until())
                with open(env['SSBU_ONLINE_TICKET_FILE']) as f:
                    if f.read() == self.newer:
                        break
                time.sleep(0.02)
            else:
                self.fail('not renewed')
        line('the game says ' + env.get('SSBU_ONLINE_TICKET', 'nothing'))
        return self.code

    def run_play(self, *args, stdin=None, code=0):
        import io
        self.code, self.first, self.newer = code, ticket(900), ticket(4000)
        r, w = os.pipe()
        self.write = lambda s: os.write(w, s.encode())
        old, stdout, sys.stdout = online.Pipe.read, sys.stdout, io.StringIO()
        online.Pipe.read = lambda p, fd=r: old(p, fd)
        if stdin is not None:
            self.write(stdin.replace('FIRST', self.first))
        out = proto.Out(2)
        try:
            try:
                ret = arena.play(arena.parse(['--play'] + list(args)), out)
            except proto.Stop as e:
                ret = out.error(e.code, str(e), **e.kv)
            self.text = sys.stdout.getvalue()
        finally:
            sys.stdout, online.Pipe.read = stdout, old
            out.close(), os.close(w)
        with open(os.path.join(self.d, 'logs', 'os_play.log'), encoding='utf-8') as f:
            self.log = f.read()
        return ret, [json.loads(x) for x in self.text.splitlines()]

    def test_online(self):
        ret, lines = self.run_play('--ticket-stdin', stdin='{"cmd":"mastery","lines":["mario 7"]}\n{"cmd":"ticket","t":"FIRST"}\n')
        self.assertEqual((ret, lines[-1]['result'], self.in_file), (0, 'played', self.first), lines)
        e = self.env
        self.assertEqual([e.get('SSBU_' + n) for n in ('ONLINE_TICKET', 'ONLINE_NAME', 'ONLINE_CODE', 'ONLINE_DIRECT', 'RB_NET', 'RB', 'ONLINE_REGION_AUTO')],
                         [self.first, 'Some One', 'public', None, 'net', '1', '1'])      # ONLINE_DIRECT: graphics.ini rooms_direct decides
        self.assertRegex(e['SSBU_ONLINE'], r'^[a-z0-9.-]+:39010$')
        with open(e['SSBU_MASTERY_FILE']) as f:
            self.assertIn('\nmario 7\n', f.read())
        self.assertFalse(os.path.exists(e['SSBU_ONLINE_TICKET_FILE']))
        self.assertTrue([x for x in lines if x['ev'] == 'play' and x['state'] == 'game_started' and x['online']])
        self.assertTrue([x for x in lines if x.get('renewed')])
        for t in (self.text, self.log):
            self.assertNotIn('abab', t)
            self.assertNotIn(e['SSBU_ONLINE'].split(':')[0], t)

    def test_missing_loading_picture(self):
        """Kirby of the loading screen taken away, or never made: made before the game starts. A site that does not answer holds the game back
        for ANSWER seconds and is not asked again by Play that day; Check and the updates ask it every time"""
        asked = []

        def run(cmd, line, until=None, **how):
            asked.append(cmd[cmd.index('--timeout') + 1])
            line('Kirby loading animation: asking')
            t = time.time()
            while not self.online_now and not until():
                self.assertLess(time.time() - t, 3)
                time.sleep(0.01)
            if self.online_now:
                line('Kirby loading animation: answered')
                with open(os.path.join(cmd[cmd.index('--out') + 1], 'loading_kirby.png'), 'wb') as f:
                    f.write(b'made')
            return 0
        self.addCleanup(setattr, inst, 'run', inst.run)
        inst.run, there, plays = run, [], self.game
        self.game = lambda *a, **k: (there.append(os.path.isfile(self.kirby)), plays(*a, **k))[1]
        P = arena.setup_run.LoadingPicture
        self.addCleanup(setattr, P, 'ANSWER', P.ANSWER)
        P.ANSWER, tried = 0.2, os.path.join(self.d, 'build', 'cache', 'loading_tried.txt')

        def play(online_now, gone=False):
            self.online_now = online_now
            if gone:
                os.remove(self.kirby)
            t = time.time()
            self.assertEqual(self.run_play('--offline')[0], 0)
            self.assertLess(time.time() - t, 2)
            return there[-1], len(asked)
        self.assertEqual(play(True, True), (True, 1))
        self.assertFalse(os.path.exists(tried))
        self.assertEqual(play(False, True), (False, 2))
        self.assertEqual(play(True), (False, 2))                                   # the same day: not asked
        with open(tried, 'w') as f:
            f.write('2026-01-01')                                                  # another day
        self.assertEqual(play(False), (False, 3))
        with P(self.it, arena.setup_run.Tools(self.it, None), print, 0):           # Check, an update: always, with their own time
            self.online_now = True
        self.assertTrue(os.path.isfile(self.kirby))
        self.assertEqual(asked, ['5', '5', '5', '10'])

    def test_rooms_relay(self):
        """no answer yet: relayed and "asked": false; the first answer is written whatever it is"""
        s, gfx = self.it.settings, self.it.settings.path(settings.GFX)
        row = lambda: next(i for g in s.groups() for i in g['items'] if i['id'] == 'rooms_relay')
        settings.ini_set(gfx, None, {'online_direct': 'on'})              # an older menu's key: not an answer
        self.assertEqual((row()['value'], row()['asked'], s.unasked('rooms_relay'), s.unasked('ping')), (True, False, True, False))
        s.set('rooms_relay', 'true')
        self.assertEqual((settings.ini_get(gfx, None, 'rooms_direct'), row()['value'], row()['asked']), ('off', True, True))
        s.set('rooms_relay', 'false')
        self.assertEqual((settings.ini_get(gfx, None, 'rooms_direct'), row()['value'], row()['asked']), ('on', False, True))

    def test_crash(self):
        self.it.settings.set('crash_reports', 'true')
        ret, lines = self.run_play('--ticket-stdin', stdin='FIRST\n', code=139)
        rep = next(x for x in lines if x['ev'] == 'crash_report')
        self.assertEqual((ret, rep['kind'], rep['exit_code'], rep['send']), (0, 'exit', 139, True))
        with open(rep['crash_file']) as f:
            self.assertIn('exit code 139', f.read())
        with open(rep['log_file']) as f:
            self.assertIn('the game says <pass>', f.read())

    def test_refused(self):
        self.assertEqual(self.run_play()[0], 56)
        self.assertEqual(self.run_play('--ticket-stdin', stdin='rubbish\n')[0], 56)
        self.online = False
        self.assertEqual(self.run_play('--ticket-stdin', stdin='FIRST\n')[0], 50)
        self.assertIsNone(self.env)

    def test_offline(self):
        os.environ[online.ENV] = ticket()
        ret, lines = self.run_play('--offline')
        self.assertEqual((ret, lines[-1]['result']), (0, 'played'))
        self.assertFalse([k for k in self.env if 'TICKET' in k])

    def test_dlc(self):
        """DLC given to OpenSmash Ultimate: in Arena's list when the game starts"""
        cfg, dlc = os.path.join(self.d, 'os', 'dump', 'modules', 'aoc.cfg'), os.path.join(self.d, 'data', 'config', 'dlc.txt')
        os.makedirs(os.path.dirname(cfg))
        with open(cfg, 'w') as f:
            f.write('16 01006A800016F010 v1\n')
        self.it.mark = {'shared_from': os.path.join(self.d, 'os')}
        there, plays = [], self.game
        self.game = lambda *a, **k: (there.append(os.path.isfile(dlc)), plays(*a, **k))[1]
        self.assertEqual(self.run_play('--offline')[0], 0)
        with open(dlc) as f:
            self.assertRegex(f.read(), r'\n0x010   # from OpenSmash Ultimate \(01006A800016F010\)\n$')
        self.assertEqual((there, '1 add-on contents (DLC) added' in self.log), ([True], True))


class Rest(unittest.TestCase):
    def test_icon(self):
        with open(os.path.join(REPO, 'tools', 'launcher', 'arena', 'Core.cs'), encoding='utf-8-sig') as f:
            m = re.search(r'SaveSize = (\d+), SaveProfileIcon = (0x\w+)', f.read())
        self.assertEqual((int(m[1]), int(m[2], 16)), (save.SIZE, save.ICON))
        d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, d)
        p = os.path.join(d, 'system_data.bin')
        self.assertFalse(save.set_icon(p, 1))
        with open(p, 'wb') as f:
            f.write(bytes(save.SIZE))
        self.assertFalse(save.set_icon(p, 300))
        with open(p, 'r+b') as f:
            f.seek(save.ICON + 4), f.write(b'\1')
        self.assertTrue(save.set_icon(p, 300))
        with open(p, 'rb') as f:
            d = f.read()
        self.assertEqual((len(d), struct.unpack_from('<H', d, save.ICON)[0], sum(1 for x in d if x)), (save.SIZE, 300, 3))

    def test_package(self):
        d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, d)
        (path,), cli = make_cli_package.make(d, 'HEAD', {'macos': None})
        self.assertEqual((list(cli), cli['macos']['file']), (['macos'], os.path.basename(path)))
        with tarfile.open(path) as t:
            commit = json.load(t.extractfile('version.json'))['commit']
            text = t.extractfile('scripts/linux/install_deps.sh').read()
            self.assertTrue(t.getmember('scripts/linux/install_deps.sh').mode & 0o100)
        self.assertRegex(commit, '^[0-9a-f]{40}$')
        self.assertNotIn(b'\r', text)


if __name__ == '__main__':
    unittest.main()
