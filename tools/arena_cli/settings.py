"""SSBU Arena's settings for --settings-get / --settings-set and the start of the game, on Linux and macOS: the same files and
values as the Windows launcher (tools/launcher/arena/Core.cs, OsSettings.cs): config/launcher.ini, graphics.ini, controllers.ini.
settings.json is the list the launcher shows (OsSettingsSchema.cs; test_arena_cli.py compares the two)."""
import hashlib
import json
import math
import os
import re

import host

HERE = os.path.dirname(os.path.abspath(__file__))
GROUPS = (('online', 'Online'), ('replays', 'Replays'), ('video', 'Video'), ('audio', 'Audio'), ('controllers', 'Controllers'),
          ('saves', 'Saves'), ('files', 'Game files'), ('more', 'More'))
FILES = ('launcher.ini', 'graphics.ini', 'controllers.ini')
LAUNCHER, GFX, PAD = FILES
# not on these systems: pages of the Windows program's window, the Microsoft Store codecs (FFmpeg plays the movies)
LEFT_OUT = {'controls', 'replays_page', 'bench_page', 'help_page', 'install_codecs'}
with open(os.path.join(HERE, 'settings.json'), encoding='utf-8') as _f:
    ALL = json.load(_f)
SCHEMA = [d for d in ALL if d['id'] not in LEFT_OUT]
BY_ID = {d['id']: d for d in SCHEMA}

ON_OFF = {'true': 'on', 'false': 'off'}
OFF_ON = {'true': 'off', 'false': 'on'}
# id -> (file, section, key, value without the key, {value: text in the file} or None: as it is, 'pct': hundredths)
WHERE = {
    'crash_reports': (LAUNCHER, None, 'crash_reports', 'true', ON_OFF),
    'record_ranked': (LAUNCHER, None, 'replay_matchmaking', 'true', ON_OFF),
    'record_rooms': (LAUNCHER, None, 'replay_ldn', 'true', ON_OFF),
    'record_arena': (LAUNCHER, None, 'replay_arena', 'true', ON_OFF),
    'record_local': (LAUNCHER, None, 'replay_local', 'true', ON_OFF),
    'stage_bg': (LAUNCHER, None, 'stage_bg', 'original', {'original': 'original', 'black': 'off', 'custom': 'custom'}),
    'shader_load': (LAUNCHER, None, 'shader_load', 'auto', None),
    'gc_switch': (LAUNCHER, None, 'gc_switch', 'false', ON_OFF),
    'complete_save': (LAUNCHER, None, 'complete_save', 'true', ON_OFF),
    'region': (GFX, None, 'online_region', 'auto', None),
    'ping': (GFX, None, 'ping_overlay', 'true', ON_OFF),
    'max_ping': (GFX, None, 'max_ping', 'off', None),
    'rooms_relay': (GFX, None, 'rooms_direct', 'true', OFF_ON),        # "Always use the relay": runtime/net_relay.c; no key: not asked yet
    'window': (GFX, None, 'window', 'windowed', None),
    'aspect': (GFX, None, 'aspect', 'keep', None),
    'shader_wait': (GFX, None, 'shader_wait', 'auto', None),
    'fps': (GFX, None, 'stats_overlay', 'false', ON_OFF),
    'volume': (GFX, None, 'volume', '100', None),
    'keyboard': (PAD, 'keyboard', 'player', 'auto', None),
    'deadzone': (PAD, 'general', 'deadzone', '10', 'pct'),
    'outer_zone': (PAD, 'general', 'outer_zone', '98', 'pct'),
    'trigger_threshold': (PAD, 'general', 'trigger_threshold', '33', 'pct'),
    'rumble': (PAD, 'general', 'rumble', 'true', ON_OFF),
    'rumble_strength': (PAD, 'general', 'rumble_strength', '100', 'pct'),
}
WHERE.update({'invert_' + a: (PAD, 'general', 'invert.' + a.upper(), 'false', ON_OFF) for a in ('lx', 'ly', 'rx', 'ry')})


def read_lines(path):
    try:
        with open(path, encoding='utf-8-sig', errors='surrogateescape') as f:
            return f.read().splitlines()
    except FileNotFoundError:
        return []


def ini_get(path, section, key):
    """the key's text, or None. section None: the first of that name anywhere, as the launcher reads those two files"""
    here = section is None
    for line in read_lines(path):
        m = re.match(r'\s*\[(.+?)\]\s*$', line)
        if m and section is not None:
            here = m[1].strip().lower() == section
        elif here:
            m = re.match(r'\s*([A-Za-z0-9_.]+)\s*=(.*)$', line)
            if m and m[1].lower() == key.lower():
                return m[2].strip()
    return None


def ini_set(path, section, values):
    """these keys written in place, every other line as it was; new ones at the end of their section (Core.SetIniValues)"""
    out, left = [], {k.lower(): (k, v) for k, v in values.items()}
    try:                                                           # the game writes these files with Windows' line ends
        with open(path, 'rb') as f:
            end = '\r\n' if b'\r\n' in f.read() else '\n'
    except OSError:
        end = '\n'
    here = seen = section is None

    def rest():
        out.extend('%s = %s' % kv for kv in left.values())
        left.clear()
    for line in read_lines(path):
        m = re.match(r'\s*\[(.+?)\]\s*$', line)
        if m and section is not None:
            if here:
                rest()
            here = m[1].strip().lower() == section
            seen = seen or here
        elif here and not re.match(r'\s*[#;]', line):
            m = re.match(r'\s*([A-Za-z0-9_.]+)\s*=', line)
            if m and m[1].lower() in left:
                out.append('%s = %s' % (m[1], left.pop(m[1].lower())[1]))
                continue
        out.append(line)
    if left:
        if not seen:
            out += ['', '[%s]' % section]
        rest()
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + '.tmp', 'w', encoding='utf-8', errors='surrogateescape', newline='') as f:
        f.write(end.join(out) + end)
    os.replace(path + '.tmp', path)


class Settings:
    def __init__(self, cfg, default_saves):
        self.cfg, self.default_saves = cfg, default_saves

    def path(self, name):
        return os.path.join(self.cfg, name)

    def rev(self):
        h = hashlib.sha256()
        for n in FILES:
            try:
                with open(self.path(n), 'rb') as f:
                    h.update(f.read())
            except OSError:
                pass
            h.update(b'\0')
        return h.hexdigest()[:16]

    def saves(self):
        s = ini_get(self.path(LAUNCHER), None, 'saves')
        return s if s and os.path.isabs(s) else self.default_saves

    def get(self, sid):
        """the value as text ('true' / 'false', a choice, a whole number)"""
        if sid == 'input_delay':
            return 'auto'
        if sid == 'saves_folder':
            return self.saves()
        if sid == 'window_size':
            w, h = (ini_get(self.path(GFX), None, k) for k in ('width', 'height'))
            return '%sx%s' % (w, h) if w and h else '1280x720'
        if sid == 'complete_save' and ini_get(self.path(LAUNCHER), None, 'complete_save_choice') != '1':
            return 'true'                                          # on until the player chose
        name, section, key, default, texts = WHERE[sid]
        t = ini_get(self.path(name), section, key)
        if t is None and sid == 'ping':                            # an older file: the launcher's own key
            t = ini_get(self.path(LAUNCHER), None, 'ping')
        if t is None:
            return default
        t = t.lower()
        if texts == 'pct':
            try:
                v = round(float(t) * 100)
            except (ValueError, OverflowError):
                return default
            return str(max(BY_ID[sid]['min'], min(BY_ID[sid]['max'], v)))
        if texts is ON_OFF:
            return 'true' if t in ('on', '1', 'true', 'yes') else 'false' if t in ('off', '0', 'false', 'no') else default
        if texts:
            return next((v for v, x in texts.items() if x == t), default)
        d = BY_ID[sid]
        if d['type'] == 'choice':
            return next((c[0] for c in d['choices'] if c[0] == t), default)
        try:
            return str(max(d['min'], min(d['max'], int(t))))       # (volume = auto: the default)
        except ValueError:
            return default

    def unasked(self, sid):
        """the player was not told yet about direct rooms: relayed until the first answer, which is written whatever it is"""
        return sid == 'rooms_relay' and ini_get(self.path(GFX), None, 'rooms_direct') is None

    def set(self, sid, value):
        if sid == 'input_delay':
            return
        if sid == 'window_size':
            w, h = value.split('x')
            ini_set(self.path(GFX), None, {'width': w, 'height': h})
            return
        name, section, key, _default, texts = WHERE[sid]
        text = '%.2f' % (int(value) / 100) if texts == 'pct' else texts[value] if texts else value
        ini_set(self.path(name), section, {key: text})
        if sid == 'complete_save':
            ini_set(self.path(name), section, {'complete_save_choice': '1'})
        if sid == 'ping':
            ini_set(self.path(LAUNCHER), None, {'ping': text})

    def shader_load(self):
        """what graphics.ini gets: automatic = the match's shaders only on a computer with 16 GB of RAM or less (Core.ShaderLoadValue)"""
        v = self.get('shader_load')
        return v if v != 'auto' else 'start' if host.ram_bytes() > 16 << 30 else 'loading'

    def before_play(self):
        """the keys the launcher writes before every start"""
        have = ini_get(self.path(GFX), None, 'shader_load')
        want = {'shader_load': self.shader_load(), 'latency': 'normal'}
        if have != want['shader_load'] or ini_get(self.path(GFX), None, 'latency') != 'normal':
            ini_set(self.path(GFX), None, want)

    def typed(self, d):
        v = self.get(d['id'])
        return v == 'true' if d['type'] == 'bool' else int(v) if d['type'] == 'slider' else v

    def groups(self):
        out = []
        for gid, title in GROUPS:
            items = []
            for d in SCHEMA:
                if d['group'] != gid:
                    continue
                it = {'id': d['id'], 'label': d['label'], 'type': d['type']}
                if d['type'] != 'action':
                    it['value'] = self.typed(d)
                if d['type'] == 'choice':
                    it['choices'] = [list(c) for c in d['choices']]
                    if d['id'] == 'window_size' and it['value'] not in [c[0] for c in it['choices']]:
                        it['choices'].append([it['value'], it['value'] + ' (set in the game)'])
                for k in ('min', 'max', 'step', 'unit', 'action'):
                    if k in d:
                        it[k] = d[k]
                it.update(help=d['help'], applies=d.get('applies'), shared_with_opensmash=d.get('shared'))
                if d['id'] == 'rooms_relay':
                    it['asked'] = not self.unasked(d['id'])
                items.append(it)
            if items:
                out.append({'id': gid, 'title': title, 'items': items})
        return out


def normalize(d, raw):
    """(the value as text, None) or (None, why not) (OsSettingsSchema.Normalize)"""
    if d is None:
        return None, 'unknown'
    if d['type'] == 'bool':
        t = str(raw).strip().lower() if isinstance(raw, (bool, int, str)) else ''
        v = {'true': 'true', 'on': 'true', '1': 'true', 'false': 'false', 'off': 'false', '0': 'false'}.get(t)
        return (v, None) if v else (None, 'not_a_bool')
    if d['type'] == 'choice':
        t = str(raw).strip().lower() if isinstance(raw, (str, int)) and not isinstance(raw, bool) else None
        v = next((c[0] for c in d['choices'] if c[0].lower() == t), None)
        return (v, None) if v else (None, 'not_a_choice')
    if d['type'] == 'slider':
        try:
            if isinstance(raw, bool) or not isinstance(raw, (int, float, str)):
                raise ValueError
            v = float(raw)
        except ValueError:
            return None, 'not_a_number'
        if not d['min'] <= v <= d['max']:                          # (a NaN too)
            return None, 'out_of_range'
        step = max(1, d['step'])
        return str(min(d['max'], d['min'] + math.floor((v - d['min']) / step + 0.5) * step)), None
    return None, 'read_only'
