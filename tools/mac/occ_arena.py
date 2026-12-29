"""Our own code compiler for macOS on Apple silicon (occ_arm.c), driven from the lifter's analysis.

The C file is compiled once by the build's clang into a library and does everything an instruction at a time; here is what
the lifter knows and it does not: the functions, the landing pads, where each `br` of a jump table goes (jump_tables.py), and
which words of the FP / SIMD space the lifter does not know (it traps there, and so does the code made here)."""
import bisect
import ctypes
import hashlib
import os
import re
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from jump_tables import Tables  # noqa: E402

E_ENTRY, E_IMPORT, E_EXACT, E_SETJMP, E_EXACT_CALLER, E_CAREFUL, E_DEFINED, E_FLIN = 1, 2, 4, 8, 16, 32, 64, 128
LEFT = {1: 'calls setjmp', 3: 'flags over a call', 4: 'a form it does not do',
        5: 'a branch out of the module', 6: 'a jump table not found'}   # (occ_arm.c LEFT_*)
STATS = ('insns', 'host', 'functions', 'slots', 'frames', 'context', 'traps', 'again')
u8, u32, u64, ptr = ctypes.c_uint8, ctypes.c_uint32, ctypes.c_uint64, ctypes.c_void_p


class In(ctypes.Structure):
    _fields_ = [('img', ptr), ('img_len', u64), ('base', u64), ('fn', ptr), ('nfn', u64), ('entry', ptr), ('pad', ptr), ('npad', u64),
                ('catcher', ptr), ('ncatcher', u64), ('tab', ptr), ('ntab', u64), ('targets', ptr), ('bad', ptr), ('nbad', u64),
                ('path', ctypes.c_char_p), ('prefix', ctypes.c_char_p), ('result', ptr), ('stats', u64 * 8), ('missing', ptr),
                ('cmissing', u64), ('nmissing', u64), ('fault', u64), ('way', ptr), ('cway', u64), ('nway', u64), ('stops', u64), ('track', u64), ('vecnan', u64), ('marks', u64)]


def digest():
    h = hashlib.sha256()
    for n in ('occ_arm.c', 'occ_macho.h', 'occ_arena.py', 'jump_tables.py'):
        with open(os.path.join(HERE, n), 'rb') as f:
            h.update(f.read() + b'\0')
    return h.hexdigest()[:16]


_dll = {}


def marks_wanted():
    """The write marks for the rollback (occ_arm.c In.marks): RECOMP_MAC_MARKS, 0 none, 1 strb, 2 stlrb (the default of a build with R1_MARK)."""
    return int(os.environ.get('RECOMP_MAC_MARKS') or (2 if '-DR1_MARK' in os.environ.get('RECOMP_CFLAGS', '').split() else 0))


def dll(folder, test=False):
    """The compiler, built in `folder` unless this source's is there. test: the tests' own (OCC_TEST)."""
    path = os.path.join(folder, 'occ_arm%s_%s.dylib' % ('_test' * test, digest()))
    if path not in _dll:
        if not os.path.exists(path):
            os.makedirs(folder, exist_ok=True)
            tmp = '%s.%d' % (path, os.getpid())
            r = subprocess.run([os.environ.get('RECOMP_CLANG', 'clang'), '-O2', '-w', '-shared', *(['-DOCC_TEST'] if test else []), '-o', tmp,
                                os.path.join(HERE, 'occ_arm.c')], capture_output=True, text=True, errors='replace')
            if r.returncode:
                raise RuntimeError('tools/mac/occ_arm.c did not compile:\n' + r.stdout + r.stderr)
            os.replace(tmp, path)
        d = ctypes.CDLL(path)
        d.occ_words.restype = d.occ_compile.restype = u64
        d.occ_words.argtypes = [ctypes.POINTER(In), ptr, u64]
        d.occ_compile.argtypes = d.occ_flags.argtypes = [ctypes.POINTER(In)]
        d.occ_flags.restype = d.occ_starts.restype = None
        d.occ_outside.restype = u64
        _dll[path] = d
    return _dll[path]


def words(v):
    return struct.pack('<%dI' % len(v), *v)


class Module:
    """A module of the game as occ_arm.c needs it. All places are offsets from base.
    img: its memory; every: [(start, size)] of every lifted function but the import stubs; stubs: those; pads, catchers: the
    landing pads and the functions entered through nro_catch_call; ranges: [(start, size)] of the functions with an exception
    table (everything is in the context at their calls); known(w): whether the lifter has a translation of an FP / SIMD word;
    setjmp: import stubs whose callers stay on clang; exact: functions whose calls need every register in the context."""

    def __init__(self, img, base, every, stubs, pads, catchers, ranges, known, setjmp=(), exact=(), exact_callees=(), folder='.', test=False):
        self.img, self.base, self.every, self.known, self.folder, self.test = bytes(img), base, every, known, folder, test
        self.pads, self.catchers, self.asked, self.track, self.vecnan = sorted(pads), sorted(catchers), {}, 0, 0
        self.marks = marks_wanted()
        size = len(self.img)
        entry = bytearray(size // 4 + 1)
        self.starts = starts = [a for a, _z in every]
        careful = set()
        for a, z in ranges:
            i = max(0, bisect.bisect_right(starts, a) - 1)
            while i < len(starts) and starts[i] < a + z:
                if starts[i] + every[i][1] > a:
                    careful.add(starts[i])
                i += 1
        for some, bit in ((starts, E_ENTRY | E_DEFINED), (stubs, E_ENTRY | E_DEFINED | E_IMPORT), (setjmp, E_SETJMP), (exact, E_EXACT_CALLER),
                          (exact_callees, E_EXACT), (careful, E_CAREFUL)):
            for a in some:
                entry[a >> 2] |= bit
        self.careful = careful
        self.entry = (u8 * len(entry)).from_buffer(entry)
        self.flags_in()

    def _in(self, funcs, tabs=(), targets=(), bad=(), path='', prefix=b'f_'):
        s = In()
        flat = [x for f in funcs for x in f], self.pads, self.catchers, [x for t in tabs for x in t], targets, bad
        s._keep = [ctypes.create_string_buffer(words(v), 4 * len(v) or 1) for v in flat] + [self.img]
        s.fn, s.pad, s.catcher, s.tab, s.targets, s.bad = map(ctypes.addressof, s._keep[:6])
        s.nfn, s.npad, s.ncatcher, s.ntab, s.nbad = len(funcs), len(self.pads), len(self.catchers), len(tabs), len(bad)
        s.img, s.img_len, s.base, s.entry = ctypes.cast(ctypes.c_char_p(self.img), ptr).value, len(self.img), self.base, ctypes.addressof(self.entry)
        s.path, s.prefix, s.track, s.vecnan, s.marks = os.fsencode(path), prefix, self.track, self.vecnan, self.marks
        return s

    def tables(self, funcs):
        T, tabs, targets = Tables(self.img), [], []
        for start, size in funcs:
            code = self.img[start:start + size]
            if b'\x1F\xD6' in code and any(w & 0xFFFFFC1F == 0xD61F0000 for w in struct.unpack('<%dI' % (size // 4), code)):
                at, unresolved = T.of(start, start + size)
                for i, ts in at.items():
                    if ts:
                        tabs.append((start + 4 * i, len(targets), len(ts), 0))
                        targets += sorted(ts)
                tabs += [(pc, 0, 0, 0) for pc in unresolved]
        return sorted(tabs), targets

    def flags_in(self):
        """Marks the functions that read the flags they are entered with (E_FLIN), until nothing changes."""
        some, d = self.every, dll(self.folder, self.test)
        tabs, targets = self.tables(some)
        s, out = self._in(some, tabs, targets), (u8 * max(1, len(some)))()
        s.result = ctypes.addressof(out)
        while True:
            d.occ_flags(ctypes.byref(s))
            new = [a for (a, _z), v in zip(some, out) if v and not self.entry[a >> 2] & E_FLIN]
            for a in new:
                self.entry[a >> 2] |= E_FLIN
            if not new:
                break
        self.flin = [a for (a, _z), v in zip(some, out) if v]

    def unknown(self, funcs):
        """The FP / SIMD words of the functions that the lifter does not know, sorted."""
        s, cap = self._in(funcs), 1 << 18
        while True:
            out = (u32 * cap)()
            n = dll(self.folder, self.test).occ_words(ctypes.byref(s), out, cap)
            if n <= cap:
                break
            cap = n
        for w in out[:n]:
            if w not in self.asked:
                self.asked[w] = self.known(w)
        return sorted(w for w in out[:n] if not self.asked[w])

    def compile(self, funcs, path, prefix='f_', fault=0, stops=False):
        """The object of the functions, at path. (done: their offsets; left: {offset: why}; stats)"""
        tabs, targets = self.tables(funcs)
        s = self._in(funcs, tabs, targets, self.unknown(funcs), path, prefix.encode())
        result, missing = (u8 * max(1, len(funcs)))(), (u32 * 65536)()
        if self.test:
            way = (u32 * (7 * (sum(z for _a, z in funcs) // 4 + 1)))()
            s.stops, s.way, s.cway = stops, ctypes.addressof(way), len(way) // 7
        s.result, s.missing, s.cmissing, s.fault = ctypes.addressof(result), ctypes.addressof(missing), len(missing), fault
        if dll(self.folder, self.test).occ_compile(ctypes.byref(s)) == (1 << 64) - 1:
            raise RuntimeError(path + ' could not be written')
        if self.test:   # (each block's: occ_arm.c In.way)
            self.ways = [tuple(way[7 * i:7 * i + 7]) for i in range(s.nway)]
        if s.nmissing:
            raise RuntimeError('%s: calls to %d places that are no function of the module: %s' % (path, s.nmissing, [hex(self.base + a) for a in missing[:min(8, s.nmissing)]]))
        done = [a for (a, _z), r in zip(funcs, result) if not r]
        return done, {a: LEFT[r] for (a, _z), r in zip(funcs, result) if r}, dict(zip(STATS, s.stats))


def functions(R, starts, folder, nro=False):
    """Every function the lifter R (recomp.py or recomp_nro.py, a module selected) makes: ([(start, size)], its starts), offsets from its base.
    starts: more entries than its own search finds; a function ends at the next of those, not at a branch target found later."""
    d, size = dll(folder), R.TEXT_SIZE
    n = size // 4
    text = (u32 * n).from_buffer_copy(R.IMG, R.FILE_OFF)
    mark = (u8 * (n + 1))()
    d.occ_starts(text, u64(n), int(nro), mark)
    for i in range(R.RELASZ // 24):
        info, addend = struct.unpack_from('<Qq', R.IMG, R.FILE_OFF + R.RELA + i * 24 + 8)
        if info == 0x403 and 0 <= addend < size and addend % 4 == 0:
            mark[addend >> 2] = 1
    for i in range(R.NSYM if nro else (R.STRTAB - R.SYMTAB) // 24):
        info, _, shndx, value = struct.unpack_from('<BBHQ', R.IMG, R.FILE_OFF + R.SYMTAB + i * 24 + 4)
        if shndx and info & 15 == 2 and value % 4 == 0 and value < size:
            mark[value >> 2] = 1
    for a in starts:
        mark[a >> 2] = 1
    first = 0x80 if nro else 0           # (an NRO's header is data)
    for i in range(first // 4):
        mark[i] = 0
    where = lambda v: [4 * m.start() for m in re.finditer(v, bytes(mark)[:n])]  # noqa: E731
    known = where(b'\1')

    def end(a):
        k = bisect.bisect_right(known, a)
        return known[k] if k < len(known) else size
    pending = known
    while pending:
        flat = [x for a in pending for x in (a, end(a) - a)]
        if not d.occ_outside(text, u64(n), (u32 * len(flat))(*flat), u64(len(pending)), mark):
            break
        pending = where(b'\2')
        for a in pending:
            mark[a >> 2] = 3
    return [(a, end(a) - a) for a in where(b'[\1\3]')], known


def module(R, env, every, pads, catchers, ranges, folder, test):
    """The Module of what the lifter R has selected; every: functions()."""
    base = R.BASE
    code, stubs, setjmp = [], {}, []
    for a, z in every:
        plt = env.plt_entry(base + a)
        if plt:
            stubs[a] = plt
            if env.plt_symbol(base + a) in ('setjmp', '_setjmp'):
                setjmp.append(a)
        else:
            code.append((a, z))
    fn = R.Fn(base, base + 4, env)

    def known(w):
        try:
            fn.lift(w, base)
            return True
        except R.Unimpl:
            return False
    m = Module(R.IMG[R.FILE_OFF:], base, code, stubs, pads, catchers, ranges, known, setjmp=setjmp, folder=folder, test=test)
    m.stubs, m.env, m.fn = stubs, env, fn
    if test:   # (the functions with an exclusive load or store, the thread pointer or a system call: few, and this runtime's own)
        m.odd = [(b, z) for b, z in code if any(w & 0x3F000000 == 0x08000000 or w >> 20 in (0xD53, 0xD51) or w & 0xFFE0001F == 0xD4000001
                                                for w in struct.unpack_from('<%dI' % (z // 4), m.img, b))]
    return m


def nro_module(R, nro, base, folder, test=False):
    """A run-time module, by the lifter R (recomp_nro.py)."""
    import nro_eh
    env = R.select(nro, base)
    pads, catchers, fdes = R.eh_info()
    off = lambda v: [a - R.BASE for a in v]  # noqa: E731
    more = os.path.join(os.path.dirname(os.path.abspath(R.__file__)), 'nro_entries.json')    # (compute_starts: entries only seen at run time)
    extra = []
    if os.path.exists(more):
        import json
        with open(more) as f:
            extra = [int(x, 16) for x in json.load(f).get(R.MODULE, [])]
    first = [a for a in off(fdes) + list(R.DYN_ENTRIES) + extra if 0x80 <= a < R.TEXT_SIZE]
    every, starts = functions(R, first, folder, nro=True)
    env.starts = [R.BASE + a for a in starts]
    try:
        ranges = [(f['start'] - R.BASE, f['end'] - f['start']) for f in nro_eh.parse(R.ELF, R.BASE) if f['lsda']]
    except Exception:                    # noqa: BLE001  (eh_info has said so: no tables, no pads)
        ranges = []
    return module(R, env, every, off(pads), [a for a in off(catchers) if 0 <= a < R.TEXT_SIZE], ranges, folder, test)


# Functions of main whose hooks (fighter_sdk/hook_host.c) read registers a plain call does not leave in the context (x19-x28),
# and the places after a call whose hook changes one there. 13.0.4 offsets.
HOOK_READS = [0x37ad390, 0x1a1c070, 0x1ea04d0]           # online_mastery.c ms_num_hook, mp_set_hook; newmodule_host.c nm_h_fmt
HOOK_WRITES = [0x3747b10]                                # rb_rollback.c rbg_gc_hook


def here(a, build):
    """A 13.0.4 code offset in this build, as runtime/hostrt.c's GA() has it."""
    if build == '13.0.4':
        return a
    with open(os.path.join(os.getcwd(), 'hostrt.c')) as f:
        text = f.read()
    table = re.search(r'g_code_%s\[\]\[2\] = \{(.*?)\n\};' % build.replace('.', '_'), text, re.S)
    for x, y in re.findall(r'\{(0x[0-9a-f]+), (0x[0-9a-f]+)\}', table.group(1)):
        if int(x, 16) == a:
            return int(y, 16)
    raise RuntimeError('%x is not in g_code_%s (runtime/hostrt.c)' % (a, build))


def main_module(folder, test=False):
    """main, by the lifter in the current folder (RECOMP_BIN set)."""
    import recomp as R
    import recomp_eh
    info = recomp_eh.parse_main_eh()
    off = lambda v: [a - R.BASE for a in v]  # noqa: E731
    every, starts = functions(R, off(info['starts']), folder)
    env = R.Env()
    env.imports, env.full, env.starts = set(), True, [R.BASE + a for a in starts]
    m = module(R, env, every, off(info['pads']), off(info['catchers']), [(a - R.BASE, z) for a, z in info['ranges']], folder, test)
    build = os.path.basename(os.path.normpath(os.environ.get('RECOMP_BIN', '')))
    places = [here(a, build) for a in HOOK_READS + HOOK_WRITES]
    known = set(starts)
    for a in places[:len(HOOK_READS)]:
        if a not in known:
            raise RuntimeError('%x is no function here (HOOK_READS)' % a)
        m.entry[a >> 2] |= E_IMPORT
    for a in places[len(HOOK_READS):]:
        i = bisect.bisect_right(m.starts, a) - 1
        m.entry[m.starts[i] >> 2] |= E_EXACT_CALLER
    return m
