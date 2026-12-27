"""Shared game data: use the game data of an OpenSmash Ultimate install on this PC instead of a second copy (installer tool).

A player who has both SSBU Arena and OpenSmash Ultimate kept the game's data twice: OpenSmash's dump\\modules (the
decrypted base NCA + the 13.0.5 update's own bytes, ~17 GB, read through a layer map) and Arena's dump\\romfs\\data.arc
(~16.4 GB, the same archive as a plain file). With sharing on, Arena keeps no data.arc of its own: it writes a LINKED
archive, romfs\\data.arcl (tools/nro/arc_file.py says the format), that says where each byte of data.arc lies in
OpenSmash's files. The runtime (runtime/arcpack.c) and the tools read through it. Nothing is written in OpenSmash's folder.

What Arena makes in its own folder (<build>\\dump_shared, about 90 MB):
    exefs\\            a COPY of OpenSmash's dump\\exefs (5 files, ~50 MB; a copy, so an OpenSmash update cannot change it)
    romfs\\data.arcl   the map (a few hundred KB) + the size and date of each OpenSmash file it reads
    romfs\\.nrr\\      the RomFS's .nrr files, copied out of the image (14 files, 4 KB each)
    sysdata\\fonts\\   the system fonts, decoded from OpenSmash's .bfttf files
    shared_from.json  where it came from and what was checked

Checks before anything is used (any failure: nothing is made, the normal install goes on):
    - the folder is an OpenSmash install (tools\\install_windowsmash.ps1, dump\\modules) and its game data is the vanilla
      cfg (romfs_vanilla.cfg, never a mods map) in the layered form
    - read in place from the player's own encrypted file (OpenSmash's "Save disk space": dump\\modules\\romfs.crypt lists the
      encrypted bytes): read through it, decrypted as read (tools/nro/arc_file.py); nothing decrypted is written
    - the layer map lies inside that OpenSmash folder; (0.2.85) the files it names (the base / update NCAs) may lie outside it
      too (OpenSmash's layered cfg can name the NCAs in an emulator's NAND, e.g. ...\\user\\nand\\user\\Contents\\registered\\
      <id>.nca): each one must be a regular file on a local drive, no link / junction / reparse point anywhere on its path, no
      device or network path; it is only ever opened for reading and the layer map checks it as the inside ones
    - (SSBU_SHARED_UNVERIFIED=refuse, or SSBU_SHARED_STRICT=0) the update's blocks were all confirmed by OpenSmash's installer
      (romfs.unverified.txt absent or empty). By default that file alone is no reason to refuse: OpenSmash's installer goes on
      with it ("the install goes on": a merged base, what most players have), and the data.arc checks below say whether the bytes
      Arena reads are right; with it, make() reads all of data.arc once (--full) whatever SSBU_SHARED_VERIFY says
    - main in its exefs is a game build Arena handles (scripts/setup.py GAME_BUILDS: OpenSmash is 13.0.5)
    - data.arc read through the map is whole (its header and file-system table) and has the size of that build's data.arc
    - (SSBU_SHARED_STRICT, default on) the cfg is one of the two forms Arena knows (layered with an SSBUROM1 map, or plain:
      one decrypted file and the RomFS offset in it), and data.arc read through the map is that build's own: its header and
      file-system table and 65 pieces of 64 KB have the recorded SHA-256 (ARC_TABLE_SHA256, ARC_SAMPLE_SHA256); the map as
      written is read back the runtime's way and checked the same; shared_from.json "checks": 2 (the runtime and the launcher
      refuse a link without it: one made by 0.2.64 is checked and made again). A RomFS that cannot be read as such is "not
      usable", never an error. SSBU_SHARED_STRICT=0: the checks of 0.2.64 only.
    - with --full (the installer's default when strict; SSBU_SHARED_VERIFY=quick skips it): every byte of data.arc is read once
      through the map and must have the build's SHA-256 (ARC_SHA256; recorded in shared_from.json)

    python scripts/shared_gamedata.py find                      the OpenSmash installs this PC remembers
    python scripts/shared_gamedata.py check <opensmash folder>  the checks above, nothing written
    python scripts/shared_gamedata.py make <opensmash folder> <out folder> [--full]
    python scripts/shared_gamedata.py status <dump folder>      a linked dump still usable? (exit 1 if not)
    python scripts/shared_gamedata.py relink <build folder> [<opensmash folder>]   make <build>\\dump_shared again (JSON line)
"""
import bisect
import hashlib
import json
import os
import shutil
import stat
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import game_move  # noqa: E402
sys.path.insert(0, os.path.join(REPO, 'tools', 'nro'))
import arc_file  # noqa: E402

GAME_BUILDS = {0x39c7a90: '13.0.2', 0x39c7e90: '13.0.4', 0x39c8440: '13.0.5'}     # scripts/setup.py (main's code size)
ARC_SIZES = {'13.0.4': 17600869448, '13.0.5': 17600880952}                       # data.arc of each build, bytes
# SHA-256 of a whole data.arc (--full): 13.0.5's measured 2026-11-23 through the link to an OpenSmash install whose update
# blocks OpenSmash's installer had all confirmed (no romfs.unverified.txt); it differs from 13.0.4's data.arc in 13.6 MB
ARC_SHA256 = {'13.0.5': 'ae9ebecfc570933cd4d2d85595b231de59ba1c9d2990e8eb07a5ec421da03a14',
              '13.0.4': 'ef615e671e1d4907f0a707f2eb13e3cb0c8539c4e67ac51c89ef547c22b82995'}     # (13.0.4: a dump made by the installer)
LAYER_MAGIC = b'SSBUROM1'
LAYER_ZERO = 0xFFFFFFFF

# (fix/shared-install) SSBU_SHARED_STRICT (default 1; 0 = the checks of 0.2.64 only): before anything is linked, the game data
# read through the other install must BE the data.arc of the game build its exefs says, not only have its size:
#   - ARC_TABLE_SHA256: SHA-256 of data.arc's header (0x38 bytes) + its whole file-system table (~13 MB)
#   - ARC_SAMPLE_SHA256: SHA-256 of ARC_SAMPLES pieces of 64 KB spread evenly over data.arc (arc_samples; ~4 MB read)
# Hashes only (nothing of the game). Measured 2026-11-23: 13.0.5 through the link to an OpenSmash install whose data.arc as a
# whole has ARC_SHA256's hash, 13.0.4 on a dump made by the installer. A build missing here is not linked when strict.
# A layout of OpenSmash's that Arena does not know (another cfg form, a layer map of another version, game data read from an
# encrypted file, a map that pieces the data together wrongly) then gives a clear "not shared" instead of a game reading
# wrong bytes. STRICT also makes the check pick romfs.cfg (the data the game reads) over romfs_vanilla.cfg unless romfs.cfg
# names a mods map, and reads the plain form of romfs.cfg (one decrypted file: a game dumped with its update merged in).
CHECKS_VERSION = 2              # shared_from.json 'checks': a link made with fewer checks is checked again (SharedData.cs)
ARC_TABLE_SHA256 = {'13.0.4': '9a6d6f5795f4ee5142412019be4373db199b253d452c70ad1fdccb7807a8251b',
                    '13.0.5': '55c762af22dc5a922f0f464cdb0b19a18f0f72c290cac1977bf4a3bb5620081e'}
ARC_SAMPLES = 64
ARC_SAMPLE_SHA256 = {'13.0.4': '4b8a47ae3e7bd590e5de9c99a0d1513eedf73ca765f66248ffcb2d14083321c2',
                     '13.0.5': 'c8fc72769283e7d769605899691af176606d08cf6e8c5954f9b6f933c5e4c26b'}


def strict():
    return os.environ.get('SSBU_SHARED_STRICT', '1').strip() != '0'


# (fix/launcher-0277) SSBU_SHARED_UNVERIFIED: 'check' (default) or 'refuse' (as 0.2.76). OpenSmash writes
# dump\modules\romfs.unverified.txt when some 16 KB blocks of its updated RomFS could not be confirmed against the update's hashes,
# and goes on (tools/update.py: a warning, not an error); the blocks may be padding or files other than data.arc. 0.2.76 refused
# any such install (4 reports, 3 players, who then had no game data of their own). Now the marker is logged and the data.arc checks
# decide: when strict, the fingerprint (header + file table + samples) in check() and the SHA-256 of every byte in make(), forced
# on with the marker. Without strict (SSBU_SHARED_STRICT=0) nothing else proves the data: refused as before.
def unverified_refused():
    return os.environ.get('SSBU_SHARED_UNVERIFIED', 'check').strip().lower() == 'refuse' or not strict()


def unverified_blocks(root):
    """the blocks romfs.unverified.txt lists (lines that start with a digit, as OpenSmash's runtime counts them), 0 without it"""
    unv = os.path.join(root, 'dump', 'modules', 'romfs.unverified.txt')
    if not os.path.isfile(unv):
        return 0
    with open(unv, encoding='utf-8', errors='replace') as f:
        return sum(1 for l in f if l[:1].isdigit())


class NotUsable(Exception):
    pass


# (fix/0281) the refusal that is not Arena's to fix: data.arc read whole through the link is not the build's own (a player,
# 03/12: OpenSmash itself listed 2 blocks it could not confirm, and the whole read gave another SHA-256). The file is never
# taken; the setup says plainly that OpenSmash's game data is damaged and what fixes it (a new dump in OpenSmash, or the
# player's own game files), and gives OpenSmash's launcher the details (install.py: action 'opensmash_data_damaged';
# SSBU-Arena.exe: exit code 15 opensmash_data_damaged).
DAMAGED_ACTION = 'opensmash_data_damaged'
DAMAGED_HINT = ('Dump the game again in OpenSmash Ultimate (or check and repair its game files there), then press Install again; '
                'or give SSBU Arena your own game files (the base game, the update and prod.keys) instead.')
# (fix/0292-arc7) the hint when OpenSmash itself listed blocks it could not confirm (14 reports from 9 PCs since 14/12, always 7
# blocks): its updated RomFS was rebuilt over a game file with an earlier update merged in (OpenSmash tools/update.py: over the
# original release the 13.0.5 patch applies exactly, every block confirmed). Those blocks keep OpenSmash's best guess, which the
# update's own hash tree proves wrong. Dumping "again" from the same file gives the same blocks: what changes it is another file.
UNCONFIRMED_HINT = ("In OpenSmash Ultimate, set up its game files again from the game's original release (1.0.0) with the 13.0.5 "
                    'update file next to it, or from a dump that already has 13.0.5 merged in: then OpenSmash confirms every block and '
                    'SSBU Arena uses its game data as it is. The same game file as before gives the same blocks again. Or give SSBU '
                    "Arena your own game files (the game's original release, the update 13.0.5 and prod.keys).")


def unverified_listing(root, max_lines=80):
    """(fix/0292-arc7) OpenSmash's romfs.unverified.txt read: {'offsets': image offsets of its blocks (hex text, as written),
    'loaded': how many of them hold bytes the game loads (an indented "loaded ..." line under the block; None when the file says
    nothing of the kind: an older OpenSmash), 'lines': the file's lines without its comments, at most max_lines}. Only block
    numbers, offsets and data.arc path hashes: nothing of the player's. None without the file."""
    unv = os.path.join(root, 'dump', 'modules', 'romfs.unverified.txt') if root else None
    if not unv or not os.path.isfile(unv):
        return None
    offsets, loaded, kinds, lines, cur = [], set(), 0, [], None
    with open(unv, encoding='utf-8', errors='replace') as f:
        for raw in f:
            l = raw.rstrip('\r\n')
            if not l.strip() or l.startswith('#'):
                continue
            if len(lines) < max_lines:
                lines.append(l[:240])
            if l[:1].isdigit():
                parts = l.split()
                cur = parts[0]
                offsets.append(parts[1] if len(parts) > 1 else '')
            elif cur is not None and l.strip().split(' ', 1)[0] in ('loaded', 'listed'):
                kinds += 1
                if l.strip().startswith('loaded'):
                    loaded.add(cur)
    return {'offsets': offsets, 'loaded': len(loaded) if kinds else None, 'lines': lines}


class Damaged(NotUsable):
    """OpenSmash's data.arc is not the build's own byte for byte. .details: version, sha256, expected_sha256,
    unverified_blocks (OpenSmash's own list, romfs.unverified.txt), unverified_list (that file or None), root;
    (fix/0292-arc7) unverified_loaded (of those blocks, the ones in files the game loads, or None), unverified_offsets (their
    image offsets, at most 32). .hint: what fixes it (UNCONFIRMED_HINT when OpenSmash listed blocks, else DAMAGED_HINT);
    .listing: the list's lines, for the installer's log"""

    def __init__(self, root, version, got, want):
        unv = os.path.join(root, 'dump', 'modules', 'romfs.unverified.txt') if root else None
        n = unverified_blocks(root) if root else 0
        lst = unverified_listing(root) if root else None
        self.details = {'opensmash': root, 'game_version': version, 'sha256': got, 'expected_sha256': want,
                        'unverified_blocks': n, 'unverified_list': unv if unv and os.path.isfile(unv) else None,
                        'unverified_loaded': lst['loaded'] if lst else None,
                        'unverified_offsets': lst['offsets'][:32] if lst else []}
        self.hint = UNCONFIRMED_HINT if n else DAMAGED_HINT
        self.listing = lst['lines'] if lst else []
        NotUsable.__init__(self, damaged_text(version, got, want, n, self.details['unverified_list'],
                                              self.details['unverified_loaded']))


def arc_expected(version):
    """the SHA-256 data.arc read whole must have. (fix/0281, tests only) SSBU_SHARED_TEST_ARC_SHA256: another value, so a good
    OpenSmash install reads as damaged (the message and code 15 tried without damaging any file)"""
    return os.environ.get('SSBU_SHARED_TEST_ARC_SHA256', '').strip().lower() or ARC_SHA256.get(version)


def damaged_text(version, got, want, blocks, unv, loaded=None):
    if blocks:
        # (fix/0292-arc7) the cause first (the reports' text is cut at 400 characters): not random damage but the blocks
        # OpenSmash's own installer could not rebuild, and why OpenSmash still starts with them
        return ("OpenSmash Ultimate's game data is not exactly game update %s: OpenSmash's installer could not confirm %d block(s) "
                "of 16 KB of it against the update's own hashes%s, most often because its game file already had an earlier "
                'update merged in. OpenSmash plays with its best guess for those bytes; SSBU Arena only uses game data that is '
                'exact, the same for both players of a match (listed in %s; data.arc SHA-256 %s, expected %s)'
                % (version, blocks, ', %d of them in files the game loads' % loaded if loaded is not None else '', unv, got, want))
    s = ("OpenSmash Ultimate's game data is damaged: its data.arc is not the one of game update %s (SHA-256 %s, expected %s)"
         % (version, got, want))
    return s + '. SSBU Arena does not use damaged game data'


def norm(p):
    return os.path.normcase(os.path.abspath(p))


def inside(path, folder):
    p, f = norm(path), norm(folder)
    return p == f or p.startswith(f.rstrip('\\/') + os.sep)


_REPARSE = getattr(stat, 'FILE_ATTRIBUTE_REPARSE_POINT', 0x400)


def _is_link(p):
    """a symbolic link, a junction or any other reparse point (Windows), else False; an unreadable entry counts as a link"""
    try:
        st = os.lstat(p)
    except OSError:
        return True
    if stat.S_ISLNK(st.st_mode):
        return True
    return bool(getattr(st, 'st_file_attributes', 0) & _REPARSE)


def source_ok(p, root):
    """(0.2.85) a data file the layered cfg names (a base / update NCA): inside the OpenSmash folder as before (it must exist and
    be a file), or OUTSIDE it (OpenSmash's light install can name the NCAs in an emulator's NAND, D:\\Games\\...\\user\\nand\\
    user\\Contents\\registered\\<id>.nca: Arena code 11 refused them). Outside, it is only taken when it is a regular file on a
    drive letter (no \\\\server\\share, \\\\?\\ or \\\\.\\ path), with no symbolic link, junction or other reparse point on the file
    or on any folder of its path; it is only ever opened for reading, and the layer map checks it the same way as the inside
    files (the layers' sources, data.arc's header and table, the build's SHA-256 pieces). NotUsable with the reason, else None."""
    if inside(p, root):
        if not os.path.isfile(p):
            raise NotUsable('%s is missing' % p)
        return None
    a = os.path.abspath(p)
    if a.startswith('\\\\') or a.startswith('//') or (os.name == 'nt' and not (len(a) > 2 and a[1] == ':' and a[0].isalpha())):
        raise NotUsable('%s is outside the OpenSmash folder on a network or device path: not read' % p)
    if not os.path.lexists(a):
        raise NotUsable('%s is missing' % p)
    d = a
    while True:                                   # the file and every folder above it, up to the drive
        if _is_link(d):
            raise NotUsable('%s is outside the OpenSmash folder behind a link or junction (%s): not read' % (p, d))
        up = os.path.dirname(d)
        if up == d:
            break
        d = up
    if not stat.S_ISREG(os.lstat(a).st_mode):
        raise NotUsable('%s is outside the OpenSmash folder and not a regular file: not read' % p)
    return None


# ---------------------------------------------------------------------------------------------------------- finding
def remembered_opensmash():
    """The project folder OpenSmash's launcher remembers (%LOCALAPPDATA%\\OpenSmash\\project_folder.txt), or None."""
    la = os.environ.get('LOCALAPPDATA')
    if not la:
        return None
    try:
        with open(os.path.join(la, 'OpenSmash', 'project_folder.txt'), encoding='utf-8-sig') as f:
            line = f.readline().strip().strip('"')
        return line or None
    except OSError:
        return None


def is_opensmash(d):
    return bool(d) and os.path.isfile(os.path.join(d, 'tools', 'install_windowsmash.ps1')) and os.path.isdir(os.path.join(d, 'dump', 'modules'))


def find(extra=()):
    """OpenSmash install folders: the ones given, SSBU_OPENSMASH_DIR, then the one OpenSmash's launcher remembers."""
    out = []
    for d in list(extra) + [os.environ.get('SSBU_OPENSMASH_DIR'), remembered_opensmash()]:
        if d and is_opensmash(d) and norm(d) not in [norm(x) for x in out]:
            out.append(os.path.abspath(d))
    return out


# ---------------------------------------------------------------------------------------------------------- the image
class RomImage:
    """OpenSmash's RomFS image as its runtime reads it (OpenSmash runtime/hle_fs.c rom_open, the layered form only)."""

    def __init__(self, root):
        self.root = root
        mod = os.path.join(root, 'dump', 'modules')
        cfg = self._pick_cfg(mod) if strict() else os.path.join(mod, 'romfs_vanilla.cfg')
        if not os.path.isfile(cfg):
            cfg = os.path.join(mod, 'romfs.cfg')
        self.cfg = cfg
        self.plain = None
        try:
            with open(cfg, encoding='utf-8-sig') as f:
                lines = [l.strip() for l in f.read().splitlines() if l.strip()]
        except OSError as e:
            raise NotUsable('no game data cfg (%s)' % e)
        if strict() and len(lines) == 2 and lines[0] != 'layered' and lines[1].isdigit():
            self._plain(lines, mod, root)          # (the plain form: "<file>\n<RomFS offset>", one decrypted file)
            return
        if not lines or lines[0] != 'layered' or len(lines) < 3:
            raise NotUsable('%s is not a form of OpenSmash\'s game data this Arena knows (the layered form: base + update%s)'
                            % (cfg, ', or the plain form' if strict() else ''))
        if 'mods' in os.path.basename(lines[1]).lower():
            raise NotUsable('%s names a mods map (%s): only the vanilla game data is shared' % (cfg, lines[1]))
        self.map = self._local(lines[1], mod)
        self.paths = [self._local(p, mod) for p in lines[2:]]
        if not inside(self.map, root):
            raise NotUsable('%s is outside the OpenSmash folder: not read' % self.map)
        if not os.path.isfile(self.map):
            raise NotUsable('%s is missing' % self.map)
        self._crypt(mod, lines[2:])
        for p in self.paths:                    # (0.2.85) the NCAs may lie outside (an emulator's NAND): read only, checked
            source_ok(p, root)
        with open(self.map, 'rb') as f:
            d = f.read()
        if d[:8] != LAYER_MAGIC:
            raise NotUsable('%s is not a layer map of a version this Arena knows (%r)' % (self.map, d[:8]))
        self.size, n, _ = struct.unpack_from('<QII', d, 8)
        if strict() and (len(d) != 24 + n * 24 or not n):
            raise NotUsable('%s: %d bytes for %d layers (a layer map of another version?)' % (self.map, len(d), n))
        self.layers = [(at, src, off) for at, off, src, _ in struct.iter_unpack('<QQII', d[24:24 + n * 24])]
        self._open()

    def _plain(self, lines, mod, root):
        """romfs.cfg's plain form (OpenSmash's nca.py romfs-cfg): the RomFS image lies whole in one file from an offset (the game
        decrypted into dump\\modules, a dump with its update merged in)"""
        p = self._local(lines[0], mod)
        self.paths = [p]
        self._crypt(mod, lines[:1])
        if self.crypt:                          # (the player's own encrypted file, wherever it is: read only, checked)
            source_ok(p, root)
        elif not inside(p, root):
            raise NotUsable('%s is outside the OpenSmash folder: not read' % p)
        if not os.path.isfile(p):
            raise NotUsable('%s is missing' % p)
        off = int(lines[1])
        size = os.path.getsize(p)
        if off >= size:
            raise NotUsable('%s: the RomFS offset %d is past the end of %s' % (self.cfg, off, p))
        self.plain, self.map = p, None
        self.size, self.layers = size - off, [(0, 0, off)]
        self._open()

    def _crypt(self, mod, named):
        """the encrypted bytes of the sources (romfs.crypt). self.crypt: that file, or None when it names none of them (it is left
        from an earlier set-up, OpenSmash does not look at it either)"""
        f = os.path.join(mod, 'romfs.crypt')
        self.regions, self.crypt = [[] for _ in self.paths], None
        if os.path.isfile(f):
            try:
                self.regions = arc_file.crypt_regions(f, [(a, b) for a, b in zip(named, self.paths)])
            except (ValueError, OSError) as e:
                raise NotUsable(str(e))
            if any(self.regions):
                self.crypt = f

    def _open(self):
        if not self.layers or self.layers[0][0] != 0:
            raise NotUsable('%s: the layers do not start at 0' % self.map)
        for i, (at, src, off) in enumerate(self.layers):
            if src != LAYER_ZERO and src >= len(self.paths):
                raise NotUsable('%s: layer %d names source %d of %d' % (self.map, i, src, len(self.paths)))
            if i and at <= self.layers[i - 1][0]:
                raise NotUsable('%s: layers out of order at %d' % (self.map, i))
        self.at = [l[0] for l in self.layers]
        self.files = [open(p, 'rb') for p in self.paths]
        h = struct.unpack('<10Q', self.read(0, 0x50))
        if h[0] != 0x50:
            raise NotUsable('no RomFS image behind %s' % self.cfg)
        self.dirs, self.ftab, self.data = self.read(h[3], h[4]), self.read(h[7], h[8]), h[9]

    @staticmethod
    def _pick_cfg(mod):
        """(strict) the cfg of the game's own data: romfs.cfg, which the game reads, unless it names a mods map (OpenSmash's
        tools/mods.py); then romfs_vanilla.cfg, the copy mods.py kept. (0.2.64 took romfs_vanilla.cfg first: a copy kept from
        the first time mods were applied, possibly older than romfs.cfg.)"""
        cfg, vanilla = os.path.join(mod, 'romfs.cfg'), os.path.join(mod, 'romfs_vanilla.cfg')
        try:
            with open(cfg, encoding='utf-8-sig') as f:
                lines = [l.strip() for l in f.read().splitlines() if l.strip()]
            modded = len(lines) > 1 and lines[0] == 'layered' and 'mods' in os.path.basename(lines[1].replace('\\', '/')).lower()
        except OSError:
            modded = True
        return vanilla if modded and os.path.isfile(vanilla) else cfg

    @staticmethod
    def _local(p, mod):
        """a path of the cfg; a moved folder: the file of the same name in this dump\\modules (as hle_fs.c does)"""
        if p.startswith('\\\\') or p.startswith('//'):     # (0.2.85) a network / device path: not even looked at (source_ok refuses it)
            return p
        if os.path.isfile(p):
            return os.path.abspath(p)
        alt = os.path.join(mod, os.path.basename(p.replace('\\', '/')))
        return alt if os.path.isfile(alt) else p

    def close(self):
        for f in self.files:
            f.close()

    def extents(self, off, size):
        """[(image offset, length, source, source offset)] of image bytes [off, off + size)"""
        out = []
        k = bisect.bisect_right(self.at, off) - 1
        while size > 0:
            at, src, soff = self.layers[k]
            end = self.layers[k + 1][0] if k + 1 < len(self.layers) else self.size
            n = min(size, end - off)
            out.append((off, n, src, soff + (off - at) if src != LAYER_ZERO else 0))
            off += n
            size -= n
            k += 1
        return out

    def read(self, off, size):
        b = bytearray()
        for _, n, src, soff in self.extents(off, size):
            if src == LAYER_ZERO:
                b += bytes(n)
            else:
                f = self.files[src]
                f.seek(soff)
                b += arc_file.decrypt(self.regions[src], soff, f.read(n))
        return bytes(b)

    def walk(self, d=0, prefix=''):
        """(path, data offset in the image, size) of every file of the RomFS"""
        _, _, child_dir, child_file, _, _ = struct.unpack_from('<6I', self.dirs, d)
        k = child_file
        while k != LAYER_ZERO:
            _, sib, off, sz, _, nl = struct.unpack_from('<IIQQII', self.ftab, k)
            name = self.ftab[k + 32:k + 32 + nl].decode('utf-8', 'replace')
            yield prefix + '/' + name, self.data + off, sz
            k = sib
        k = child_dir
        while k != LAYER_ZERO:
            _, sib, _, _, _, nl = struct.unpack_from('<6I', self.dirs, k)
            name = self.dirs[k + 24:k + 24 + nl].decode('utf-8', 'replace')
            yield from self.walk(k, prefix + '/' + name)
            k = sib


# ---------------------------------------------------------------------------------------------------------- checks
# (fix/arc-integrity-0278) SSBU_SHARED_MAIN_CHECK (default 1; 0 = as 0.2.77: main is copied unchecked): OpenSmash's dump\exefs\main
# must be the game build's own executable before it is copied and lifted: the SHA-256 of its three segments (text, rodata, data:
# the NSO header +0xA0, which the setup's convert step checks the unpacked segments against) are the build's. Hashes only
# (nothing of the game), read from an installer-made 13.0.4 dump and from OpenSmash's own 13.0.5 dump (2026-11-27). A changed
# main (a patched or modded executable, another dump tool's output) with the build's code size passed the size check of 0.2.77,
# and the build then stopped at the link 16 minutes later ("undefined symbol: f_7102666d40", a player sharing from a
# "WindowSmash-main" folder): now "not shared" at once, and the installer's own copy is made from the game files instead.
MAIN_SEG_SHA256 = {
    '13.0.4': ('21fe7c35925a32d6c0dd2a6c243f8d78e24b5e54fb28b3097a52e5adc9252c0b',
               '1ac42ce4072e84588369e79bd42dddbed7246531cf52eb20a735d309b91a55fe',
               '20de02d970df60974f3c5c5ef6f12f97851f2f2e848e1a1c9e228850b41c7d8b'),
    '13.0.5': ('1c01b6214895586bc447ef1ed224971694981a7fdf3002845f9e901bec00986d',
               '0c0839c001779af37d6784f8d5cbdff1bda6cd10b871e15e3ef4190e9d6e968f',
               '983a1dce7ab5de8996f0325eccfc605cf0e2ba3ae8d4a72d531d379a38d83324'),
}


def main_check_on():
    return os.environ.get('SSBU_SHARED_MAIN_CHECK', '1').strip() != '0' and strict()


def main_not_vanilla(path, version):
    """'' when exefs\\main is `version`'s own (MAIN_SEG_SHA256; a build without a reference: ''), else why not"""
    want = MAIN_SEG_SHA256.get(version)
    if not want or not main_check_on():
        return ''
    try:
        with open(path, 'rb') as f:
            h = f.read(0x100)
    except OSError as e:
        return '%s cannot be read (%s)' % (path, e)
    got = tuple(h[0xa0 + 0x20 * i:0xc0 + 0x20 * i].hex() for i in range(3))
    if h[:4] != b'NSO0' or got != want:
        bad = [n for n, a, b in zip(('code', 'read-only data', 'data'), got, want) if a != b]
        return ('its game executable %s is not %s\'s own (%s differ%s): a patched or modded executable, or one made by another '
                'tool; not shared' % (path, version, ', '.join(bad) or 'header', 's' if len(bad) == 1 else ''))
    return ''


def part_unique():
    """(fix/arc-integrity-0278) SSBU_SHARED_PART_UNIQUE (default 1; 0 = as 0.2.77: <out>.part): make() writes into a folder of its
    own process (<out>.part_<pid>), so a second make at the same time (the launcher's relink, a second installer window) can no
    longer empty or move it away during the 1-3 minute read of data.arc (a player's 0.2.77: "dump_shared.part\\shared_from.json"
    not found after 187 s)"""
    return os.environ.get('SSBU_SHARED_PART_UNIQUE', '1').strip() != '0'


def nso_text_size(path):
    with open(path, 'rb') as f:
        h = f.read(0x20)
    if h[:4] != b'NSO0':
        raise NotUsable('%s is not an NSO' % path)
    return struct.unpack_from('<I', h, 0x18)[0]


def arc_whole(read, size):
    """data.arc's header tables and file-system table lie inside the archive (install.py arc_complete)"""
    magic, stream, files, shared, fs, search, _ = struct.unpack('<7Q', read(0, 0x38))
    if magic != 0xABCDEF9876543210 or max(stream, files, shared, fs, search) + 16 > size:
        return False
    m, _, comp, _ = struct.unpack('<4I', read(fs, 16))
    return m == 0x10 and fs + 16 + comp <= size


def arc_samples(size):
    """the offsets of the ARC_SAMPLES pieces of 64 KB (arc_fingerprint): spread evenly, 64 KB aligned, the last one at the end"""
    step = size // ARC_SAMPLES
    return [min(i * step, size - 0x10000) & ~0xffff for i in range(ARC_SAMPLES)] + [size - 0x10000]


def arc_fingerprint(read, size):
    """(SHA-256 of data.arc's header + file-system table, SHA-256 of its sample pieces): what ARC_TABLE_SHA256 and
    ARC_SAMPLE_SHA256 hold for each game build. read(offset, n) reads data.arc; ~17 MB is read."""
    hdr = read(0, 0x38)
    fs = struct.unpack('<7Q', hdr)[4]
    comp = struct.unpack('<4I', read(fs, 16))[2]
    table = hashlib.sha256(hdr + read(fs, 16 + comp)).hexdigest()
    h = hashlib.sha256()
    for o in arc_samples(size):
        h.update(read(o, 0x10000))
    return table, h.hexdigest()


def check_content(version, read, size):
    """(strict) data.arc as read is the build's own: header + file-system table and the sample pieces (arc_fingerprint)"""
    table, sample = arc_fingerprint(read, size)
    want_t, want_s = ARC_TABLE_SHA256.get(version), ARC_SAMPLE_SHA256.get(version)
    if not want_t or not want_s:
        raise NotUsable('Arena has no fingerprint of %s\'s data.arc to check it against: not shared' % version)
    if table != want_t:
        raise NotUsable('its data.arc read as Arena reads it is not %s\'s (the file-system table differs): a layout of '
                        'OpenSmash\'s game data this Arena does not read right, or other data' % version)
    if sample != want_s:
        raise NotUsable('its data.arc read as Arena reads it is not %s\'s (the file data differs at some of %d places checked): '
                        'a layout of OpenSmash\'s game data this Arena does not read right, or data OpenSmash could not '
                        'confirm' % (version, ARC_SAMPLES + 1))
    return table, sample


def check(root):
    """-> dict describing what would be shared; raises NotUsable with the reason. (strict) Anything that cannot be read as the
    layout this Arena knows (a RomFS table out of its bounds, a short read) is NotUsable too: never an error that stops the
    installer or the launcher's link."""
    if not strict():
        return _check(root)
    try:
        return _check(root)
    except NotUsable:
        raise
    except (struct.error, ValueError, IndexError, OSError, UnicodeError, MemoryError, OverflowError) as e:
        raise NotUsable('its game data cannot be read as the layout of OpenSmash\'s this Arena knows (%s: %s)' % (type(e).__name__, e))


def _check(root):
    root = os.path.abspath(root)
    if not is_opensmash(root):
        raise NotUsable('%s is not an OpenSmash Ultimate install (no tools\\install_windowsmash.ps1 / dump\\modules)' % root)
    unv = os.path.join(root, 'dump', 'modules', 'romfs.unverified.txt')
    unconfirmed = unverified_blocks(root)
    if unconfirmed and unverified_refused():
        raise NotUsable('OpenSmash could not confirm some blocks of its game data (%s): not shared' % unv)
    if unconfirmed:
        print('note: OpenSmash could not confirm %d blocks of 16 KB of its game data (%s); not refused for that: data.arc is '
              'checked instead' % (unconfirmed, unv), file=sys.stderr)
    exefs = os.path.join(root, 'dump', 'exefs')
    for n in ('main', 'main.npdm', 'rtld', 'sdk', 'subsdk0'):
        if not os.path.isfile(os.path.join(exefs, n)):
            raise NotUsable('%s is missing' % os.path.join(exefs, n))
    version = GAME_BUILDS.get(nso_text_size(os.path.join(exefs, 'main')))
    if not version:
        raise NotUsable('its game build is not one Arena handles (%s)' % ', '.join(sorted(GAME_BUILDS.values())))
    if game_move.refused(version):
        raise NotUsable('its game is update %s, Arena needs %s' % (version, game_move.WANTED))
    why = main_not_vanilla(os.path.join(exefs, 'main'), version)
    if why:
        raise NotUsable(why)
    img = RomImage(root)
    try:
        files = list(img.walk())
        arc = [f for f in files if f[0].lower() == '/data.arc']
        if not arc:
            raise NotUsable('no data.arc in its RomFS image')
        _, aoff, asize = arc[0]
        if aoff + asize > img.size:
            raise NotUsable('data.arc goes past the end of the image')
        want = ARC_SIZES.get(version)
        if want and asize != want:
            raise NotUsable('its data.arc has %d bytes, %s\'s has %d' % (asize, version, want))
        if not arc_whole(lambda o, n: img.read(aoff + o, n), asize):
            raise NotUsable('its data.arc is not whole (header or file-system table)')
        content = check_content(version, lambda o, n: img.read(aoff + o, n), asize) if strict() else None
        nrr = [f for f in files if f[0].lower().startswith('/.nrr/') and f[0].lower().endswith('.nrr')]
        if not nrr:
            raise NotUsable('no .nrr files in its RomFS image')
        ext = img.extents(aoff, asize)
        fonts = os.path.join(root, 'dump', 'fonts')
        return {'root': root, 'version': version, 'cfg': img.cfg, 'map': img.map, 'sources': img.paths, 'arc_offset': aoff,
                'arc_size': asize, 'ranges': len(ext), 'nrr': [(p, o, s) for p, o, s in nrr],
                'other_files': [p for p, _, _ in files if p.lower() != '/data.arc' and not p.lower().startswith('/.nrr/')],
                'fonts': sorted(n for n in os.listdir(fonts) if n.lower().endswith('.bfttf')) if os.path.isdir(fonts) else [],
                'source_bytes': sum(os.path.getsize(p) for p in img.paths), 'form': 'plain' if img.plain else 'layered', 'in_place': bool(img.crypt),
                'checks': CHECKS_VERSION if content else 1, 'unverified_blocks': unconfirmed}
    finally:
        img.close()


# ---------------------------------------------------------------------------------------------------------- making
BFTTF_PLAIN_MAGIC = 0x7f9a0218
ARENA_FONTS = {'nintendo_udsg-r_std_003.ttf', 'nintendo_udsg-r_org_zh-cn_003.ttf', 'nintendo_udsg-r_ext_zh-cn_003.ttf',   # runtime/nnpl.c
               'nintendo_udjxh-db_zh-tw_003.ttf', 'nintendo_udsg-r_ko_003.ttf', 'nintendo_ext_003.ttf', 'nintendo_ext2_003.ttf'}


def decode_bfttf(data):
    """tools/extract/fw_fonts.py decode_bfttf (copied: that module needs the keys at import)"""
    words = struct.unpack('>%dI' % (len(data) // 4), data[:len(data) // 4 * 4])
    key = words[0] ^ BFTTF_PLAIN_MAGIC
    size = words[1] ^ key
    out = struct.pack('>%dI' % (len(words) - 2), *[w ^ key for w in words[2:]])
    return out[:size] if size <= len(out) else b''


def make(root, out, full=False, say=print):
    """Writes the linked dump in `out` (a folder of Arena's own). Returns shared_from.json's content."""
    info = check(root)
    if info.get('unverified_blocks') and not full:
        # (fix/launcher-0277) OpenSmash left blocks unconfirmed: the link only after every byte of data.arc has the build's SHA-256
        say('   OpenSmash could not confirm %d blocks of its game data: all of data.arc is checked' % info['unverified_blocks'])
        full = True
    part = out + '.part'
    if part_unique():
        part = '%s.part_%d' % (out, os.getpid())
        parent, base = os.path.split(out)
        for n in os.listdir(parent) if os.path.isdir(parent) else []:      # folders of earlier runs that stopped half-way
            p = os.path.join(parent, n)
            if (n == base + '.part' or n.startswith(base + '.part_')) and p != part and os.path.isdir(p):
                try:
                    if time.time() - os.path.getmtime(p) > 6 * 3600:
                        shutil.rmtree(p, ignore_errors=True)
                except OSError:
                    pass
    if os.path.isdir(part):
        shutil.rmtree(part)
    os.makedirs(os.path.join(part, 'romfs', '.nrr'))
    img = RomImage(info['root'])
    try:
        ranges = []
        for off, n, src, soff in img.extents(info['arc_offset'], info['arc_size']):
            ranges.append((off - info['arc_offset'], n, soff, arc_file.ZEROS if src == LAYER_ZERO else src))
        arc_file.write_arcl(os.path.join(part, 'romfs', 'data.arcl'), info['arc_size'], img.paths, ranges, img.crypt)
        for p, o, s in info['nrr']:
            with open(os.path.join(part, 'romfs', '.nrr', os.path.basename(p)), 'wb') as f:
                f.write(img.read(o, s))
    finally:
        img.close()
    shutil.copytree(os.path.join(info['root'], 'dump', 'exefs'), os.path.join(part, 'exefs'))
    why = main_not_vanilla(os.path.join(part, 'exefs', 'main'), info['version'])      # the copy as well (main_check_on)
    if why:
        shutil.rmtree(part, ignore_errors=True)
        raise NotUsable('the copy: %s' % why)
    fonts_in, fonts_out = os.path.join(info['root'], 'dump', 'fonts'), os.path.join(part, 'sysdata', 'fonts')
    for n in info['fonts']:
        if n[:-6].lower() + '.ttf' not in ARENA_FONTS:
            continue
        with open(os.path.join(fonts_in, n), 'rb') as f:
            plain = decode_bfttf(f.read())
        if plain[:4] in (b'\x00\x01\x00\x00', b'OTTO', b'true', b'ttcf'):
            os.makedirs(fonts_out, exist_ok=True)
            with open(os.path.join(fonts_out, n[:-6] + '.ttf'), 'wb') as f:
                f.write(plain)
    rec = {'checks': info['checks'], 'from': 'OpenSmash Ultimate', 'root': info['root'], 'version': info['version'], 'cfg': info['cfg'],
           'arc_size': info['arc_size'], 'ranges': len(ranges), 'made': time.strftime('%Y-%m-%d %H:%M:%S'),
           'fonts': len(os.listdir(fonts_out)) if os.path.isdir(fonts_out) else 0, 'other_romfs_files': info['other_files'],
           # OpenSmash's game data cfg and layer map as they were: a re-extraction or update rewrites them (status, the launcher)
           'stamps': {p: list(arc_file.file_stamp(p)) for p in (info['cfg'], info['map']) if p},
           'form': info['form']}
    arcl = os.path.join(part, 'romfs', 'data.arcl')
    if strict():                       # the map as written, read the way the runtime reads it (arclink.c): the same fingerprint
        with arc_file.ArclFile(arcl) as f:
            try:
                check_content(info['version'], f.pread, info['arc_size'])
            except NotUsable as e:
                f.close()
                shutil.rmtree(part, ignore_errors=True)
                raise NotUsable('the link as written: %s' % e)
    if full:
        say('   reading all of data.arc once through the link (%.1f GB)...' % (info['arc_size'] / 2 ** 30))
        t0 = time.time()
        rec['sha256'] = arc_sha256(arcl, info['arc_size'])
        rec['full_read_secs'] = round(time.time() - t0, 1)
        want = arc_expected(info['version'])
        if want and rec['sha256'] != want:
            shutil.rmtree(part, ignore_errors=True)
            raise Damaged(info['root'], info['version'], rec['sha256'], want)      # (fix/0281: was "its data.arc is not 13.0.5's")
    if part_unique() and not os.path.isfile(os.path.join(part, 'romfs', 'data.arcl')):
        raise NotUsable('the folder %s was removed while data.arc was read (another program emptied it: an antivirus, a cleaner, '
                        'or the install folder is synced or cleaned by Windows, as Downloads can be); press Install again' % part)
    with open(os.path.join(part, 'shared_from.json'), 'w', encoding='utf-8') as f:
        json.dump(rec, f, indent=1)
    for k in range(3 if part_unique() else 1):         # (part_unique) a make that finished at the same moment: the last one wins
        if os.path.isdir(out):
            old = out + ('.old_%d_%d' % (int(time.time()), os.getpid()) if part_unique() else '.old_%d' % int(time.time()))  # a link made before: kept aside (no game data; removed below)
            try:
                os.replace(out, old)
            except OSError:
                if k == 2 or not part_unique():
                    raise
                time.sleep(1)
                continue
            shutil.rmtree(old, ignore_errors=True)
        try:
            os.replace(part, out)
            break
        except OSError:
            if k == 2 or not part_unique():
                raise
            time.sleep(1)
    return rec


def arc_sha256(arcl, size):
    """SHA-256 of all of data.arc read through the link (the way the game reads it)"""
    h = hashlib.sha256()
    with arc_file.ArclFile(arcl) as f:
        pos = 0
        while pos < size:
            b = f.pread(pos, 64 << 20)
            if not b:
                raise NotUsable('data.arc ends early at %d through the link' % pos)
            h.update(b)
            pos += len(b)
    return h.hexdigest()


# (os-light-fast) the installer's whole read of data.arc beside the build (install.py, SSBU_SHARED_LATE): make() links with
# the fingerprint checks only and shared_from.json says LATE_KEY: 'pending'; verify_late() then reads every byte while the game
# compiles and either records the SHA-256 (the link is then as make(full=True) leaves it) or says why the data is not usable.
LATE_KEY = 'late_check'


def mark_late(out):
    """shared_from.json of the link in `out`: the whole read is still to come"""
    p = os.path.join(out, 'shared_from.json')
    with open(p, encoding='utf-8') as f:
        rec = json.load(f)
    rec[LATE_KEY] = 'pending'
    with open(p, 'w', encoding='utf-8') as f:
        json.dump(rec, f, indent=1)
    return rec


def verify_late(out):
    """the whole read of a link mark_late marked: -> its record with 'sha256'; NotUsable when data.arc is not the build's"""
    p = os.path.join(out, 'shared_from.json')
    with open(p, encoding='utf-8') as f:
        rec = json.load(f)
    t0 = time.time()
    sha = arc_sha256(os.path.join(out, 'romfs', 'data.arcl'), rec['arc_size'])
    want = arc_expected(rec.get('version'))
    if want and sha != want:
        raise Damaged(rec.get('root'), rec.get('version'), sha, want)      # (fix/0281)
    rec['sha256'], rec['full_read_secs'] = sha, round(time.time() - t0, 1)
    rec.pop(LATE_KEY, None)
    with open(p + '.tmp', 'w', encoding='utf-8') as f:
        json.dump(rec, f, indent=1)
    os.replace(p + '.tmp', p)
    return rec


def status(dump):
    """[] when the linked dump in `dump` can be used now; else the problems. Cheap (sizes and dates only): the launcher's check
    before every start does the same in C# (SharedData.cs)."""
    arcl = os.path.join(dump, 'romfs', 'data.arcl')
    if not os.path.isfile(arcl):
        return ['%s is not there' % arcl]
    bad = arc_file.arcl_problems(arcl)
    try:
        with open(os.path.join(dump, 'shared_from.json'), encoding='utf-8') as f:
            rec = json.load(f)
    except (OSError, ValueError):
        rec = {}
    stamps = rec.get('stamps') or {}
    if strict() and (rec.get('checks') or 1) < CHECKS_VERSION:
        bad.append('the link was made without the content check of this Arena (it is checked and made again)')
    why = main_not_vanilla(os.path.join(dump, 'exefs', 'main'), rec.get('version')) if rec.get('version') else ''
    if why:                            # (SSBU_SHARED_MAIN_CHECK) a link made by 0.2.77 or before from a changed main: made again
        bad.append(why)
    for p, st in stamps.items():
        try:
            if list(arc_file.file_stamp(p)) != list(st):
                bad.append('%s changed since the link was made (size or date)' % p)
        except OSError:
            bad.append('%s is not there any more' % p)
    return bad


def relink(build, root=None, say=print):
    """Makes <build>\\dump_shared again (the quick map, no compile): from the OpenSmash folder given, else the one the link was
    made from, else the one this PC remembers. -> shared_from.json's content; NotUsable with the reason."""
    out = os.path.join(build, 'dump_shared')
    roots = [root] if root else []
    try:
        with open(os.path.join(out, 'shared_from.json'), encoding='utf-8') as f:
            roots.append(json.load(f).get('root'))
    except (OSError, ValueError):
        pass
    cands = find([r for r in roots if r])
    if not cands:
        raise NotUsable('no OpenSmash Ultimate install found (it was moved or removed)')
    try:                                     # the game this install was built for: the link must give the same build
        with open(os.path.join(build, 'state.json'), encoding='utf-8') as f:
            built = json.load(f).get('game_version')
    except (OSError, ValueError):
        built = None
    why, damaged = None, None
    for r in cands:
        try:
            got = check(r)['version']
            if built and got != built:
                raise NotUsable('it has the game update %s, this install is built for %s (the setup builds it again)' % (got, built))
            rec = make(r, out, say=say)
            bad = status(out)
            if bad:
                raise NotUsable('; '.join(bad))
            return rec
        except NotUsable as e:
            why = '%s: %s' % (r, e)
            damaged = e if isinstance(e, Damaged) else damaged
    if damaged:                              # (fix/0281) the damage said as such, with its details
        raise damaged
    raise NotUsable(why)


def main(argv):
    if not argv or argv[0] not in ('find', 'check', 'make', 'status', 'relink'):
        print(__doc__)
        return 2
    cmd = argv[0]
    if cmd == 'find':
        for d in find(argv[1:]):
            print(d)
        return 0
    if cmd == 'status':
        bad = status(argv[1])
        print('usable' if not bad else '\n'.join(bad))
        return 1 if bad else 0
    try:
        if cmd == 'relink':                     # relink <build> [<OpenSmash folder>]: one JSON line for the launcher
            try:
                rec = relink(os.path.abspath(argv[1]), argv[2] if len(argv) > 2 else None, say=lambda s: None)
                print(json.dumps({'ok': True, 'root': rec['root'], 'version': rec['version']}))
                return 0
            except NotUsable as e:
                out = {'ok': False, 'why': str(e)}
                if isinstance(e, Damaged):      # (fix/0281) for SSBU-Arena.exe --play: exit code 15 with these details
                    out['damaged'] = e.details
                print(json.dumps(out))
                return 1
        if cmd == 'check':
            info = check(argv[1])
            info['nrr'] = len(info['nrr'])
            print(json.dumps(info, indent=1))
        else:
            rec = make(argv[1], os.path.abspath(argv[2]), full='--full' in argv)
            print(json.dumps(rec, indent=1))
    except NotUsable as e:
        print('not usable: %s' % e)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
