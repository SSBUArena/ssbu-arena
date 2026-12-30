"""DLC given to OpenSmash Ultimate, as tools/launcher/arena/SharedDlc.cs: at every start of the game the add-on contents in OpenSmash's
dump/modules/aoc.cfg that build/config/dlc.txt has not are added to it (runtime/nnmisc.c aoc_load). Only ids are read, entries are only
added. No setup here ever read them. dlc_off.txt beside the list, as the Windows launcher's "Clear DLC" leaves it: nothing is added.
SSBU_SHARED_DLC=0: off."""
import os
import re

FIRST = 0x01006A800016E000 + 0x1000


def _index(line):
    """an index as the runtime reads it (aoc_parse): decimal, 0x..., or the whole 16-digit id; 0 = none"""
    m = re.match(r'[ \t]*(?:0[xX]([0-9a-fA-F]+)|([0-9a-fA-F]{16})|([0-9]+))[ \t]*(?:#.*)?$', line)
    if not m:
        return 0
    v = int(m[1] or m[2], 16) if m[1] or m[2] else int(m[3])
    if v > 0xfff:
        v -= FIRST
    return v if 0 < v < 0x1000 else 0


def _lines(path):
    with open(path, encoding='utf-8-sig', errors='surrogateescape') as f:
        return f.read().split('\n')


def add(dlc_file, aoc_cfg):
    """adds what OpenSmash's list has and dlc.txt has not; -> how many were added (0 = the file was not touched)"""
    if os.path.exists(os.path.join(os.path.dirname(dlc_file), 'dlc_off.txt')) or not os.path.isfile(aoc_cfg):
        return 0
    ids = (re.match(r'\s*[0-9]+\s+([0-9A-Fa-f]{16})\b', line) for line in _lines(aoc_cfg))
    there = {i for i in (int(m[1], 16) - FIRST for m in ids if m) if 0 < i < 0x1000}
    was = b''
    if os.path.isfile(dlc_file):
        there -= {_index(re.sub(r'^[ \t]*#off ', '', line)) for line in _lines(dlc_file)}      # "#off 0x005": turned off in the game's F1 menu, stays off
        with open(dlc_file, 'rb') as f:
            was = f.read()
    if not there:
        return 0
    end = b'\r\n' if b'\r\n' in was else b'\n'
    new = [] if was else ['# add-on contents owned (index = add-on content id - application id - 0x1000)']
    new += ['0x%03x   # from OpenSmash Ultimate (%016X)' % (i, FIRST + i) for i in sorted(there)]
    os.makedirs(os.path.dirname(dlc_file), exist_ok=True)
    with open(dlc_file + '.tmp', 'wb') as f:                        # the player's own lines byte for byte
        f.write(was + (end if was and not was.endswith(b'\n') else b'') + b''.join(line.encode() + end for line in new))
    os.replace(dlc_file + '.tmp', dlc_file)
    return len(there)


def before_play(dlc_file, opensmash, note):
    """before the game starts; an OpenSmash folder that is gone or cannot be read changes nothing and stops nothing"""
    if not opensmash or os.environ.get('SSBU_SHARED_DLC') == '0':
        return
    try:
        n = add(dlc_file, os.path.join(opensmash, 'dump', 'modules', 'aoc.cfg'))
        if n:
            note("%d add-on contents (DLC) added from OpenSmash Ultimate's list" % n)
    except (OSError, ValueError) as e:
        note("OpenSmash Ultimate's add-on contents were not read: %s" % e)
