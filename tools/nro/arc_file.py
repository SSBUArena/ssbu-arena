"""data.arc as a file, wherever its bytes are (read-only; contains nothing of the game).

A RomFS folder holds the game's archive in one of three forms:
  data.arc    the archive itself (a dump made by the installer)
  data.arcp   the light archive (runtime/arcpack.c, tools/competitive/pack_arc.py): kept ranges, holes read as zeros
  data.arcl   a LINKED archive (shared game data, scripts/shared_gamedata.py): no bytes of its own, only a map saying
              where each byte range of data.arc is in OTHER files (another product's game data on this PC, e.g. the
              base and update files of an OpenSmash Ultimate install). The runtime reads it the same way (arcpack.c).

data.arcl format (little-endian):
    "SSBUARCL" | u64 size of data.arc | u32 source count | u32 range count
    sources: u64 size | u64 last-write time (Windows FILETIME) | u32 path bytes | path (UTF-8, absolute)
    ranges, sorted by offset, covering [0, size) with no gap:
        u64 offset in data.arc | u64 length | u64 offset in the source | u32 source (0xFFFFFFFF: zeros) | u32 0
    (macOS) "SSBUARCK" instead of "SSBUARCL": the same, and after the ranges one more record like a source's (u64 size |
    u64 last-write time | u32 path bytes | path): OpenSmash's romfs.crypt, which says what bytes of the sources are the
    game's own encrypted ones, read in place and decrypted as they are read (read_crypt). Its key stays in that file: it
    is never copied here and never printed.
A source whose size or write time is no longer the recorded one makes the map stale: it is refused (never read), and the
installer is run again (the other product changed or removed its files).

    open_arc(path)   path names data.arc; returns a binary file object for whichever form is there
    arc_exists(path) True when one of the forms is there
"""
import io
import os
import struct

ARCL_MAGIC = b'SSBUARCL'
ARCK_MAGIC = b'SSBUARCK'         # (with an OpenSmash romfs.crypt: some of the sources' bytes are encrypted)
ZEROS = 0xFFFFFFFF


class StaleLink(OSError):
    pass


def file_stamp(path):
    """(size, write time as a Windows FILETIME) of a file; the FILETIME is what the runtime reads (GetFileInformationByHandle)."""
    st = os.stat(path)
    return st.st_size, st.st_mtime_ns // 100 + 116444736000000000


def _same(path):
    return os.path.normcase(os.path.abspath(path))


def read_crypt(path):
    """{source file: [(from, to, nca, key, counter)]} of an OpenSmash romfs.crypt (its tools/nca.py writes it): file bytes
    [from, to) are AES-128-CTR under key; the counter block of byte `off` is counter (8 bytes), then (off - nca) / 16."""
    out = {}
    with open(path, encoding='utf-8') as f:
        for line in f.read().splitlines():
            p = line.split('\t')
            if len(p) == 6:
                out.setdefault(_same(p[0]), []).append((int(p[1]), int(p[2]), int(p[3]), bytes.fromhex(p[4]), bytes.fromhex(p[5])))
    return out


class CryptSource:
    """A source file read with its encrypted regions decrypted: seek, read, close."""

    def __init__(self, path, regions):
        try:
            from Crypto.Cipher import AES
        except ImportError:
            from Cryptodome.Cipher import AES
        self.aes, self.f, self.regions, self.pos = AES, open(path, 'rb'), sorted(regions), 0

    def seek(self, off):
        self.pos = off
        return off

    def read(self, n):
        self.f.seek(self.pos)
        d, at = self.f.read(n), self.pos
        self.pos += len(d)
        for start, end, nca, key, ctr in self.regions:
            lo, hi = max(at, start), min(at + len(d), end)
            if lo < hi:
                pad = (lo - nca) & 15
                c = self.aes.new(key, self.aes.MODE_CTR, nonce=ctr, initial_value=(lo - nca) >> 4)
                plain = c.decrypt(bytes(pad) + d[lo - at:hi - at])[pad:]
                d = plain if len(plain) == len(d) else d[:lo - at] + plain + d[hi - at:]
        return d

    def close(self):
        self.f.close()


def open_source(path, crypt):
    """a source opened for reading, decrypting what `crypt` (read_crypt) lists of it"""
    regions = (crypt or {}).get(_same(path))
    return CryptSource(path, regions) if regions else open(path, 'rb')


def write_arcl(path, size, sources, ranges, crypt=None):
    """sources: [path]; ranges: [(offset, length, source offset, source index or ZEROS)] in order, covering [0, size).
    crypt: the romfs.crypt of sources with encrypted bytes."""
    pos = 0
    for off, ln, _, _ in ranges:
        if off != pos or ln <= 0:
            raise ValueError('data.arcl ranges must cover the archive in order (gap or overlap at %#x)' % pos)
        pos += ln
    if pos != size:
        raise ValueError('data.arcl ranges cover %d of %d bytes' % (pos, size))
    out = bytearray((ARCK_MAGIC if crypt else ARCL_MAGIC) + struct.pack('<QII', size, len(sources), len(ranges)))

    def named(p):
        p = os.path.abspath(p)
        sz, mt = file_stamp(p)
        b = p.encode('utf-8')
        return struct.pack('<QQI', sz, mt, len(b)) + b
    for p in sources:
        out += named(p)
    for off, ln, at, src in ranges:
        out += struct.pack('<QQQII', off, ln, at, src, 0)
    if crypt:
        out += named(crypt)
    tmp = path + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(out)
    os.replace(tmp, path)


def read_arcl(path):
    """-> (size, [(path, size, mtime)], [(offset, length, source offset, source)])"""
    return read_arcl_crypt(path)[:3]


def read_arcl_crypt(path):
    """read_arcl's, and the romfs.crypt's (path, size, mtime), or None"""
    with open(path, 'rb') as f:
        d = f.read()
    if d[:8] not in (ARCL_MAGIC, ARCK_MAGIC):
        raise OSError('%s: not a linked archive' % path)
    size, ns, nr = struct.unpack_from('<QII', d, 8)
    p, srcs = 24, []
    for _ in range(ns):
        sz, mt, n = struct.unpack_from('<QQI', d, p)
        p += 20
        srcs.append((d[p:p + n].decode('utf-8'), sz, mt))
        p += n
    ranges = [struct.unpack_from('<QQQII', d, p + 32 * i)[:4] for i in range(nr)]
    crypt = None
    if d[:8] == ARCK_MAGIC:
        p += 32 * nr
        sz, mt, n = struct.unpack_from('<QQI', d, p)
        crypt = (d[p + 20:p + 20 + n].decode('utf-8'), sz, mt)
    return size, srcs, ranges, crypt


def arcl_problems(path):
    """[] when every source of the linked archive is there with its recorded size and write time; else what is wrong."""
    try:
        size, srcs, ranges, crypt = read_arcl_crypt(path)
    except (OSError, struct.error, UnicodeDecodeError) as e:
        return ['%s cannot be read (%s)' % (path, e)]
    bad = []
    for p, sz, mt in srcs + ([crypt] if crypt else []):
        try:
            if file_stamp(p) != (sz, mt):
                bad.append('%s changed since the link was made (size or date)' % p)
        except OSError:
            bad.append('%s is not there any more' % p)
    if not ranges or sum(r[1] for r in ranges) != size:
        bad.append('%s does not cover the whole archive' % path)
    return bad


class ArclFile(io.RawIOBase):
    """Read-only file over a data.arcl map. The sources are checked (size, write time) when it is opened."""

    def __init__(self, path):
        super().__init__()
        bad = arcl_problems(path)
        if bad:
            raise StaleLink('the shared game data cannot be used: ' + '; '.join(bad) + '. Run the installer again (Repair).')
        self.name = path
        self.size, srcs, self.ranges, crypt = read_arcl_crypt(path)
        self.starts = [r[0] for r in self.ranges]
        regions = read_crypt(crypt[0]) if crypt else {}
        self.files = [open_source(p, regions) for p, _, _ in srcs]
        self.pos = 0

    def readable(self):
        return True

    def seekable(self):
        return True

    def tell(self):
        return self.pos

    def seek(self, off, whence=0):
        self.pos = off if whence == 0 else self.pos + off if whence == 1 else self.size + off
        return self.pos

    def pread(self, off, size):
        import bisect
        size = max(0, min(size, self.size - off))
        out = bytearray()
        k = bisect.bisect_right(self.starts, off) - 1
        while size > 0:
            roff, ln, at, src = self.ranges[k]
            n = min(size, roff + ln - off)
            if src == ZEROS:
                out += bytes(n)
            else:
                f = self.files[src]
                f.seek(at + (off - roff))
                chunk = f.read(n)
                if len(chunk) != n:
                    raise OSError('%s: short read in a source of the linked archive' % self.name)
                out += chunk
            off += n
            size -= n
            k += 1
        return bytes(out)

    def readinto(self, b):
        data = self.pread(self.pos, len(b))
        b[:len(data)] = data
        self.pos += len(data)
        return len(data)

    def read(self, n=-1):
        if n is None or n < 0:
            n = self.size - self.pos
        data = self.pread(self.pos, n)
        self.pos += len(data)
        return data

    def close(self):
        for f in getattr(self, 'files', []):
            f.close()
        super().close()


def arc_form(path):
    """'arc', 'arcl' or None: which form of the archive named by path (…\\data.arc) is there (data.arcp is not read here)."""
    if os.path.isfile(path):
        return 'arc'
    if os.path.isfile(path + 'l'):
        return 'arcl'
    return None


def arc_exists(path):
    return arc_form(path) is not None


def arc_size(path):
    if os.path.isfile(path):
        return os.path.getsize(path)
    return read_arcl(path + 'l')[0]


def open_arc(path):
    """A binary file object for data.arc (path), or for its linked form data.arcl when data.arc is not there."""
    if os.path.isfile(path) or not os.path.isfile(path + 'l'):
        return open(path, 'rb')
    return io.BufferedReader(ArclFile(path + 'l'), buffer_size=1 << 20)
