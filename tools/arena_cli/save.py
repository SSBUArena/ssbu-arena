"""The player's save, as tools/launcher/arena/BaseSave.cs prepares it: every base-game fighter playable, and (setting
complete_save) what the game gives along the way already given and shown. A copy is kept in <saves>/save-backups first."""
import datetime
import os
import shutil
import struct

SIZE, FORMAT = 0x5B4AF8, 0x1B
FLAGS, BASE_FIGHTERS = 0x53FF40, 74                  # 8 bytes per fighter by save_no: [0] 1 = selectable, [1..3] challenger state
ICON = 0x424080                                      # the player's profile icon, u16 (Core.WriteProfileIcon)
ONLINE, ONLINE_MARKS = 0x424082, (0x482964, 0x55EBE4)  # Options > Online, the page the game asks for once before going online (BaseSave.cs)
ONLINE_NEW, ONLINE_SAVED = bytes.fromhex('00000000000000000000010100000100'), bytes.fromhex('090005242e163f4f3042010000010000')
STARTERS = (0, 1, 2, 3, 5, 6, 7, 8)
MILESTONES, REACHED = 0x54FED8, 0x5506A8             # dated records of 8 bytes, and a "reached" bit each
FIRST_START = [0] + list(range(2, 66))
BOARD = (133, 134)
CHALLENGES, CHALLENGE_COUNT = 0x555BB8, 124
BGM = bytes.fromhex('ffffffffdfffff7cfdfeffebffbfffffbfcbdf8984df7ffffffffffffffffdfffffffffffffffbfffffffffffffffbffffffffffffffa3ea3ff8fefff9ffffffffff0100000000000000'
                    'b0ffbafffeff0b3effff7f00ffffffffffffffffff01b0fffffffff3ff0f8e0ffef7fbe5bfaaaaaaaaaaaaca377f1d53eaff679ce37fffbeefffe5fe25f8f7dfff03')
# (offset, bits to set): songs owned and known, Mii hats and bodies, movies, "how to play" pages (BaseSave.cs says how they were found)
MASKS = [(0x1D0, BGM), (0x5B45DC, BGM), (0x20, bytes.fromhex('ffffffffffffffffff7f')), (0x54, bytes.fromhex('ffffffffffffffffffffffff')),
         (0x30C, bytes.fromhex('ff01')), (0x310, bytes.fromhex('ffffffffffffff0f'))]


def save_file(saves):
    return os.path.join(saves, 'save', 'save_data', 'system_data.bin')


def exists(saves):
    return os.path.isfile(save_file(saves))


def usable(d):
    return len(d) == SIZE and struct.unpack_from('<2I', d) == (SIZE, FORMAT)


def made(saves):
    """the game has committed a save of the known layout, and no commit is in progress (runtime/nnfs.c: save.commit)"""
    try:
        if os.path.exists(os.path.join(saves, 'save.commit')) or os.path.getsize(save_file(saves)) != SIZE:
            return False
        with open(save_file(saves), 'rb') as f:
            return struct.unpack('<2I', f.read(8)) == (SIZE, FORMAT)
    except (OSError, struct.error):
        return False


def record(how, t=None):
    """a milestone's date: bits 0-11 year, 12-15 month, 16-20 day, 21-25 hour, 26-31 minute, 32-37 second, 48-55 how, 63 set"""
    t = t or datetime.datetime.now()
    return t.year | t.month << 12 | t.day << 16 | t.hour << 21 | t.minute << 26 | t.second << 32 | how << 48 | 1 << 63


def milestones(d, which, how):
    """the milestones marked as reached and shown, only where missing; how many"""
    n = 0
    for m in which:
        have = struct.unpack_from('<Q', d, MILESTONES + 8 * m)[0]
        if have and d[REACHED + m // 8] >> m % 8 & 1:
            continue
        if not have:
            struct.pack_into('<Q', d, MILESTONES + 8 * m, record(how))
        d[REACHED + m // 8] |= 1 << m % 8
        n += 1
    return n


def unlock(d):
    """the base-game fighters still locked made playable; how many (0 too for a save in a state not known: never touched)"""
    if any(d[FLAGS + 8 * n] != 1 for n in STARTERS) or any(d[FLAGS + 8 * n] > 1 for n in range(BASE_FIGHTERS)):
        return 0
    locked = [n for n in range(BASE_FIGHTERS) if not d[FLAGS + 8 * n]]
    for n in locked:
        d[FLAGS + 8 * n:FLAGS + 8 * n + 4] = b'\1\0\0\0'
    return len(locked)


def online_options(d):
    """Options > Online as its Save leaves it, in a save where it was never saved (else the first Rooms or Ranked stops there);
    1 when written. SSBU_ARENA_ONLINE_OPTIONS=0: never"""
    if os.environ.get('SSBU_ARENA_ONLINE_OPTIONS') == '0' or any(d[o] for o in ONLINE_MARKS) or d[ONLINE:ONLINE + 16] != ONLINE_NEW:
        return 0
    d[ONLINE:ONLINE + 16] = ONLINE_SAVED
    for o in ONLINE_MARKS:
        d[o] = 1
    return 1


def complete(d):
    """challenges, songs, Mii outfits, movies, help pages given and already shown; how many bits and milestones were missing"""
    ch = bytearray((CHALLENGE_COUNT * 3 + 7) // 8)
    for k in range(CHALLENGE_COUNT):
        for b in (3 * k, 3 * k + 1):
            ch[b // 8] |= 1 << b % 8
    n = 0
    for off, mask in [(CHALLENGES, ch)] + MASKS:
        for i, m in enumerate(mask):
            n += bin(m & ~d[off + i]).count('1')
            d[off + i] |= m
    return n + milestones(d, BOARD, 2)


def set_icon(path, number):
    """the player's profile icon (u16); False for a save that has no profile there yet"""
    if not os.path.isfile(path) or os.path.getsize(path) != SIZE:
        return False
    with open(path, 'r+b') as f:
        f.seek(ICON - 8)
        if not any(f.read(16)):
            return False
        f.seek(ICON)
        f.write(struct.pack('<H', number))
    return True


def prepare(saves, new=False, everything=True):
    """the save made ready before a start of the game (the game must be closed); what was done, for the log ('' = nothing).
    new: the game has just made it, its first-start milestones are marked too"""
    if not made(saves):
        return ''
    path = save_file(saves)
    with open(path, 'rb') as f:
        d = bytearray(f.read())
    if not usable(d):
        return ''
    first, fighters, rest = milestones(d, FIRST_START, 4) if new else 0, unlock(d), complete(d) if everything else 0
    rest += online_options(d)
    if not first + fighters + rest:
        return ''
    backups = os.path.join(saves, 'save-backups')
    os.makedirs(backups, exist_ok=True)
    shutil.copy2(path, os.path.join(backups, 'system_data.bin.before-prepare-' + datetime.datetime.now().strftime('%Y%m%d-%H%M%S')))
    with open(path + '.tmp', 'wb') as f:
        f.write(d)
        f.flush()
        os.fsync(f.fileno())
    os.replace(path + '.tmp', path)
    return 'save: %d fighters unlocked, %d other things given and shown (a copy is in save-backups)' % (fighters, first + rest)
