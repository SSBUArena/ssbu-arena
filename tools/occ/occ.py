"""Arena's own code compiler (occ_opt.c), driven from what Arena's lifter knows.

    m = Module(img, base, funcs, entries, pads, lifter, main=True, tag='main')
    done, left, stats = m.compile(funcs, 'x.obj')      an object with f_<address> (and u_<address>) of the functions it can do
    m.helpers_c()                                      the C of the statements it calls (ow_<tag>_<word>), for clang

Every other function stays with clang, whose C is unchanged: both ends of every call are the same void f_(Ctx *). A DLL that
holds such objects also needs occ_marks.S, assembled with the DLL's own -DR1_GAMEDLL or not (the page marks)."""
import ctypes
import hashlib
import os
import re
import struct
import subprocess
import sys
import tempfile

import occ_tables

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCE = os.path.join(HERE, 'occ_opt.c')
CLANG = os.environ.get('RECOMP_CLANG', r'C:\llvm-9.0.0\bin\clang.exe' if os.name == 'nt' else 'clang')
LINUX = sys.platform.startswith('linux')     # the objects are for the system this runs on (occ_opt.c: sysv, elf)
E_ENTRY = 1
PLAIN, TWO, CATCH = 0, 1, 2            # f_ alone; with landing pads, u_(c, rp); the same entered through nro_catch_call
FLAGS = 15
HELPER_OPT = '-O0'                     # helpers_c() is compiled so, in the build as in the sweep: with a NaN in both operands the first one's comes
                                       # out, as in the cold code Arena compiled so far; -O2 swaps operands (the sweep found it: 26 functions gave another NaN)


def cflags(main):
    """What a cold unit of today's Windows build is compiled with (build_opt.py: EXTRA, GAME_DEFS, compile_big), as far as results
    go; test_occ_build.py compares them with build_opt.py's own."""
    return ['-w', '-ffp-contract=off', '-fno-strict-aliasing', '-DR1_MARK'] + (['-DR1_GAMEDLL', '-DRECOMP_NEON_VEC', '-DRECOMP_NEON_EST'] if main else [])


u8, u32, u64 = ctypes.c_uint8, ctypes.c_uint32, ctypes.c_uint64
REASONS = {1: 'flags', 2: 'host register', 3: 'context slot', 4: 'vector slot', 5: 'xmm', 6: 'call', 7: 'way out', 8: 'jump', 9: 'helper',
           10: 'a store that is not a marked one', 11: 'a page mark', 12: 'no way for it'}


class In(ctypes.Structure):
    _fields_ = [('img', ctypes.c_void_p), ('img_len', u64), ('base', u64), ('fn', ctypes.c_void_p), ('nfn', u64), ('entry', ctypes.c_void_p),
                ('pad', ctypes.c_void_p), ('npad', u64), ('tab', ctypes.c_void_p), ('ntab', u64), ('targets', ctypes.c_void_p),
                ('word', ctypes.c_void_p), ('nword', u64), ('tag', ctypes.c_char_p), ('path', ctypes.c_char_p), ('result', ctypes.c_void_p),
                ('stats', u64 * 8), ('isa', u64), ('count', u64), ('ic', u64), ('spmark', u64), ('open', u64), ('enter', ctypes.c_void_p),
                ('nenter', u64), ('reach', ctypes.c_void_p), ('inl', u64), ('lines', ctypes.c_char_p), ('sysv', u64), ('elf', u64)]


_dll = {}


def source_text(source=None):
    """occ_opt.c and the headers and library lists it is built with (crt), as they count for its name"""
    crt = os.path.join(HERE, 'crt')
    text = b''
    for p in [source or SOURCE] + [os.path.join(crt, n) for n in sorted(os.listdir(crt))]:
        with open(p, 'rb') as f:
            text += f.read().replace(b'\r\n', b'\n')
    return text


def make_dll(source, out, folder):
    """occ_opt.c as a DLL with LLVM alone (no MSVC, no Windows SDK): Windows' own C library through import libraries made here"""
    if LINUX:
        r = subprocess.run([CLANG, '-shared', '-fPIC', '-O2', source, '-o', out], capture_output=True, text=True, errors='replace')
        if r.returncode:
            raise RuntimeError('occ_opt.c did not compile:\n' + r.stdout + r.stderr)
        return
    crt, bins = os.path.join(HERE, 'crt'), os.path.dirname(CLANG)
    lld = os.path.join(bins, 'lld-link.exe') if bins else 'lld-link'
    at = lambda n: os.path.join(folder, n)
    steps = [[lld, '-machine:x64', '-def:' + os.path.join(crt, n + '.def'), '-out:' + at(n + '.lib')] for n in ('ucrtbase', 'ntdll')]
    steps += [[CLANG, '-c', '-O2', '-nostdlibinc', '-isystem', crt, src, '-o', at(o)] for src, o in ((source, 'occ.obj'), (os.path.join(crt, 'fltused.c'), 'flt.obj'))]
    steps += [[lld, '-dll', '-noentry', '-nodefaultlib', '-machine:x64', '-out:' + out, at('occ.obj'), at('flt.obj'), at('ucrtbase.lib'), at('ntdll.lib')]]
    for cmd in steps:
        r = subprocess.run(cmd, capture_output=True, text=True, errors='replace')
        if r.returncode:
            raise RuntimeError('occ_opt.c did not compile:\n' + r.stdout + r.stderr)


def dll(folder=None, source=None):
    """occ_opt.c as a DLL, built in `folder` unless this source's is there."""
    source = source or SOURCE
    if source in _dll:
        return _dll[source]
    folder = folder or os.environ.get('RECOMP_OCC_DIR') or os.path.join(tempfile.gettempdir(), 'arena_occ')
    path = os.path.join(folder, ('occ_opt_%s.so' if LINUX else 'occ_opt_%s.dll') % hashlib.sha256(source_text(source)).hexdigest()[:16])
    if not os.path.exists(path):
        os.makedirs(folder, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=folder) as tmp:
            made = os.path.join(tmp, 'occ_opt.dll')
            make_dll(source, made, tmp)
            try:
                os.replace(made, path)
            except OSError:                                    # (another process put it there first)
                if not os.path.exists(path):
                    raise
    d = ctypes.CDLL(path)
    d.occ_scan.restype = d.occ_compile.restype = u64
    d.occ_scan.argtypes = [ctypes.POINTER(In), ctypes.c_void_p, u64]
    d.occ_compile.argtypes = [ctypes.POINTER(In)]
    _dll[source] = d
    return d


# ---------------------------------------------------------------- the words the compiler has no form for
_X = re.compile(r'c->x\[(\d+)\]')
_SET = re.compile(r'c->x\[(\d+)\] = (?!=)')
_ADD = re.compile(r'c->x\[(\d+)\] \+= ')
_READS = re.compile(r'\bcond\(c,|c->[NZCV]\b(?! = )')
_WRITES = re.compile(r'\b(?:adds|logic)(?:32|64)\(c,|\bfcmp\(c,|\bset_nzcv\(c,|c->[NZCV] = (?!=)')


def statement(lifter, w):
    """The lifter's C for word w (one that does not depend on where it is), or None: guest_unimpl."""
    try:
        return lifter.Fn(lifter.BASE, lifter.BASE + 4, lifter.Env()).lift(w, lifter.BASE)
    except lifter.Unimpl:
        return None


def describe(text):
    """(kind, registers read, written, flags read, written): kind 0 a helper, 1 guest_unimpl, 3 brk, 2 its function stays with clang."""
    if text is None:
        return 1, 0, 0, 0, 0
    if text.startswith('guest_trap("brk"'):
        return 3, 0, 0, 0, 0
    if re.search(r'\bgoto\b|\breturn\b|guest_|call_indirect|\b[fu]_[0-9a-f]{6,}\(', text):
        return 2, 0, 0, 0, 0
    use = defs = 0
    for m in _X.finditer(text):
        use |= 1 << int(m.group(1))                        # (every register it names: a write under a condition may leave the old value)
    for rx in (_SET, _ADD):
        for m in rx.finditer(text):
            defs |= 1 << int(m.group(1))
    return 0, use, defs, FLAGS if _READS.search(text) else 0, FLAGS if _WRITES.search(text) else 0


def _path(p):
    """as the C library's fopen takes it"""
    return p.encode('mbcs') if os.name == 'nt' else os.fsencode(p)


HELPER_HEAD = '#include "runtime.h"\n'


class Module:
    def __init__(self, img, base, funcs, entries, pads, lifter, main, tag, tables=None, more=()):
        """img: the image as loaded (bytes from `base` on); funcs: [(start, size, kind)] that may be compiled here; entries: every
        address with an f_; pads: [(function, landing pad)]; offsets all. lifter: recomp or recomp_nro, set up for the module.
        more: words that a later compile() may find in changed code (the sweep's)."""
        self.base, self.lifter, self.tag, self.main, self.funcs = base, lifter, tag, main, funcs
        self.img = ctypes.create_string_buffer(bytes(img), len(img))
        entry = bytearray(len(img) // 4 + 1)
        for a in entries:
            entry[a >> 2] |= E_ENTRY
        self.entry = (ctypes.c_char * len(entry)).from_buffer(entry)
        self.pads = struct.pack('<%dI' % (2 * len(pads)), *(x for p in sorted(pads) for x in p))
        self.npad = len(pads)
        if tables is None:
            tables = find_tables(img, funcs)
        tabs, targets = [], []
        for sure, unsure in tables:
            for pc, ts in sure.items():
                tabs.append((pc, len(targets), len(ts), 0))
                targets += ts
            tabs += [(pc, 0, 0, 0) for pc in unsure]
        tabs.sort()
        self.ntab = len(tabs)
        self.tabs = struct.pack('<%dI' % (4 * len(tabs)), *(x for t in tabs for x in t))
        self.targets = struct.pack('<%dI' % len(targets), *targets)
        self.words, self.nword, self.text, rows = b'', 0, {}, []
        self.open, self.enter, self.reach, self.source, self.lines = False, b'', None, None, None
        cap = 1 << 22
        out = (u32 * cap)()
        n = dll().occ_scan(ctypes.byref(self._in(funcs)), out, cap)
        if n > cap:
            raise RuntimeError('too many distinct words')
        for w in sorted({0, *out[:n], *more}):
            text = statement(lifter, w)
            kind, use, defs, fuse, fdef = describe(text)
            rows.append(struct.pack('<8I', w, kind, use, defs, fuse, fdef, 0, 0))
            if kind == 0:
                self.text[w] = text
        self.words, self.nword = b''.join(rows), len(rows)

    def _in(self, funcs, path='', result=None):
        s = In()
        s.img, s.img_len, s.base = ctypes.addressof(self.img), len(self.img), self.base
        fn = struct.pack('<%dI' % (3 * len(funcs)), *(x for f in funcs for x in f))
        s._keep = keep = [ctypes.create_string_buffer(b, len(b) or 1) for b in (fn, self.pads, self.tabs, self.targets, self.words, self.enter)]
        s.fn, s.pad, s.tab, s.targets, s.word, s.enter = (ctypes.addressof(k) for k in keep)
        s.nfn, s.npad, s.ntab, s.nword, s.nenter = len(funcs), self.npad, self.ntab, self.nword, len(self.enter) // 4
        s.entry, s.tag, s.path = ctypes.addressof(self.entry), self.tag.encode(), _path(path)
        s.ic, s.spmark, s.open, s.reach = self.main, not self.main, self.open, self.reach
        s.inl = int(os.environ.get('RECOMP_OCC_INL', '0')) if self.main else 0
        s.lines = self.lines and _path(self.lines)
        s.count = os.environ.get('RECOMP_OCC_COUNT') == '1'
        s.sysv = s.elf = LINUX
        if result is not None:
            s.result = ctypes.addressof(result)
        return s

    def compile(self, funcs, path):
        """(functions done, left, stats). A function the compiler's own check refuses is left, never written."""
        result = (u8 * max(1, len(funcs)))()
        s = self._in(funcs, path, result)
        if dll(source=self.source).occ_compile(ctypes.byref(s)) == (1 << 64) - 1:
            raise RuntimeError(path + ' could not be written')
        stats = dict(zip(('insns', 'bytes', 'helper_calls', 'traps', 'refused'), s.stats))
        if s.stats[4]:
            stats['why'] = '%s at %x' % (REASONS.get(s.stats[5], s.stats[5]), s.stats[6])
        return [f for f, r in zip(funcs, result) if not r], [f for f, r in zip(funcs, result) if r], stats

    def helpers_c(self):
        return HELPER_HEAD + ''.join('void ow_%s_%08x(Ctx *c, uint64_t pc) { (void)pc; %s }\n' % (self.tag, w, t) for w, t in sorted(self.text.items()))


def find_tables(img, funcs):
    """The jump tables of these functions, for Module."""
    t, out = occ_tables.Tables(img), []
    for start, size, _kind in funcs:
        code = img[start:start + size]
        if b'\xd6' in code[3::4] and any(w & 0xfffffc1f == 0xd61f0000 for w, in struct.iter_unpack('<I', code)):
            out.append(t.find(start, start + size))
    return out
