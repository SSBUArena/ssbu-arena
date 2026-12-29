"""Optimised, side-by-side build of the lifted code (phase P3, plan\\phases\\P3_performance.md).

    python build_opt.py main [jobs]              gen_eh_o2\\*.c -> obj_eh_o2\\*.obj -> ssbu_game_eh_o2.dll (+ .lib)
    python build_opt.py nro [jobs] [module ...]  lift (if needed) + compile + link the script modules into nro_bin_eh_o2\\
    python build_opt.py one <file.c> [limit]     compile one file of the main set, print time and the fallback used
    python build_opt.py sizes <dir>              the largest functions of a generated folder

It does not replace build.py / build_nro.py: it imports them and swaps only the function that runs the compiler,
so dependency checks, linking and names stay theirs. Folders and names come from the same environment variables
(defaults here: RECOMP_GEN=gen_eh_o2 RECOMP_OBJ=obj_eh_o2 RECOMP_DLL=ssbu_game_eh_o2.dll RECOMP_NRO_SUFFIX=_eh_o2).
Run the result with:  RECOMP_GEN=gen_eh_o2 RECOMP_OBJ=obj_eh_o2 RECOMP_DLL=ssbu_game_eh_o2.dll RECOMP_EXE=<exe> python build.py link
                      SSBU_NRO_BIN=nro_bin_eh_o2 <exe> ...

Why a file can take hours at -O1/-O2: a few lifted functions have tens of thousands of instructions (the largest
215,493) in one C function with thousands of labels; several LLVM passes are worse than linear in that. Rule used
here, automatic and bounded in time:
  1. every function longer than OPTNONE_LINES statements is compiled unoptimised (`optnone`), the rest of its file at
     the chosen level; the attribute is given through a generated header (-include), the generated C is untouched;
  2. if a file still exceeds TIME_LIMIT seconds, it is retried with the limit divided by 4, then by 16;
  3. if that still exceeds the time limit, the whole file is compiled at -O0.
Every fallback is printed and written to <obj dir>\\_opt_report.txt.

Since 2026-10-23 (scenario D of speedtest\\speed_report.md, tu_prepare.py) each generated file is compiled as up to two
units: the functions over RECOMP_SPLIT_LINES statements (20000) and, for the game, the functions the coverage campaign
never saw executed in competitive play (coverage\\<game build>.txt, see COVERAGE below) go to <name>_b.c, compiled once
at -O0 into <obj dir>_big\\<name>_b.obj; the rest goes through the rule above as before. The game's units also read only
the declarations of funcs.h they use. The ladder above stays as the safety net of the optimised unit.

Flags: -fno-strict-aliasing as in the -O0 build; -ffp-contract=off (no fused multiply-add can be formed: the -O0 build
never formed one either; fused operations the game asks for are explicit fma() calls); no fast-math; the default x86-64
target (SSE2), so no FMA / AVX instructions are selected.
"""
import collections
import hashlib
import json
import os
import re
import subprocess
import signal
import sys
import threading
import time

os.environ.setdefault('RECOMP_GEN', 'gen_eh_o2')
os.environ.setdefault('RECOMP_OBJ', 'obj_eh_o1')          # P3 (2026-10-09): the set that is the default of build.py
os.environ.setdefault('RECOMP_DLL', 'ssbu_game_eh_o1.dll')
os.environ.setdefault('RECOMP_NRO_SUFFIX', '_eh_o2')

import build          # noqa: E402  (reads the environment at import)
import build_nro      # noqa: E402
import tu_prepare     # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
CLANG = os.environ.get('RECOMP_CLANG', r'C:\llvm-9.0.0\bin\clang.exe')
OPT = os.environ.get('RECOMP_OPT', '-O1')
EXTRA = ['-ffp-contract=off'] + os.environ.get('RECOMP_CFLAGS', '').split()
# (game code +30%, 2026-11-04) switches of runtime.h for the game's code (each =0: the code of before):
#   RECOMP_LANES=0     neon.h's lane loops stay loops (default: written out per lane, RT_LANES; the lanes stay in registers
#                      instead of stack copies the CPU cannot forward; sampled ~15 % of the lifted code's time)
#   RECOMP_FAST_FMAF=0 fmaf is the C library's for every call (default: double arithmetic, the library only for the cases
#                      that need it; the same results bit for bit)
#   RECOMP_ICACHE=0    no cache per indirect call site (default -DRECOMP_ICACHE: a hit calls the function directly
#                      instead of the exe's call_indirect and lookup; the exe turns it on, SSBU_ICACHE=0 off at run time)
# A change of these compiles the game's objects again (stamp _defs.txt in the object folder). RECOMP_ICACHE is given to the
# game's units only (compile_one_main / main_base_flags) and sdklift_gen.c: the script modules have no rt_ic_miss.
RT_DEFS = (([] if os.environ.get('RECOMP_LANES', '1') not in ('', '0') else ['-DRECOMP_LANES_LOOP']) +
           ([] if os.environ.get('RECOMP_FAST_FMAF', '1') not in ('', '0') else ['-DRECOMP_FMAF_LIBM']))
EXTRA += RT_DEFS                                  # every unit, the script modules' too (they include the same headers)
GAME_DEFS = RT_DEFS + (['-DRECOMP_ICACHE'] if os.environ.get('RECOMP_ICACHE', '1') not in ('', '0') else [])
# (rb-8ms 2026-11-12) RECOMP_R1_GAMEDLL=1 (scripts/setup.py, Windows rollback build): the game's units get -DR1_GAMEDLL (runtime.h rt_fmaf's
# exact zero without the library, SSBU_FMAZERO; neon.h includes neon_fast.h for the copies of RECOMP_NF_FNS). Not the script
# modules (EXTRA): r1_fmazero / r1_fastneon live in the game DLL's shim (game_shim_r1.c, which needs -DR1_GAMEDLL in RECOMP_DATA_CFLAGS).
if os.environ.get('RECOMP_R1_GAMEDLL', '') not in ('', '0'):
    GAME_DEFS = GAME_DEFS + ['-DR1_GAMEDLL']
# (NEON generator 2026-11-16) RECOMP_NEON_VEC: the game's units get -DRECOMP_NEON_VEC: neon.h's hot helpers become the whole-register
# vector forms of runtime/neon_vec.h (FMA3 / SSSE3 chosen at run time by game_shim.c, generic x86-64 ways otherwise; Arm's results bit for
# bit, tools/lifter/neon_vec_test.c). (NEON generator 2, 16/11) rules of the generator on the lifted functions before they are compiled
# (tools/lifter/neongen.py, called by tu_prepare.py; only with RECOMP_NEON_VEC, the rewritten statements use neon_vec.h): RECOMP_NEON_CONST
# vector loads from main's read-only data folded to the constants of main.elf and TBL with such an index as a fixed word shuffle;
# RECOMP_NEON_BITS vector bit ops / moves / MOVI / scalar FP results as one 16-byte register write; RECOMP_NEON_EST (-DRECOMP_NEON_EST)
# FRSQRTE / FRECPE / FCVTZS of single-precision lanes as vector code with a table of fpexact.h's estimates (neon_vec.h nv_est).
# (0.2.93) ALL FOUR ON BY DEFAULT on Windows x86-64 (re-measured on 0.2.92 18/12: rollback tick -0.835 ms / -8.4 %, pairs IDENTICAL,
# NEON_0292.md) and on Linux; macOS: only main's NaNs as here, by our compiler there (game_code.neon_parts). Each =0 turns its part off;
# RECOMP_NEON_VEC=0: neon.h exactly as before (the old DLL). The rule lives in game_code.neon_parts, which also puts the parts into the
# game code (a NEON DLL and a plain DLL are never paired). RECOMP_NEON_CHECK=1 (TEST DLL ONLY, slow): every NEON op checked against
# the other way and the old helper while the game runs (counters read by the exe: NEONCHK lines).
import game_code                                  # noqa: E402  (this folder)
_NEON = game_code.neon_parts()
NEON_VEC_ON = 'vec' in _NEON
if NEON_VEC_ON:
    GAME_DEFS = GAME_DEFS + ['-DRECOMP_NEON_VEC'] + (['-DRECOMP_NEON_CHECK'] if 'check' in _NEON else [])
_NG = [n for n in ('const', 'bits') if n in _NEON]
os.environ['RECOMP_NEONGEN'] = ','.join(_NG)
if 'est' in _NEON:
    GAME_DEFS = GAME_DEFS + ['-DRECOMP_NEON_EST']
tu_prepare.neongen.ON_CONST, tu_prepare.neongen.ON_BITS = 'const' in _NG, 'bits' in _NG
# (round 22) RECOMP_SPROMO (tools/lifter/spromo.py, called by tu_prepare.py; test 0.2.94: unset = jem on Windows x86-64, off on Linux /
# macOS; =0 = the prepared code is unchanged): the -O0
# functions' stack reloads served from host variables, every store still made (write-through). jem = jemalloc's range, all, or
# <hex>-<hex>; RECOMP_SPROMO_INLINE=<n> (default 60, 0 = off): the range's functions of <= n statements always_inline into their callers
# of the same unit. On, it is part of the objects' stamp (_defs.txt: turning it on / off compiles everything again, like the NEON parts).
# RECOMP_SPROMO_CHECK=1 (TEST DLL ONLY): each served load also reads memory and counts the differences (rt_nchk, the exe's NEONCHK
# lines; written inline by spromo.py). Round 22: jem = boot main -10 % instructions, -0.46 s warm boot (OTTIMIZZAZIONE_GIOCO_1912 22).
# RECOMP_INLINE=1: the helpers of runtime.h / neon.h / fpexact.h (every guest load / store, flag, NEON op) inlined into the
# lifted code. clang 9 at -O1 runs only the always-inline inliner, so without this each helper is a real call: measured
# 2026-10-13 (private round 15): main thread -25-30 %, audio update 9-17 -> 2-4 ms, per-frame hash identical. Same
# sources, same floating-point flags; a file whose inlined compile fails is compiled again without it (compile_file).
INLINE_FLAG = '-Dinline=__inline__ __attribute__((always_inline))'
INLINE = os.environ.get('RECOMP_INLINE', '0') not in ('', '0')      # the game code only (cmd_main); the script modules keep EXTRA
INLINE_LIMIT = float(os.environ.get('RECOMP_INLINE_LIMIT', '20'))   # seconds an inlined compile may take; longer: the file is compiled without
OPTNONE_LINES = int(os.environ.get('RECOMP_OPTNONE_LINES', '20000'))
TIME_LIMIT = float(os.environ.get('RECOMP_TIME_LIMIT', '180'))
# Scenario D (speedtest 2026-10-23, tu_prepare.py). RECOMP_SPLIT_LINES: functions longer than this go to a unit of their own
# compiled at -O0 (0: one unit per file, as before). Measured: the 22 slowest files of a real build 8417 -> 1837 s; the
# code of those functions is what optnone gave before, the rest of their files now keeps -O1 (no WHOLE FILE -O0 any more).
SPLIT_LINES = int(os.environ.get('RECOMP_SPLIT_LINES', '20000'))
# RECOMP_OWN_DECLS=0: the game's units include the whole funcs.h again (default: only the declarations each one uses,
# ~0.6 s less per unit, identical objects)
OWN_DECLS = os.environ.get('RECOMP_OWN_DECLS', '1') not in ('', '0')
# RECOMP_COVERAGE: the list of the game functions executed in competitive play (guest addresses, one hex number per line;
# no game content): every other function of the game goes to the -O0 unit, executed ones keep today's compile. Default
# coverage\\<game build>.txt beside this script, the game build being the folder name of RECOMP_BIN (setup.py:
# binaries\\13.0.4); 'off' or no list for this build (13.0.5, another dump): only the long-function split. A list whose
# addresses are not functions of this lift (another game build) is not used. Measured on a 48-file sample: 1613 -> 658 s.
COVERAGE = os.environ.get('RECOMP_COVERAGE', '')
# Linux build: address-space limit per compiler, bytes (0: none). Set by limit_memory(): the most one compiler may get.
MEM_LIMIT = 0
# Linux and macOS builds (RECOMP_TARGET linux / macos): the RAM all compilers share, bytes (0: no sharing, as on Windows).
# Each compile reserves an estimate of what it needs before it starts (mem_estimate) and gives it back when it ends, so
# the job count can follow the CPU threads while the few files that need many GB run with fewer beside them. On Linux the
# reservation is also the compiler's address-space limit: a file that passes it is compiled again with twice as much (up
# to MEM_BUDGET) before it takes the next step of the fallback ladder. macOS enforces no limit: there it only paces.
MEM_BUDGET = 0
POSIX_TARGET = os.environ.get('RECOMP_TARGET') in ('linux', 'macos')
DEF = re.compile(r'^(?:static )?void (\w+)\((Ctx \*c(?:, uint64_t rp)?)\) \{$')


def function_sizes(path):
    """[(statements, name, parameters)] for every function defined in a generated C file."""
    out = []
    cur = None
    n = 0
    with open(path, encoding='latin-1') as f:
        for line in f:
            if cur is None:
                m = DEF.match(line.rstrip('\n'))
                if m:
                    cur = (m.group(1), m.group(2))
                    n = 0
            elif line.startswith('}'):
                out.append((n, cur[0], cur[1]))
                cur = None
            else:
                n += 1
    return out


def optnone_header(src, obj, limit):
    """Write <obj>.optnone.h naming the functions of src longer than `limit` statements; returns (path, count, statements)."""
    big = [(n, name, params) for n, name, params in function_sizes(src) if n > limit]
    path = obj[:-4] + '.optnone.h'
    if not big:
        if os.path.exists(path):
            os.remove(path)
        return None, 0, 0
    with open(path, 'w') as f:
        f.write('/* generated by build_opt.py: functions too long to optimise in bounded time */\n#include "runtime.h"\n')
        for n, name, params in big:
            f.write('void %s(%s) __attribute__((optnone, noinline));\n' % (name, params))
    return path, len(big), sum(b[0] for b in big)


def ram_bytes():
    """This machine's RAM in bytes (Linux: /proc/meminfo, macOS: hw.memsize), or 0 when unknown."""
    try:
        if sys.platform == 'darwin':
            return int(subprocess.run(['sysctl', '-n', 'hw.memsize'], capture_output=True, text=True).stdout.strip())
        with open('/proc/meminfo') as f:
            return next(int(l.split()[1]) for l in f if l.startswith('MemTotal:')) << 10
    except (OSError, StopIteration, ValueError):
        return 0


def limit_memory(jobs):
    """Linux and macOS builds: the compilers share RAM - 4 GB (MEM_BUDGET; at least 2 GB). With current clang a lifted file
    can pass 20 GB before its time limit runs out (c_00a3.c: 12 GB after 30 s), which gets processes killed, not slowed
    down; but most files need far less (clang 9 -O1, measured 2026-10-20: 0.13 GB for the median file, 0.9 GB for the
    largest ones, 1.5 GB for c_013a.c), so a fixed share per job ((RAM - 4 GB) / jobs, the rule before) held a 16 GB
    machine to 3 compilers. Linux: a compiler over its reservation fails and is compiled again with twice as much; over the
    whole budget it takes the next step of the fallback ladder, as on a timeout."""
    global MEM_LIMIT, MEM_BUDGET
    if not POSIX_TARGET:
        return
    ram = ram_bytes()
    if not ram:
        return
    MEM_BUDGET = max(2 << 30, ram - (4 << 30))
    if os.environ.get('RECOMP_TARGET') == 'linux':        # macOS: no limit (no prlimit; RLIMIT_AS is not enforced there)
        MEM_LIMIT = MEM_BUDGET
    print('compilers share %.1f GB of RAM (%s); at most %d at once' % (MEM_BUDGET / 2.0 ** 30, 'each held to its reservation'
          if MEM_LIMIT else 'reservations pace them', jobs), flush=True)


MEM_FLOOR = [1536 << 20]                 # the smallest reservation; raised when a file reserved at the floor ran out


def mem_estimate(src, sizes):
    """What one compile of src is expected to need, bytes (a reservation, not a promise): MEM_FLOOR (1.5 GB to begin with)
    at least, 0.75 GB per MB of source, 40 KB per statement of its longest function (the giant functions drive clang's
    memory even when they are compiled unoptimised: c_00a3.c, 215,493 statements). At most MEM_BUDGET."""
    longest = max([n for n, _, _ in sizes] or [0])
    return min(MEM_BUDGET, max(MEM_FLOOR[0], os.path.getsize(src) * 768, longest * (40 << 10)))


def mem_floor_raise(want):
    """Linux: a compile reserved at the floor ran out: this clang needs more for an ordinary file than the floor assumes,
    so the next files start a quarter higher (instead of each running out once)."""
    with _mem_cv:
        if want == MEM_FLOOR[0]:             # (not a large file's own estimate; not already raised by another compile)
            MEM_FLOOR[0] = min(MEM_BUDGET, want + want // 4)


_mem_cv = threading.Condition()
_mem_used = 0
_mem_queue = collections.deque()


def mem_acquire(n):
    """Wait until n bytes of MEM_BUDGET are free, first come first served (a large reservation is not overtaken forever)."""
    global _mem_used
    n = min(n, MEM_BUDGET)                   # (#37) a request above the budget could never be granted and blocked every compile behind it
    me = object()
    with _mem_cv:
        _mem_queue.append(me)
        while _mem_queue[0] is not me or _mem_used + n > MEM_BUDGET:
            _mem_cv.wait()
        _mem_queue.popleft()
        _mem_used += n
        _mem_cv.notify_all()


def mem_release(n):
    global _mem_used
    n = min(n, MEM_BUDGET)                   # (as mem_acquire)
    with _mem_cv:
        _mem_used -= n
        _mem_cv.notify_all()


def out_of_memory(code, out):
    return MEM_LIMIT and code and ('out of memory' in out or 'bad_alloc' in out or 'Cannot allocate memory' in out or code < 0)


OOM = 'out of memory'                    # run_limited's output when the memory limit stopped the compiler


# (fix/setup-0278) SSBU_BUILD_TOOL_GONE=0 (scripts/setup.py passes it on): as 0.2.77, a compiler that cannot be started raises
# out of the compile queue (FileNotFoundError after 16-19 minutes of a player's build: opt.exe / llc.exe / clang.exe went
# missing during the build, most likely taken by an antivirus, and the whole build_opt.py stopped with a traceback). Otherwise
# that unit fails with a clear line, and when it is LLVM 19's opt.exe or llc.exe the remaining optimised units are compiled with
# clang 9 -O1 (compile_pipeline's own fallback: slower code, the same results), said once.
TOOL_GONE_ON = os.environ.get('SSBU_BUILD_TOOL_GONE', '1') not in ('', '0')
TOOL_GONE_CODE = 9009                    # (cmd.exe's "not recognised" code: a compiler that could not be started)
_llvm19_gone = [None]                    # the reason LLVM 19 cannot be used any more in this run, or None
_tool_gone_lock = threading.Lock()


def tool_gone(cmd, e):
    """the output line for a compiler that could not be started; LLVM 19's: the rest of the run goes the clang 9 way"""
    exe = cmd[0]
    msg = ('could not start %s (%s): the file is missing or blocked; an antivirus may have removed it (allow SSBU Arena\'s folder '
           'in it)' % (exe, e))
    if LLVM19 and os.path.normcase(os.path.dirname(os.path.abspath(exe))) == os.path.normcase(os.path.abspath(LLVM19)):
        with _tool_gone_lock:
            if _llvm19_gone[0] is None:
                _llvm19_gone[0] = msg
                print('LLVM 19 %s; the remaining optimised units are compiled with clang 9 -O1 (slower, the same game)' % msg, flush=True)
    return msg


# (fix/setup-0278) unstable memory or CPU. Reports: a module unit failed on "c->X[19] = (uint64_t)(0ULL | c->x[0Y);" where the
# lifter writes "c->x[19] = (uint64_t)(0ULL | c->x[0]);" (bit 5 of 'x' and bit 2 of ']' flipped in the generated C), at every
# Resume, on a PC whose Python also crashed with an access violation in the compile step. The generated code compiles on
# every good PC, so a unit with errors IN THE GENERATED C (gen_* folders, the *_tu units) is compiled once more (its parts
# prepared again by tu_prepare): if it then compiles, or a part comes out different, the PC made two different results
# from one input. If it fails the same way, at the end of the compile the lifter makes those files again (only files
# whose content changed are written): one that comes out different is the same sign. Then the build stops with
# UNSTABLE_MARK (install.py: "memory or CPU unstable", what to do). At most UNSTABLE_MAX units are tried again (more: a real
# problem of the code or of the headers, as before). SSBU_BUILD_UNSTABLE=0 (setup.py passes it on): as 0.2.77.
UNSTABLE_ON = os.environ.get('SSBU_BUILD_UNSTABLE', '1') not in ('', '0')
UNSTABLE_MARK = 'UNSTABLE MEMORY OR CPU'
UNSTABLE_MAX = 8
_SRC_ERR = re.compile(r'^\s*(.+?\.c):\d+:\d+: error: ', re.M)
_unstable = []                           # what showed it
_suspect = {}                            # generated file -> sha1 when it failed twice the same way
_unstable_lock = threading.Lock()
_retried = [0]


def _sha1_file(p):
    try:
        with open(p, 'rb') as f:
            return hashlib.sha1(f.read()).hexdigest()
    except OSError:
        return None


def gen_errors(out):
    """the generated C files clang's errors are in (gen_* folders, the *_tu unit folders), full paths; [] for errors elsewhere"""
    files = []
    for m in _SRC_ERR.finditer(out or ''):
        p = os.path.normpath(m.group(1).strip().replace('/', os.sep))
        parts = os.path.normcase(p).split(os.sep)
        if not any(x.startswith('gen_') or x.endswith('_tu') for x in parts[:-1]):
            continue
        full = p if os.path.isabs(p) else os.path.join(HERE, p)
        if full not in files:
            files.append(full)
    return files


def unit_retry(label, run):
    """run() -> (code, out, secs, note), the compile of one unit; once more when it failed on the generated code (above)"""
    code, out, secs, note = run()
    if code == 0 or not UNSTABLE_ON:
        return code, out, secs, note
    files = gen_errors(out)
    if not files:
        return code, out, secs, note
    with _unstable_lock:
        if _retried[0] >= UNSTABLE_MAX:
            return code, out, secs, note
        _retried[0] += 1
    before = {f: _sha1_file(f) for f in files}
    print('  %s: errors in the generated code (%s): compiled once more' % (label, ', '.join(os.path.basename(f) for f in files[:3])), flush=True)
    code2, out2, secs2, note2 = run()
    changed = [f for f in files if _sha1_file(f) != before[f]]
    why = None
    if changed:
        why = '%s: %s came out different when it was prepared again' % (label, ', '.join(os.path.basename(f) for f in changed[:3]))
    elif code2 == 0:
        why = '%s: the same generated code failed to compile, then compiled' % label
    with _unstable_lock:
        if why:
            _unstable.append(why)
        elif code2 != 0:
            for f in gen_errors(out2) or files:
                _suspect.setdefault(f, _sha1_file(f))
    if why:
        print('  %s: %s' % (UNSTABLE_MARK, why), flush=True)
    return code2, out2, secs + secs2, note2


def _gen_source(f):
    """('main', file in build.GEN) / ('nro', (module, file in its gen folder)) / None for a generated file or a unit part"""
    d, n = os.path.split(f)
    m = re.match(r'^(c_[0-9a-f]+)(?:_b)?\.c$', n)
    if os.path.normcase(os.path.abspath(d)) == os.path.normcase(os.path.abspath(build.GEN)):
        return 'main', f
    if m and os.path.basename(d).endswith('_tu') and os.path.isfile(os.path.join(build.GEN, m.group(1) + '.c')) and \
            os.path.normcase(os.path.basename(d)) == os.path.normcase(os.path.basename(build.OBJ) + '_tu'):
        return 'main', os.path.join(build.GEN, m.group(1) + '.c')
    up = os.path.basename(os.path.dirname(d))
    if up.startswith('gen_nro'):
        return 'nro', (os.path.basename(d), f)
    return None


def relift_check(which, jobs):
    """the generated files that failed twice the same way (_suspect) made again by the lifter ('main' or 'nro'); one that comes
    out different -> _unstable"""
    with _unstable_lock:
        todo = {}                        # generated file -> (module or None, its sha1 when it failed)
        for f in list(_suspect):
            g = _gen_source(f)
            if not g or g[0] != which:
                continue
            mod, src = (None, g[1]) if which == 'main' else g[1]
            if src not in todo:
                todo[src] = (mod, _suspect[f] if src == f else _sha1_file(src))
            del _suspect[f]
    if not todo:
        return
    t0 = time.time()
    if which == 'main':
        print('the generated files that failed twice (%s) are made again by the lifter, to compare' % ', '.join(os.path.basename(f) for f in list(todo)[:4]), flush=True)
        r = subprocess.run([sys.executable, os.path.join(HERE, 'recomp_eh.py'), build.GEN, str(max(1, jobs))], cwd=HERE, capture_output=True, text=True)
        if r.returncode:
            print('  the lifter could not run again (%d): %s' % (r.returncode, (r.stdout + r.stderr).strip()[-300:]), flush=True)
            return
    else:
        mods = sorted(set(v[0] for v in todo.values()))
        print('the generated files of %s that failed twice are made again by the lifter, to compare' % ', '.join(mods), flush=True)
        by = {e['name']: e for e in build_nro.load_map()}
        for mname in mods:
            e = by.get(mname)
            if e and build_nro.lift_subprocess(e, build_nro.module_dirs(e)[0], jobs) is None:
                print('  %s: the lifter could not run again' % mname, flush=True)
                return
    old = {f: v[1] for f, v in todo.items()}
    diff = [f for f, h in old.items() if h is not None and _sha1_file(f) != h]
    print('  lifted again in %.0fs: %d of %d different' % (time.time() - t0, len(diff), len(old)), flush=True)
    if diff:
        with _unstable_lock:
            _unstable.append('%s came out different when the lifter made it again from the same game file' % ', '.join(
                os.path.join(os.path.basename(os.path.dirname(f)), os.path.basename(f)) for f in diff[:3]))


def unstable_end(rc, which, jobs):
    """(SSBU_BUILD_UNSTABLE) at the end of a compile: the re-lift check, then the mark (the build's last line) and exit 1 when
    the PC gave two different results for one input"""
    if not UNSTABLE_ON:
        return rc
    if rc:
        relift_check(which, jobs)
    with _unstable_lock:
        seen = list(_unstable)
    if seen:
        print('%s: %s. The build cannot be trusted on this PC as it is now.' % (UNSTABLE_MARK, '; '.join(seen[:2])[:400]), flush=True)
        return rc or 1
    return rc


def run_limited(cmd, limit, mem=0):
    """Run a compiler with a time limit (and on Linux an address-space limit: mem, else MEM_LIMIT). Returns (exit code,
    output, seconds); the exit code is None when a limit stopped it, the output then OOM for memory and '' for time."""
    t = time.time()
    if MEM_LIMIT:
        cmd = ['prlimit', '--as=%d' % (mem or MEM_LIMIT), '--'] + cmd      # util-linux; inherited by clang's -cc1 child
    try:
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=(os.name != 'nt'))
    except OSError as e:
        if not TOOL_GONE_ON:
            raise
        return TOOL_GONE_CODE, tool_gone(cmd, e), time.time() - t
    try:
        out, _ = p.communicate(timeout=limit)
        out = out.decode('latin-1')[-2000:]
        if out_of_memory(p.returncode, out):
            return None, OOM, time.time() - t
        return p.returncode, out, time.time() - t
    except subprocess.TimeoutExpired:
        if os.name == 'nt':
            subprocess.run(['taskkill', '/PID', str(p.pid), '/T', '/F'], capture_output=True)      # this compiler and its -cc1 child only
        else:
            os.killpg(p.pid, signal.SIGKILL)                     # the clang wrapper's process group
        p.communicate()
        return None, '', time.time() - t


_ladder_lock = threading.Lock()
_ladders = {}


def ladder(objdir):
    """<obj dir>\\_ladder.json: for each file that needed the fallback ladder, the step that succeeded and a hash of what was
    compiled (source, flags, limits). The same file compiled again starts at that step, skipping the time limits it is known
    to exceed (up to 3 x TIME_LIMIT per file); the object is the one the full ladder makes."""
    with _ladder_lock:
        if objdir not in _ladders:
            p = os.path.join(objdir, '_ladder.json')
            try:
                with open(p) as f:
                    _ladders[objdir] = json.load(f)
            except (OSError, ValueError):
                _ladders[objdir] = {}
        return _ladders[objdir]


def ladder_save(objdir, name, key, step):
    with _ladder_lock:
        d = _ladders.setdefault(objdir, {})
        if d.get(name) == [key, step]:
            return
        if step:
            d[name] = [key, step]
        else:
            d.pop(name, None)
        with open(os.path.join(objdir, '_ladder.json'), 'w') as f:
            json.dump(d, f, indent=0, sort_keys=True)


_hints = {}


def hints(objdir):
    """What earlier compiles of the same file took: <obj dir>\\_times.json (this PC) on top of build_hints.json beside this
    script (measured on a full build and shipped). For each object: [sha1 of its source + flags, seconds, inlined]
    (inlined: 1 the inlined compile made the object, 0 it went over RECOMP_INLINE_LIMIT or failed). A first build then
    starts the slowest files first (by time, not size: the tail of the build was a few big files started late) and does
    not spend RECOMP_INLINE_LIMIT seconds on each of the ~400 files known to fall back (20 s x 400 / 12 jobs ~ 11 min).
    A hash that does not match (other lifter output, other flags) is ignored: then the old way (size order, one try)."""
    with _ladder_lock:
        if objdir not in _hints:
            d = {}
            # (os-light-fast) build_hints_<game build>.json: the same for another game build's lift (13.0.5), on top
            ver = os.path.basename(os.path.normpath(os.environ.get('RECOMP_BIN', ''))) if os.environ.get('RECOMP_BIN') else ''
            for p in (os.path.join(HERE, 'build_hints.json'), os.path.join(HERE, 'build_hints_%s.json' % ver) if ver else '',
                      os.path.join(objdir, '_times.json')):
                if not p:
                    continue
                try:
                    with open(p) as f:
                        d.update(json.load(f))
                except (OSError, ValueError):
                    pass
            _hints[objdir] = d
        return _hints[objdir]


def hint_key(src, split=''):
    """split: split_signature() when src is a generated file compiled as parts (the parts follow from it and the split);
    no absolute paths, so the keys of build_hints.json match on every PC (13.0.4 lift, same flags)."""
    with open(src, 'rb') as f:
        return hashlib.sha1(f.read() + repr((OPT, EXTRA, INLINE) + ((PIPE, PIPE_PASSES, PIPE_LLC, PIPE_FE) if PIPE == 'llvm19' else ())).encode() + split.encode()).hexdigest()


def hint_save(objdir, name, key, secs, inlined):
    d = hints(objdir)
    with _ladder_lock:
        d[name] = [key, round(secs, 1), inlined]


def hints_write(objdir):
    """Writes _times.json (the files compiled now plus what was known)."""
    d = _hints.get(objdir)
    if d:
        with open(os.path.join(objdir, '_times.json'), 'w') as f:
            json.dump(d, f, indent=0, sort_keys=True)


def compile_file(src, obj, base_flags, time_limit=None, extra=None):
    """Compile with the fallback ladder. Returns (exit code, output, seconds, description of the fallback or '')."""
    time_limit = time_limit or TIME_LIMIT
    extra = EXTRA if extra is None else extra
    total = 0.0
    objdir, name = os.path.dirname(obj), os.path.basename(obj)
    with open(src, 'rb') as f:
        key = hashlib.sha1(f.read() + repr((OPT, extra, base_flags, OPTNONE_LINES, time_limit) + ((MEM_LIMIT,) if MEM_LIMIT else ())).encode()).hexdigest()
    known = ladder(objdir).get(name)
    first = known[1] if known and known[0] == key else 0
    want = mem_estimate(src, function_sizes(src)) if MEM_BUDGET else 0      # Linux / macOS: this compile's share of RAM
    raised = ''
    tried = None
    for step, limit in enumerate((OPTNONE_LINES, OPTNONE_LINES // 4, OPTNONE_LINES // 16)):
        if step < first:
            continue
        hdr, count, lines = optnone_header(src, obj, limit)
        if step and not count:
            continue
        # Linux / macOS: as many functions unoptimised as in the attempt that just failed is the same set (each limit's set
        # holds the previous one), so the same compile, which fails the same way (c_03d9.c: one function of 77,061
        # statements and the rest under 1,250 ran three identical times into the 180 s limit)
        if POSIX_TARGET and count == tried:
            continue
        tried = count
        cmd = [CLANG, '-c', OPT] + extra + base_flags + (['-include', hdr] if hdr else []) + [src, '-o', obj]
        while True:
            if want:
                mem_acquire(want)
            try:
                code, out, secs = run_limited(cmd, time_limit, want)
            finally:
                if want:
                    mem_release(want)
            total += secs
            if code is None and out == OOM and want and want < MEM_BUDGET:     # Linux: over its reservation, not the budget
                mem_floor_raise(want)
                want = min(MEM_BUDGET, want * 2)
                raised = ' (memory reservation raised to %.1f GB)' % (want / 2.0 ** 30)
                continue
            break
        if code is not None:
            note = ''
            if count:
                note = '%d function(s) over %d statements unoptimised (%d statements)' % (count, limit, lines)
            if code == 0:
                ladder_save(objdir, name, key, step)
            return code, out, total, note + (' (step known from _ladder.json)' if first else '') + raised
    cmd = [CLANG, '-c', '-O0'] + extra + base_flags + [src, '-o', obj]
    if want:
        mem_acquire(want)
    try:
        r = subprocess.run(cmd, capture_output=True, text=True)
    finally:
        if want:
            mem_release(want)
    if r.returncode == 0:
        ladder_save(objdir, name, key, 3)
    return r.returncode, (r.stdout + r.stderr)[-2000:], total, 'WHOLE FILE at -O0 (time limit %.0fs%s exceeded three times)' % (
        time_limit, ' or memory limit %.1f GB' % (MEM_LIMIT / 2.0 ** 30) if MEM_LIMIT else '')


_tries = collections.Counter()
_tries_lock = threading.Lock()
_jobs = [0]


def compile_file_inline(src, obj, base_flags, time_limit=None, key=None):
    """With RECOMP_INLINE: ONE inlined compile with a short time limit (RECOMP_INLINE_LIMIT, 20 s); a file that takes longer
    (the biggest generated files: inlining made the whole game compile 2-4x slower, testers 2026-10-21 "40 min -> over an
    hour") or fails is compiled the normal way (compile_file, its own ladder), so the slowdown per file is bounded. The
    files that compile fast, most of them, keep the faster code. Without RECOMP_INLINE: compile_file.
    key: the hint key (compile_one_main: of the generated file and the split, src being its optimised part)."""
    if not INLINE:
        r = compile_file(src, obj, base_flags, time_limit)
        if r[0] == 0:
            hint_save(os.path.dirname(obj), os.path.basename(obj), key or hint_key(src), r[2], 0)
        return r
    with _tries_lock:
        _tries[obj] += 1
        n = _tries[obj]
    objdir, name = os.path.dirname(obj), os.path.basename(obj)
    key = key or hint_key(src)
    known = hints(objdir).get(name)
    if n == 1 and known and known[0] == key and known[2] == 0:
        code, out, secs, note = compile_file(src, obj, base_flags, time_limit)
        hint_save(objdir, name, key, secs, 0)
        return code, out, secs, 'helpers not inlined (known to go over %.0f s)' % INLINE_LIMIT + ('; ' + note if note else '')
    if n == 1:
        hdr, count, lines = optnone_header(src, obj, OPTNONE_LINES)
        cmd = [CLANG, '-c', OPT] + EXTRA + [INLINE_FLAG] + base_flags + (['-include', hdr] if hdr else []) + [src, '-o', obj]
        want = min(MEM_BUDGET, mem_estimate(src, function_sizes(src)) * 2) if MEM_BUDGET else 0      # (#37) never above the budget: mem_acquire would wait for ever
        if want:
            mem_acquire(want)
        try:
            # a file known to make it inlined (same source and flags) gets room for a busier PC: without it ~30 of the files
            # measured at 15-19 s went over the limit on the next full build and lost the inlined helpers
            limit = max(INLINE_LIMIT, 2 * known[1] + 5) if known and known[0] == key and known[2] == 1 else INLINE_LIMIT
            code, out, secs = run_limited(cmd, limit, want)
        finally:
            if want:
                mem_release(want)
        if code == 0:
            hint_save(objdir, name, key, secs, 1)
            return 0, out, secs, ('%d function(s) over %d statements unoptimised (%d statements)' % (count, OPTNONE_LINES, lines) if count else '')
        code2, out2, secs2, note2 = compile_file(src, obj, base_flags, time_limit)
        if code2 == 0:
            hint_save(objdir, name, key, secs2, 0)
        return code2, out2, secs + secs2, ('helpers not inlined (%s)' % ('over %.0f s' % INLINE_LIMIT if code is None else 'the inlined compile failed')) + ('; ' + note2 if note2 else '')
    return compile_file(src, obj, base_flags, time_limit)      # a retry round (build.py, fewer jobs): the normal way



_report = []                 # the game's lines
_nro_report = []             # the script modules' (the two may be compiled at once: RECOMP_WITH_NRO)


def report(objdir, lines=None):
    lines = _report if lines is None else lines
    if not lines:
        return
    with open(os.path.join(objdir, '_opt_report.txt'), 'a') as f:
        f.write('# %s  %s %s %s  optnone over %d statements, time limit %.0fs\n' % (time.strftime('%Y-%m-%d %H:%M'), CLANG, OPT, ' '.join(EXTRA), OPTNONE_LINES, TIME_LIMIT))
        f.writelines(line + '\n' for line in lines)
    del lines[:]


# ---- reduced LLVM pipeline (speedtest2, 2026-10-24) ------------------------------------------------------------
# RECOMP_PIPE=llvm19 (default when RECOMP_LLVM19 names a folder with LLVM 19's opt.exe and llc.exe; setup.py sets it to
# deps\llvm19): every OPTIMISED unit (game and script modules) is compiled as
#   clang 9 -O1 -Xclang -disable-llvm-passes -emit-llvm   (the same front end, the same C, no LLVM pass yet)
#   opt -passes=PIPE_PASSES                                (helpers inlined bottom-up, then sroa / early-cse / instcombine /
#                                                           simplifycfg: no loop pass, no GVN)
#   llc -O1 -fp-contract=off -mcpu=x86-64                  (the generic x86-64 target of today's build on every PC)
# instead of clang 9 -O1. clang 9's -O1 spent ~76 % of its time in LoopSimplify / LCSSA / LICM / LoopUnswitch on the
# lifted functions and produced 2.4x more x86 instructions (spills); measured 2026-10-24: game compile 1162 s -> 540 s
# (from scratch, 12 jobs), fight fps 82 -> 147 (vs CPU, uncapped), rollback pairs identical (r1+r1 and r1 vs a clang 9
# build), difftest 33486/33486 identical to Unicorn. No time ladder is needed (no file over ~60 s); a unit the pipeline
# cannot compile goes the old way. The -O0 units (tu_prepare 'big') are unchanged. RECOMP_PIPE=clang9: the old way.
LLVM19 = os.environ.get('RECOMP_LLVM19', '')
# Linux: the same pipeline with the opt and llc of the build's own clang (setup.py finds them; the bitcode has to be one they read)
LINUX_TARGET = os.environ.get('RECOMP_TARGET') == 'linux'
TOOL_OPT, TOOL_LLC = ('opt', 'llc') if LINUX_TARGET else ('opt.exe', 'llc.exe')
PIPE = os.environ.get('RECOMP_PIPE') or ('llvm19' if LLVM19 and all(os.path.isfile(os.path.join(LLVM19, n)) for n in (TOOL_OPT, TOOL_LLC)) else 'clang9')
PIPE_PASSES = os.environ.get('RECOMP_PIPE_PASSES', 'cgscc(inline<only-mandatory>,function(sroa,early-cse,instcombine<no-verify-fixpoint>,simplifycfg))')
# RECOMP_LLC_FLAGS: more llc options (default LLC_EXTRA). The lifted functions' loops are the guest's branches, not
# induction-variable loops, so the machine-level loop passes gain little on them and cost most of llc's time (measured
# 2026-10-24, 6 hot game units, -time-passes: llc 24.6 s, of which MachineLICM 3.6 s and its loop analyses; without
# MachineLICM, LSR, machine sinking, the machine scheduler and block placement 12.3 s, objects the same size). The guest's
# block order is kept (no block placement): what the original compiler laid out. '-' : none of them.
LLC_EXTRA = '-disable-machine-licm -disable-lsr -disable-machine-sink -enable-misched=false -disable-block-placement'
PIPE_LLC = ['-O1', '-fp-contract=off', '-mcpu=x86-64'] + (['-relocation-model=pic'] if LINUX_TARGET else []) + [f for f in (os.environ.get('RECOMP_LLC_FLAGS') or LLC_EXTRA).split() if f != '-']
# cx16 (cmpxchg16b, on every x86-64 CPU Windows 10/11 runs on): lets stxp64 (STXP, 16-byte compare-and-swap) be inlined;
# without it a unit holding an STXP had to drop the inlined helpers altogether
PIPE_FE = ['-O1', '-Xclang', '-disable-llvm-passes', '-emit-llvm', '-mcx16']
# (rollback 8 ms) RECOMP_PIPE_SCOPE=1: guest registers kept across guest stores and page marks (ctxscope.py), then these passes.
# (game code +30%, 2026-11-04) on by default (0: off) for the units compiled with the inlined helpers (the game's and
# sdklift_gen.c; the script modules, compiled without them, as before). Measured with PMC sampling (main thread, 20 s of a
# BF fight): game DLL cycles -6% (18.2 -> 17.1 G), instructions -10%; online pair against a DLL without it IDENTICAL.
# The end-to-end measure of 2026-11-04 (r8g, "no gain") was within the run-to-run noise. Compile: ~+30% for those units.
PIPE_SCOPE = os.environ.get('RECOMP_PIPE_SCOPE', '1') not in ('', '0')
PIPE_PASSES2 = os.environ.get('RECOMP_PIPE_PASSES2', 'function(early-cse<memssa>,gvn<no-pre>,dse,instcombine<no-verify-fixpoint>,simplifycfg)')
# (round 10, build option) RECOMP_OPT2_FLAGS: more options for the second opt step (after ctxscope), e.g. the DSE / GVN scan limits
# (LLVM's defaults stop the dead-store and redundant-load walks early in the long lifted functions). Empty = as before.
if LINUX_TARGET and PIPE == 'llvm19' and 'no-scalar-pre' in subprocess.run([os.path.join(LLVM19, TOOL_OPT), '--print-passes'], capture_output=True, text=True).stdout:
    PIPE_PASSES2 = PIPE_PASSES2.replace('gvn<no-pre>', 'gvn<no-scalar-pre>')      # (a newer LLVM's name for it)
    # (29/12) GVN's load PRE off: in the largest functions it alone was 34 of the 50 s of a unit (and 19 % more code there).
    # RECOMP_LOAD_PRE=1: on, as before.
    if os.environ.get('RECOMP_LOAD_PRE', '0') in ('', '0'):
        PIPE_PASSES2 = PIPE_PASSES2.replace('gvn<no-scalar-pre>', 'gvn<no-scalar-pre;no-load-pre>')
PIPE_OPT2 = os.environ.get('RECOMP_OPT2_FLAGS', '').split()
if PIPE_SCOPE:
    import ctxscope


def compile_pipeline(src, obj, base_flags, inline=True, extra=None, time_limit=None):
    """An optimised unit through the reduced pipeline. Returns (exit code, output, seconds, note) like compile_file."""
    extra = EXTRA if extra is None else extra
    bc, bc2 = obj[:-4] + '.fe.bc', obj[:-4] + '.opt.bc'
    total, note = 0.0, ''
    want = min(MEM_BUDGET, mem_estimate(src, function_sizes(src))) if MEM_BUDGET else 0      # Linux: each step's share of the RAM all compilers have
    if _llvm19_gone[0]:                  # (fix/setup-0278, SSBU_BUILD_TOOL_GONE) opt.exe / llc.exe gone during this run: clang 9 -O1
        code, out, secs, note2 = compile_file(src, obj, base_flags, time_limit, extra)
        return code, out, secs, 'LLVM 19 missing, clang 9 -O1' + ('; ' + note2 if note2 else '')
    for inl in ((True, False) if inline else (False,)):
        steps = [[CLANG, '-c'] + PIPE_FE + extra + ([INLINE_FLAG] if inl else []) + base_flags + [src, '-o', bc],
                 [os.path.join(LLVM19, TOOL_OPT), '-passes=' + PIPE_PASSES, bc, '-o', bc2],
                 [os.path.join(LLVM19, TOOL_LLC), '-filetype=obj'] + PIPE_LLC + [bc2, '-o', obj + '.part']]      # (renamed at the end)
        ll, ll2 = obj[:-4] + '.a.ll', obj[:-4] + '.b.ll'
        if PIPE_SCOPE and inline:       # (rollback 8 ms) ctxscope.py: textual IR, the alias information, then the passes that use it
            steps[1] = [os.path.join(LLVM19, TOOL_OPT), '-S', '-passes=' + PIPE_PASSES, bc, '-o', ll]
            steps[2:2] = ['scope', [os.path.join(LLVM19, TOOL_OPT), '-passes=' + PIPE_PASSES2] + PIPE_OPT2 + [ll2, '-o', bc2]]
        code, out = 0, ''
        for cmd in steps:
            if cmd == 'scope':
                t0 = time.time()
                with open(ll, encoding='latin-1', newline='') as f:
                    txt = f.read()
                with open(ll2, 'w', encoding='latin-1', newline='') as f:
                    f.write(ctxscope.annotate(txt))
                total += time.time() - t0
                continue
            if want:
                mem_acquire(want)
            try:
                code, out, secs = run_limited(cmd, time_limit or TIME_LIMIT)
            finally:
                if want:
                    mem_release(want)
            total += secs
            if code != 0:
                break
        # (fix/install-launcher-errors) llc writes its object in place: one stopped half-way (Stop, a time limit's taskkill) stayed as
        # a short .obj newer than its source, which the next run kept and the linker refused ("unknown file type"). Written as
        # .obj.part, the object is the .obj only once llc ended well.
        if code == 0 and os.path.exists(obj + '.part'):
            os.replace(obj + '.part', obj)
        for f in (bc, bc2, ll, ll2, obj + '.part'):
            if os.path.exists(f):
                os.remove(f)
        if code == 0:
            return 0, out, total, note
        note = 'helpers not inlined (the inlined compile failed)' if inl else note
        if _llvm19_gone[0]:              # (no second try without the helpers: the same tool is missing)
            break
    code, out, secs, note2 = compile_file(src, obj, base_flags, time_limit, extra)
    return code, out, total + secs, 'reduced pipeline failed, clang 9 -O1' + ('; ' + note2 if note2 else '')


# (game code +30%, 2026-11-04) RECOMP_SDK_PIPE (default 1; 0: clang 9 -O1 as before): sdklift_gen.c, the lifted SDK code
# among the DLL's data objects, through the reduced pipeline with the helpers inlined, like the game's units. It holds
# the guest's memcpy / memset and the mutexes, which the game calls all the time; build.compile_game_data compiled it
# with clang 9 -O1 without RECOMP_INLINE, so every guest load / store / page mark / flag in it was a real call (sampled:
# ~7-11 % of the game DLL's time in that file and its helper calls). The same C: the results do not change.
SDK_PIPE = os.environ.get('RECOMP_SDK_PIPE', '1') not in ('', '0')
_compile_game_data_c9 = build.compile_game_data


def compile_sdk_parts(objdir, shim):
    """RECOMP_OCC=1 (scripts/setup.py: its default on Windows): sdklift_gen.c in several files side by side (tools/occ/occ_sdk.py), each as below."""
    import concurrent.futures
    game_code.occ_build()
    import occ_sdk
    if not INLINE:
        raise SystemExit('RECOMP_OCC needs the inlined helpers (RECOMP_INLINE=1)')
    tu, here = objdir + '_tu', build.HERE
    os.makedirs(tu, exist_ok=True)
    base = ['-w', '-fno-strict-aliasing', '-DSDKLIFT_GEN', '-I', here, '-I', build.GEN] + build.NOCRT_FLAGS + build.PLAT_FLAGS
    extra = ['-ffp-contract=off'] + os.environ.get('RECOMP_DATA_CFLAGS', '').split() + GAME_DEFS
    heads = hashlib.sha256()
    for n in sorted(n for n in os.listdir(here) if n.endswith('.h')) + ['build.py', 'build_opt.py']:
        with open(os.path.join(here, n), 'rb') as f:
            heads.update(n.encode() + f.read())
    with open(os.path.join(here, 'sdklift_gen.c'), encoding='utf-8') as f:
        parts = occ_sdk.split(f.read(), 8)

    def one(k):
        src, obj = os.path.join(tu, 'sdklift_gen_%d.c' % k), os.path.join(objdir, 'sdklift_gen_%d.obj' % k)
        want = hashlib.sha256((heads.hexdigest() + repr((base, extra, PIPE_SCOPE) + (() if PIPE == 'llvm19' else (PIPE,))) + parts[k]).encode()).hexdigest()
        try:
            with open(obj + '.txt') as f:
                if f.read() == want and os.path.exists(obj):
                    return obj, None
        except OSError:
            pass
        with open(src, 'w', encoding='utf-8') as f:
            f.write(parts[k])
        if PIPE == 'llvm19':
            code, out, _secs, note = compile_pipeline(src, obj, base, True, extra)
        else:                                # (no LLVM 19 here, or taken by an antivirus: clang 9 -O1, the same game)
            code, out, _secs, note = compile_file(src, obj, base, None, extra)
        if code:
            return obj, 'sdklift_gen_%d.c: %s' % (k, (out or '')[-2000:])
        if note:                             # (another compiler had to do it: made again by the next build)
            print('  sdklift_gen_%d.c: %s' % (k, note), flush=True)
        else:
            with open(obj + '.txt', 'w') as f:
                f.write(want)
        return obj, None
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        waits = [pool.submit(one, k) for k in range(len(parts))]
        objs = _compile_game_data_c9(objdir, shim)
        rows = [w.result() for w in waits]
    for _obj, bad in rows:
        if bad:
            print('FAILED ' + bad, flush=True)
    return None if objs is None or any(bad for _o, bad in rows) else [o for o in objs if not os.path.basename(o).startswith('sdklift_gen_')] + [o for o, _bad in rows]


def compile_game_data_sdk(objdir, shim):
    if os.environ.get('RECOMP_OCC', '') not in ('', '0'):
        return compile_sdk_parts(objdir, shim)
    src, obj = os.path.join(build.HERE, 'sdklift_gen.c'), os.path.join(objdir, 'sdklift_gen.obj')
    stamp = os.path.join(objdir, '_sdk_pipe.txt')
    on = SDK_PIPE and PIPE == 'llvm19' and INLINE and os.path.exists(src)
    if not on:
        if os.path.exists(stamp):            # switched off: the object of the pipeline is compiled again the old way
            for p in (stamp, obj):
                if os.path.exists(p):
                    os.remove(p)
        return _compile_game_data_c9(objdir, shim)
    os.makedirs(objdir, exist_ok=True)
    here = build.HERE
    newest = max([os.path.getmtime(os.path.join(here, h)) for h in os.listdir(here) if h.endswith('.h')] +
                 [os.path.getmtime(src), os.path.getmtime(os.path.abspath(build.__file__))])
    want = 'llvm19 inline ' + (' '.join(GAME_DEFS + (['scope'] if PIPE_SCOPE else []) + (['r1scope'] if PIPE_SCOPE and os.environ.get('RECOMP_R1SCOPE', '0') not in ('', '0') else [])) or 'none')
    try:
        have = open(stamp).read().strip()
    except OSError:
        have = None
    if not (have == want and os.path.exists(obj) and os.path.getmtime(obj) >= newest):
        base = ['-w', '-fno-strict-aliasing', '-DSDKLIFT_GEN', '-I', here, '-I', build.GEN] + build.NOCRT_FLAGS + build.PLAT_FLAGS
        extra = ['-ffp-contract=off'] + os.environ.get('RECOMP_DATA_CFLAGS', '').split() + GAME_DEFS
        code, out, secs, note = compile_pipeline(src, obj, base, True, extra)
        if code == 0 and not note:
            with open(stamp, 'w') as f:
                f.write(want + '\n')
            print('  sdklift_gen.c: reduced pipeline, helpers inlined (%.0f s)' % secs, flush=True)
        else:                                # anything but the plain pipeline: the old way
            print('  sdklift_gen.c: the reduced pipeline failed (%s): clang 9 -O1' % (note or (out or '')[-300:]), flush=True)
            for p in (stamp, obj):
                if os.path.exists(p):
                    os.remove(p)
    return _compile_game_data_c9(objdir, shim)


build.compile_game_data = compile_game_data_sdk


# ---- scenario D: the -O0 unit (tu_prepare.py) -------------------------------------------------------------------
_cov = []
_split_stats = {}
_nro_split_stats = {}             # the same for the script modules
_split_lock = threading.Lock()


def coverage():
    """(set of executed guest addresses, sha1 of the list) for this game build, or None (see COVERAGE). Read once."""
    if _cov:
        return _cov[0]
    path = COVERAGE
    if not path:
        ver = os.path.basename(os.path.normpath(os.environ.get('RECOMP_BIN', ''))) if os.environ.get('RECOMP_BIN') else ''
        path = os.path.join(HERE, 'coverage', ver + '.txt') if ver else ''
    res = None
    if path and path != 'off' and os.path.isfile(path):
        with open(path, 'rb') as f:
            data = f.read()
        lines = (l.strip() for l in data.decode('ascii', 'replace').splitlines())
        addrs = set(int(l, 16) for l in lines if l and not l.startswith('#'))
        have = set(int(n[2:], 16) for n in tu_prepare.decls(build.GEN) if n and n[:2] in ('f_', 'u_'))
        hit = len(addrs & have) / float(max(1, len(addrs)))
        if hit < 0.98:                   # another game build's list (addresses moved): not this lift's functions
            print('coverage list %s: only %.1f%% of its %d addresses are functions of this lift: not used (only the split of '
                  'functions over %d statements)' % (path, 100 * hit, len(addrs), SPLIT_LINES), flush=True)
        else:
            # the digest is of the addresses, not of the file's bytes: a checkout with CRLF line ends is the same list
            # (it is part of the hint keys of build_hints.json)
            res = (addrs, hashlib.sha1(' '.join('%x' % a for a in sorted(addrs)).encode()).hexdigest())
            print('coverage list %s: %d executed functions; the %d never executed in competitive play are compiled at -O0 '
                  '(nothing is removed)' % (path, len(addrs & have), len(have - addrs)), flush=True)
    elif path != 'off':
        print('no coverage list for this game build (%s): only the functions over %d statements get the -O0 unit'
              % (path or 'RECOMP_BIN not set', SPLIT_LINES), flush=True)
    _cov.append(res)
    return res


def cold(name):
    """True for a game function (f_ / u_<guest address>) the coverage list does not hold."""
    cov = coverage()
    if cov is None or name[:2] not in ('f_', 'u_'):
        return False
    try:
        return int(name[2:], 16) not in cov[0]
    except ValueError:
        return False


def split_signature():
    """What decides the parts of a game file besides its text: part of its hint key and of obj dir\\_split.txt."""
    cov = coverage()
    return repr((tu_prepare.VERSION, SPLIT_LINES, OWN_DECLS, cov[1] if cov else None))


def split_on():
    return bool(SPLIT_LINES or OWN_DECLS or coverage())


def compile_big(src, obj, base_flags, extra=None):
    """The -O0 unit: one compile, no time limit (the largest, 215,493 statements, takes well under a minute at -O0).
    WITHOUT the inlined helpers (RECOMP_INLINE): forced inlining at -O0 copies every guest load / store / flag helper
    unoptimised into its caller - the first full build with them made a 1766 MB game DLL instead of 675 MB (2026-10-23).
    Without them the code is what optnone / the WHOLE FILE -O0 fallback gave before (that path never inlined either)."""
    os.makedirs(os.path.dirname(obj), exist_ok=True)
    cmd = [CLANG, '-c', '-O0'] + (EXTRA if extra is None else extra) + base_flags + [src, '-o', obj]
    want = mem_estimate(src, function_sizes(src)) if MEM_BUDGET else 0
    if want:
        mem_acquire(want)
    try:
        return run_limited(cmd, None, want)
    finally:
        if want:
            mem_release(want)


def compile_split(src, obj, base_flags, opt_compile, cold_fn, own_decls, key=None, agg=None, defer=False, neon=True):
    """src compiled as its parts (tu_prepare.prepare): the optimised one by opt_compile(part, obj) -> (code, out, secs,
    note), the -O0 one into <obj dir>_big\\<name>_b.obj (build.py / build_nro.py link it beside obj and delete it whenever
    the file is compiled again or is gone). If the -O0 unit does not compile, the file is compiled whole the old way.
    defer: the -O0 part is only written (the game's cold phase compiles it in a unit with other files', cold_phase).
    neon: tu_prepare's NEON generator rules (False for the script modules, see nro_split_signature)."""
    objdir, name = os.path.dirname(obj), os.path.basename(obj)[:-4]
    bobj = os.path.join(objdir + '_big', name + '_b.obj')
    stats = {}
    parts = tu_prepare.prepare(src, objdir + '_tu', SPLIT_LINES, cold_fn, own_decls, stats, neon=neon)
    big = next((p for p, k in parts if k == 'big'), None)
    code, out, secs, note = opt_compile(parts[0][0], obj)
    if code != 0 or not big:
        if os.path.exists(bobj):
            os.remove(bobj)
        return code, out, secs, note
    if defer:
        agg = _split_stats if agg is None else agg
        with _split_lock:
            for why, (n, st) in stats.items():
                s = agg.setdefault(why, [0, 0, 0])
                s[0] += n
                s[1] += st
            agg.setdefault('files', [0, 0, 0])[0] += 1
        return code, out, secs, note
    bcode, bout, bsecs = compile_big(big, bobj, base_flags)
    if key:
        hint_save(objdir, name + '_b.obj', key, bsecs, 0)
    agg = _split_stats if agg is None else agg
    with _split_lock:
        for why, (n, st) in stats.items():
            s = agg.setdefault(why, [0, 0, 0])
            s[0] += n
            s[1] += st
        agg.setdefault('files', [0, 0, 0])[0] += 1
        agg['files'][2] += bsecs
    what = ', '.join('%d %s (%d statements)' % (n, {'long': 'long', 'cold': 'never executed'}[w], st) for w, (n, st) in sorted(stats.items()))
    note = (note + '; ' if note else '') + '-O0 unit %.0fs: %s' % (bsecs, what)
    if bcode == 0:
        return code, out, secs + bsecs, note
    if os.path.exists(bobj):
        os.remove(bobj)
    print('  %s: the -O0 unit did not compile (%s): the file is compiled whole' % (os.path.basename(src), (bout or '').strip()[-300:]), flush=True)
    code, out, secs2, note2 = compile_file(src, obj, base_flags)
    return code, out, secs + bsecs + secs2, 'split failed, whole file' + ('; ' + note2 if note2 else '')


# ---- main: build.compile_one replaced -------------------------------------------------------------------------
def compile_one_main(name):
    src = os.path.join(build.GEN, name)
    obj = os.path.join(build.OBJ, name[:-2] + '.obj')
    base = ['-w', '-fno-strict-aliasing', '-I', HERE, '-I', build.GEN] + build.NOCRT_FLAGS + build.PLAT_FLAGS + GAME_DEFS
    if split_on():
        key = hint_key(src, split_signature())
        opt_compile = ((lambda part, o: compile_pipeline(part, o, base, INLINE)) if PIPE == 'llvm19' else
                       (lambda part, o: compile_file_inline(part, o, base, key=key)))
        code, out, secs, note = unit_retry(name, lambda: compile_split(src, obj, base, opt_compile, cold, OWN_DECLS, key, defer=MAIN_UNITY > 1))
        if code == 0 and PIPE == 'llvm19':
            # the reduced pipeline's time (compile_pipeline keeps no hint of its own): the next build starts the slowest first
            hint_save(build.OBJ, name[:-2] + '.obj', key, secs, 1)
        _prepared_now.add(name)                  # (its parts are this run's: one missing means the file has none)
        if MAIN_UNITY > 1:
            cold_ready(name)
        if code == 0 and TU_DROP:
            tu_drop([os.path.join(build.OBJ + '_tu', name)])          # its optimised part (the -O0 one: cold_unit)
    else:
        code, out, secs, note = unit_retry(name, lambda: compile_file_inline(src, obj, base))
    # (the -O0 unit alone is not worth a line: most files have one with the coverage list)
    if (note and not note.startswith('-O0 unit')) or secs > 60:
        line = '%-12s %6.0fs  %s' % (name, secs, note)
        _report.append(line)
        print('  ' + line, flush=True)
    return name, code, out, secs


# RECOMP_MAIN_UNITY (default 8): the game's -O0 parts (tu_prepare 'big': the long functions and the code never executed in
# competitive play, ~824 of the 1161 files) are compiled after the optimised units, in units of this many consecutive
# files (by name; <obj dir>_big\\g_<first>_b.obj from <obj dir>_tu\\g_<first>_b.c, which #includes the parts). Each part
# alone paid the compiler's start and the parse of runtime.h / neon.h / fpexact.h; the groups are fixed, so the objects
# are the same on every PC. 1: each part compiled alone, right after its file's optimised unit, as before.
MAIN_UNITY = max(1, int(os.environ.get('RECOMP_MAIN_UNITY') or 8))


def cold_groups():
    """[(unit name, [generated file names])] of the game's cold phase."""
    names = sorted(n for n in os.listdir(build.GEN) if n.startswith('c_') and n.endswith('.c'))
    return [('g_' + grp[0][:-2], grp) for grp in (names[i:i + MAIN_UNITY] for i in range(0, len(names), MAIN_UNITY))]


_cold_lock = threading.Lock()
_cold_pending = {}            # unit -> set of its files still to compile in this run (the in-queue trigger, cold_ready)
_cold_group_of = {}           # file name -> unit


def cold_unit(unit, grp, base, run=None):
    """One -O0 unit of the game: its files' parts on disk -> <obj>_tu\\<unit>_b.c -> <obj>_big\\<unit>_b.obj when missing
    or older than the parts or the headers. Returns (compiled, failed, seconds).
    (os-light-fast) Parts removed after the unit was compiled (RECOMP_TU_DROP, cold_seal): its record (<unit>_b.parts) says
    which files had one and what the unit was made from; the unit stands while that is unchanged, else the removed parts
    are made again from the lifted C (tu_prepare, the same text) and the unit is compiled as before."""
    tu, bigdir = build.OBJ + '_tu', build.OBJ + '_big'
    newest = max(os.path.getmtime(os.path.join(HERE, h)) for h in build.GEN_HEADERS)
    bobj, bunit = os.path.join(bigdir, unit + '_b.obj'), os.path.join(tu, unit + '_b.c')
    rec, again = cold_record(unit), []
    part = lambda n: os.path.join(tu, n[:-2] + '_b.c')
    missing = [n for n in grp if n not in _prepared_now and not os.path.exists(part(n))]
    if rec and rec.get('files') == grp:
        # (a part listed by the record is gone also when its file was compiled earlier in this run: cold_ready made and
        # sealed the unit, and cold_phase sees it again; the key says whether the unit is still what the C makes)
        gone = [n for n in rec.get('parts', []) if not os.path.exists(part(n))]
        if (gone or not rec.get('parts')) and os.path.exists(bobj) == bool(rec.get('parts')) and rec.get('key') == cold_key(grp):
            if TU_DROP:
                tu_drop([part(n) for n in grp] + [bunit])
            return False, False, 0.0
        again = cold_parts_again([n for n in gone if n not in _prepared_now])
    elif TU_DROP and missing:
        # no record of the group as it is now (an install built before the records, or the lift added a file and the groups
        # moved): every missing part is made again, so the unit never holds only some of its files' -O0 code
        again = cold_parts_again(missing)
    parts = [p for p in (part(n) for n in grp) if os.path.exists(p)]
    if not parts:
        for p in (bobj, bunit, os.path.join(bigdir, unit + '_b.parts')):
            if os.path.exists(p):
                os.remove(p)
        if TU_DROP:
            cold_seal(unit, grp, [])                        # (a group with no -O0 code: recorded, not made again next time)
        tu_drop(again)
        return False, False, 0.0
    os.makedirs(bigdir, exist_ok=True)
    tu_prepare._write_if_changed(bunit, build_nro.unity_text(parts))
    tu_drop(again)                                          # (their optimised parts: those objects are current)
    if os.path.exists(bobj) and os.path.getmtime(bobj) >= max([os.path.getmtime(p) for p in parts] + [newest, os.path.getmtime(bunit)]):
        if TU_DROP:
            cold_seal(unit, grp, parts)
        return False, False, 0.0
    def once():
        c, o, s = (run or (lambda fn, *a: fn(*a)))(compile_big, bunit, bobj, base)
        return c, o, s, ''
    code, out, secs, _ = unit_retry(unit + '_b', once)       # (fix/setup-0278, SSBU_BUILD_UNSTABLE)
    if code != 0:
        if os.path.exists(bobj):
            os.remove(bobj)
        print('FAILED %s\n%s' % (unit, (out or '')[-2000:]), flush=True)
    elif TU_DROP:
        cold_seal(unit, grp, parts)
    with _split_lock:
        _split_stats.setdefault('files', [0, 0, 0])[2] += secs
    return True, code != 0, secs


# (os-light-fast) RECOMP_TU_DROP=1 (scripts/setup.py with cleanup level A, the light install): the units tu_prepare writes
# (<obj dir>_tu, ~1.3 GB of C for the game and ~0.5 GB for the modules) are deleted as soon as their objects are made: a
# game file's optimised part after its compile (compile_one_main), its -O0 part and the group's -O0 unit after that unit
# (cold_seal, which first writes the unit's record), a module unit's parts after both its objects (run_clang_nro). A later
# build that compiles a file prepares its parts again from the lifted C, as always; the -O0 unit of a group whose parts are
# gone is made again from all its files (cold_unit). Off (default): the units stay, as before.
TU_DROP = os.environ.get('RECOMP_TU_DROP', '') not in ('', '0')
_hdr_digest = []
_prepared_now = set()         # game files whose parts compile_split wrote in this run
_cold_keys = {}               # cold_key of each group, once a run


def tu_drop(paths):
    for p in paths:
        try:
            os.remove(p)
        except OSError:
            pass


def cold_key(grp):
    """what a game -O0 unit is made of: the split (coverage list, limits), the headers, its files' lifted C"""
    if not _hdr_digest:
        h = hashlib.sha1()
        for n in sorted(build.GEN_HEADERS):
            with open(os.path.join(HERE, n), 'rb') as f:
                h.update(n.encode() + b'\0' + f.read())
        _hdr_digest.append(h.hexdigest())
    memo = tuple(grp)
    if memo in _cold_keys:                                  # (the lifted C does not change during a run)
        return _cold_keys[memo]
    h = hashlib.sha1((split_signature() + _hdr_digest[0] + repr(sorted(EXTRA))).encode())
    for n in grp:
        with open(os.path.join(build.GEN, n), 'rb') as f:
            h.update(n.encode() + b'\0' + f.read())
    _cold_keys[memo] = h.hexdigest()
    return _cold_keys[memo]


def cold_record(unit):
    try:
        with open(os.path.join(build.OBJ + '_big', unit + '_b.parts'), encoding='utf-8') as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def cold_seal(unit, grp, parts):
    """the record of a compiled -O0 unit (its files, those that had a part, cold_key), then its parts and unit removed"""
    have = set(os.path.basename(p)[:-4] + '.c' for p in parts)          # c_XXXX_b.c -> c_XXXX.c
    rec = {'files': grp, 'parts': [n for n in grp if n in have], 'key': cold_key(grp)}
    p = os.path.join(build.OBJ + '_big', unit + '_b.parts')
    os.makedirs(os.path.dirname(p), exist_ok=True)          # (a new build whose first finished group has no -O0 code: no unit made the folder yet)
    with open(p + '.tmp', 'w', encoding='utf-8') as f:
        json.dump(rec, f)
    os.replace(p + '.tmp', p)
    tu_drop(list(parts) + [os.path.join(build.OBJ + '_tu', unit + '_b.c')])


def cold_parts_again(names):
    """the -O0 parts of these game files made again from the lifted C (tu_prepare.prepare, as compile_split does); returns
    the optimised parts it wrote (not needed: the caller removes them)"""
    tu, opt = build.OBJ + '_tu', []
    for n in names:
        src = os.path.join(build.GEN, n)
        if os.path.isfile(src):
            parts = tu_prepare.prepare(src, tu, SPLIT_LINES, cold, OWN_DECLS, {})
            opt += [p for p, k in parts if k == 'opt' and p != src]
    if names:
        print('  -O0 unit: the parts of %d file(s) made again (removed after the last build)' % len(names), flush=True)
    return opt


def main_base_flags():
    return ['-w', '-fno-strict-aliasing', '-I', HERE, '-I', build.GEN] + build.NOCRT_FLAGS + build.PLAT_FLAGS + GAME_DEFS


def cold_begin(todo):
    """build.cmd_compile tells which files it compiles: a unit whose files are all through compile_one_main (their parts
    written) is compiled right then, inside the queue (cold_ready), not in a phase of its own at the end."""
    todo = set(todo)
    with _cold_lock:
        _cold_pending.clear()
        _cold_group_of.clear()
        for unit, grp in cold_groups():
            left = set(grp) & todo
            if left:
                _cold_pending[unit] = left
                for n in grp:
                    _cold_group_of[n] = unit


def cold_ready(name):
    """After name's optimised unit: compiles its -O0 unit when name was the last file of the unit still to do."""
    with _cold_lock:
        unit = _cold_group_of.get(name)
        left = _cold_pending.get(unit)
        if left is None:
            return
        left.discard(name)
        if left:
            return
        del _cold_pending[unit]
        grp = sorted(n for n, u in _cold_group_of.items() if u == unit)
    cold_unit(unit, grp, main_base_flags())


def cold_phase(jobs, run=None):
    """After the game's compile: the -O0 units still missing or stale (none of a unit's files was compiled this time, one
    failed, another RECOMP_MAIN_UNITY) are compiled; units of another size and the single files' -O0 objects are removed.
    run(fn, *args): how each compile is run (the shared slots of RECOMP_WITH_NRO), default directly. Returns failures."""
    bigdir = build.OBJ + '_big'
    os.makedirs(bigdir, exist_ok=True)
    groups = cold_groups()
    # (not part of the split stamp: a build whose -O0 parts were compiled one per file, or in units of another size, keeps
    # its optimised objects; its parts are on disk, so only the -O0 units are made again)
    units = set(unit + '_b.obj' for unit, _ in groups)
    for n in os.listdir(bigdir):
        if n.endswith('_b.obj') and (not n.startswith('g_') or n not in units):
            os.remove(os.path.join(bigdir, n))
    base = main_base_flags()
    failed, done, cpu = [], [0], [0.0]
    t0 = time.time()

    def one(t):
        unit, grp = t
        compiled, bad, secs = cold_unit(unit, grp, base, run)
        with _cold_lock:
            done[0] += compiled
            cpu[0] += secs
            if bad:
                failed.append(unit)
    import concurrent.futures
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        list(pool.map(one, groups))
    if done[0]:
        print('-O0 units of the game: %d compiled after the queue (%d files each), %d failed, %.0fs elapsed, %.0fs of compiler time'
              % (done[0], MAIN_UNITY, len(failed), time.time() - t0, cpu[0]), flush=True)
    return failed


class Slots:
    """`n` compile slots shared by the game's compile and the script modules' (RECOMP_WITH_NRO): a waiting unit with the
    larger estimate (seconds) gets the next free slot, so the two queues (each largest first) merge into one, largest
    first, and neither leaves cores idle while the other still has work (the tail of each step)."""

    def __init__(self, n):
        self.free, self.cv, self.heap, self.seq = n, threading.Condition(), [], 0

    def run(self, est, fn, *args):
        import heapq
        with self.cv:
            self.seq += 1
            me = (-est, self.seq)
            heapq.heappush(self.heap, me)
            while self.heap[0] != me or self.free == 0:
                self.cv.wait()
            heapq.heappop(self.heap)
            self.free -= 1
            self.cv.notify_all()
        try:
            return fn(*args)
        finally:
            with self.cv:
                self.free += 1
                self.cv.notify_all()


# RECOMP_WITH_NRO=1 (scripts/setup.py, compile step): `build_opt.py main` also builds the script modules (lift, compile,
# link: build_nro.py), all in one queue of `jobs` compile slots (Slots). The nro step after it then finds them up to date.
# RECOMP_NRO_MODULES: a comma list of modules (default all). The modules' unit estimate: source size x NRO_SECS_PER_BYTE
# (the game's units: their measured seconds from the hints, else 3e-6 s per byte).
WITH_NRO = os.environ.get('RECOMP_WITH_NRO', '') not in ('', '0')
NRO_SECS_PER_BYTE = 1.5e-6


# ---- (fix/build-interrupted-objects) a compile that did not end ------------------------------------------------------
# <work>\_compile_running.txt is written when a compile starts (main, nro) and removed when it ends, failed or not. Still there
# at the start of the next one, the last compile did not end: the window was closed, the process ended, or the PC stopped (a
# crash, a forced power-off, a hard reset). After a stop of the PC the files written in its last seconds can hold zeros in
# place of their data, with a date newer than their sources, and the build kept them (build.crash_damaged; a report of
# 0.2.85, 2026-12-09: four builds stopped by the PC, then "undefined symbol" and "should not refer to special section 0" on
# every Resume). So first the files that compile wrote (dated from its start on) are checked: the objects with zeros where
# an object always has data are removed (a split unit's two halves both), the DLLs it linked are removed (linked again from
# the objects, seconds), a module whose lifted C holds zeros is lifted again (its table.c is the lift's stamp), a game file
# whose -O0 part holds zeros is compiled again. Sound files stay. The game's lifted C (the lift step, before the compile) is
# checked on every compile (game_c_check). SSBU_BUILD_RESUME_CHECK=0: off.
RUNNING = os.path.join(HERE, '_compile_running.txt')
RESUME_CHECK = os.environ.get('SSBU_BUILD_RESUME_CHECK', '1').strip() != '0'
_running = []


def _newer(folder, since, ends):
    try:
        names = os.listdir(folder)
    except OSError:
        return []
    out = []
    for n in names:
        p = os.path.join(folder, n)
        try:
            if n.endswith(ends) and os.path.isfile(p) and os.path.getmtime(p) >= since:
                out.append(p)
        except OSError:
            pass
    return out


def _remove(p):
    try:
        os.remove(p)
        return True
    except OSError:
        return False


def interrupted_check():
    """(the outermost compile of this process) the files of a compile that did not end, checked; then this one's mark"""
    if _running or not RESUME_CHECK:
        return False
    _running.append(1)
    try:
        since = os.path.getmtime(RUNNING) - 2
    except OSError:
        since = None
    if since is not None:
        t0 = time.time()
        suffix = os.environ.get('RECOMP_NRO_SUFFIX', '_eh')
        nro_obj = os.path.join(HERE, 'obj_nro' + suffix)
        nro_gen = os.path.join(HERE, 'gen_nro' + os.environ.get('RECOMP_NRO_GEN_SUFFIX', suffix))
        mods = sorted(n for n in (os.listdir(nro_obj) if os.path.isdir(nro_obj) else [])
                      if not n.endswith(('_big', '_tu')) and os.path.isdir(os.path.join(nro_obj, n)))
        dirs = [build.OBJ, build.OBJ + '_big', build.OBJ + '_data'] + [os.path.join(nro_obj, m + x) for m in mods for x in ('', '_big')]
        objs = [p for d in dirs for p in _newer(d, since, ('.obj',))]
        bad = [p for p in objs if build.crash_damaged(p)]
        for p in bad:
            _remove(p)
            q = build.unit_partner(p)
            if q:
                _remove(q)
        # a game file whose -O0 part (left for its group's -O0 unit, cold_unit) holds zeros: the file is compiled again
        parts = [p for p in _newer(build.OBJ + '_tu', since, ('_b.c',)) if build.text_damaged(p)]
        for p in parts:
            _remove(p)
            _remove(os.path.join(build.OBJ, os.path.basename(p)[:-4] + '.obj'))
        relift = []
        for m in sorted(os.listdir(nro_gen)) if os.path.isdir(nro_gen) else []:
            g = os.path.join(nro_gen, m)
            if any(build.text_damaged(p) for p in _newer(g, since, ('.c', '.h'))):
                relift.append(m)
                _remove(os.path.join(g, 'table.c'))
        dlls = _newer(os.path.join(HERE, 'nro_bin' + suffix), since, ('.dll', '.so', '.dylib'))
        game_dll = os.path.join(HERE, build.GAME_DLL)
        if os.path.isfile(game_dll) and os.path.getmtime(game_dll) >= since:
            dlls.append(game_dll)
        dlls = [p for p in dlls if _remove(p)]
        print('the last compile did not end (the window closed, the process ended, or the PC stopped): of the %d object '
              'file(s) it wrote %d held zeros (data the drive never got)%s%s%s, %d DLL(s) it linked are linked again; %.0fs'
              % (len(objs), len(bad), (': ' + ', '.join(os.path.basename(p) for p in bad[:6]) + (' ...' if len(bad) > 6 else '')) if bad else '',
                 ('; %d game -O0 part(s) with zeros: their files are compiled again' % len(parts)) if parts else '',
                 ('; lifted C with zeros in %s: lifted again' % ', '.join(relift[:6])) if relift else '',
                 len(dlls), time.time() - t0), flush=True)
    try:
        with open(RUNNING, 'w') as f:
            f.write('%s %d\n' % (time.strftime('%Y-%m-%d %H:%M:%S'), os.getpid()))
    except OSError:
        pass
    return True


def interrupted_end(own):
    """the compile ended (well or not): its mark removed (own: what interrupted_check answered)"""
    if own:
        del _running[:]
        _remove(RUNNING)


def game_c_check():
    """(fix/build-interrupted-objects) the game's lifted C (written by setup.py's lift step) with zeros in a file, the lift
    stopped by the PC: those files would compile into empty objects. Their objects are removed and work\\gen_removed.json
    (setup.py GEN_REMOVED) makes the next setup run lift the game again before it compiles. Returns the damaged files."""
    if not RESUME_CHECK or not os.path.isdir(build.GEN):
        return []
    bad = sorted(n for n in os.listdir(build.GEN) if n.endswith(('.c', '.h')) and build.text_damaged(os.path.join(build.GEN, n)))
    if not bad:
        return []
    gone = sum(_remove(os.path.join(build.OBJ, n[:-2] + '.obj')) for n in bad if n.endswith('.c'))
    rec = os.path.join(HERE, 'gen_removed.json')
    if not os.path.exists(rec):
        with open(rec, 'w', encoding='utf-8') as f:
            json.dump({'level': 'damaged', 'removed': [], 'damaged': bad[:50], 'at': time.strftime('%Y-%m-%d %H:%M')}, f, indent=1)
    print('the lifted C of the game: %d file(s) hold zeros where their text should be (%s; written just before the PC stopped): '
          'the next run of the setup lifts the game again first' % (len(bad), ', '.join(bad[:4])), flush=True)
    if gone:
        print('%d damaged object file(s) removed (compiled from that C): they are compiled again' % gone, flush=True)
    return bad


def cmd_main(jobs):
    own = interrupted_check()
    try:
        if game_c_check():
            return 1
        return _cmd_main(jobs)
    finally:
        interrupted_end(own)


def _cmd_main(jobs):
    build.compile_one = compile_one_main
    _jobs[0] = jobs
    limit_memory(jobs)
    t0 = time.time()
    nro_thread, nro_rc = None, [0]
    if MAIN_UNITY > 1 and split_on():
        build.todo_hook = cold_begin
    # the DLL's data objects (game_data.c, sdklift_gen.c, the shim: ~30 s of compiler) now, beside the queue, not in the
    # serial tail before the link (build_game_dll then finds them up to date)
    data_thread = threading.Thread(target=lambda: build.compile_game_data(build.OBJ + '_data', os.path.join(HERE, os.environ.get('RECOMP_SHIM', 'game_shim_eh.c'))))
    data_thread.daemon = True
    data_thread.start()
    if WITH_NRO:
        slots = Slots(jobs)
        one = compile_one_main
        build.compile_one = lambda n: slots.run(-build.order_key(n) if build.order_key else 0, one, n)
        build_nro.slot_runner = lambda job: slots.run(build_nro.job_size(job) * NRO_SECS_PER_BYTE, run_clang_nro, job)

        def nro():
            mods = [m for m in os.environ.get('RECOMP_NRO_MODULES', '').split(',') if m and m != 'all']
            try:
                nro_rc[0] = cmd_nro(jobs, mods, retry=False)
            except Exception:                              # noqa: BLE001  (the nro step runs again after this one)
                import traceback
                traceback.print_exc()
                nro_rc[0] = 1
        nro_thread = threading.Thread(target=nro)
    big_dir = build.OBJ + '_big'
    # objects compiled with the other RECOMP_INLINE setting are compiled again (the compile skips an object newer than its
    # source, whatever flags made it): a build from before inlining existed gets the faster code on its next update
    stamp, want = os.path.join(build.OBJ, '_inline.txt'), ('1' if INLINE else '0') + (' llvm19' if PIPE == 'llvm19' else '')
    try:
        have = open(stamp).read().strip()
    except OSError:
        have = None                          # no stamp: objects from before the stamp existed were compiled without inlining
    old = [n for n in os.listdir(build.OBJ) if n.endswith('.obj')] if os.path.isdir(build.OBJ) else []
    # the same for another split (another coverage list, limit or tu_prepare.VERSION): every file is compiled again, so no
    # file keeps parts of the old split. Objects from before the split existed (no stamp) are kept: each file's objects
    # are consistent (a whole file, or both parts of one split), and a file compiled again gets the split
    sstamp, swant = os.path.join(build.OBJ, '_split.txt'), split_signature() if split_on() else 'off'
    try:
        shave = open(sstamp).read().strip()
    except OSError:
        shave = None
    # (game code +30%) objects compiled with other runtime.h switches (GAME_DEFS) or RECOMP_PIPE_SCOPE are compiled again, both kinds. No stamp:
    # objects of before the switches existed (as with every switch off), so a first build with them compiles everything once.
    # (0.2.93) + the NEON generator's rules (neongen.py parts const / bits / ...): they change the prepared code, not GAME_DEFS, so
    # turning one on or off alone must compile again too (before, RECOMP_NEON_BITS=0 after a build with it on compiled nothing).
    # (round 22) the same for RECOMP_SPROMO (its range, inline size, check): off adds nothing, so a build without it keeps its objects.
    dstamp, dwant = os.path.join(build.OBJ, '_defs.txt'), ' '.join(GAME_DEFS + (['scope'] if PIPE_SCOPE and PIPE == 'llvm19' else []) + (['r1scope'] if PIPE_SCOPE and PIPE == 'llvm19' and os.environ.get('RECOMP_R1SCOPE', '0') not in ('', '0') else []) +
                                                                    (['neongen:' + ','.join(_NG)] if _NG else []) +
                                                                    ([tu_prepare.spromo.stamp()] if tu_prepare.spromo.ON else [])) or 'none'
    try:
        dhave = open(dstamp).read().strip()
    except OSError:
        dhave = '-DRECOMP_LANES_LOOP -DRECOMP_FMAF_LIBM'
    dredo = old and dhave != dwant
    os.makedirs(build.OBJ, exist_ok=True)
    with open(dstamp, 'w') as f:
        f.write(dwant + '\n')
    redo = None
    if dredo:
        redo = 'the game objects were compiled with other runtime.h switches (%s, now %s)' % (dhave, dwant)
    elif old and have != want and (have is not None or want == '1'):
        redo = 'the game objects were compiled %s the inlined helpers' % ('with' if have == '1' else 'without')
    elif old and shave is not None and shave != swant:
        redo = 'the game objects were split another way (coverage list or RECOMP_SPLIT_LINES changed)'
    elif old and MAIN_UNITY == 1 and any(n.startswith('g_') for n in (os.listdir(big_dir) if os.path.isdir(big_dir) else [])):
        redo = 'the -O0 parts were compiled in units of several files (RECOMP_MAIN_UNITY), now one per file'
    if redo:
        print('%s: all %d are compiled again (once)' % (redo, len(old)), flush=True)
        for n in old:
            os.remove(os.path.join(build.OBJ, n))
        for n in os.listdir(big_dir) if os.path.isdir(big_dir) else []:
            os.remove(os.path.join(big_dir, n))
    sig = split_signature() if split_on() else ''

    # the hint keys of every file (a sha1 of 1.3 GB of generated C): 8 threads, ~2 s instead of ~10 before the first compile
    import concurrent.futures
    names = [n for n in os.listdir(build.GEN) if n.endswith('.c')] if os.path.isdir(build.GEN) else []
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        keys = dict(zip(names, pool.map(lambda n: hint_key(os.path.join(build.GEN, n), sig), names)))

    def order_key(n):                    # slowest first by the time it took before (same source and flags), else by size
        h = hints(build.OBJ).get(n[:-2] + '.obj')
        hb = hints(build.OBJ).get(n[:-2] + '_b.obj')
        size = os.path.getsize(os.path.join(build.GEN, n))
        if h and h[0] == keys.get(n):
            return -h[1] - (hb[1] if hb and hb[0] == h[0] else 0)
        return -size * 5e-6                # ~1 MB of source ~ 5 s (the reduced pipeline): unmeasured files sit among the measured ones
    build.order_key = order_key
    if nro_thread:
        # what the queue holds, for the installer's progress (install.py compiled): the game's files, about one module
        # unit per UNITY x 48 KB of module code plus the three single files of each module, the game's -O0 units
        try:
            mods = [m for m in os.environ.get('RECOMP_NRO_MODULES', '').split(',') if m and m != 'all']
            entries = [e for e in build_nro.load_map() if not mods or e['name'] in mods or e['name'][8:] in mods]
            units = sum(e['image_size'] // (0xC000 * UNITY) + 4 for e in entries)
        except (OSError, ValueError, KeyError):
            units = 0
        print('queue: %d units (%d game files, about %d module units, %d -O0 units of the game)' % (
            len(os.listdir(build.GEN)) + units + len(cold_groups()), len([n for n in os.listdir(build.GEN) if n.endswith('.c')]), units,
            len(cold_groups()) if MAIN_UNITY > 1 else 0), flush=True)
        nro_thread.start()
    def nro_join():
        # after the game's link: the modules' queue keeps the cores busy through the data compile and the link
        if nro_thread:
            nro_thread.join()
            print('main and script modules: compiled in one queue, %.0fs; modules %s' % (time.time() - t0, 'failed (the nro step builds them again)' if nro_rc[0] else 'built'), flush=True)
    try:
        rc = build.cmd_compile(jobs, False)
    finally:
        hints_write(build.OBJ)
    if not rc and MAIN_UNITY > 1 and split_on():
        rc = 1 if cold_phase(jobs, (lambda fn, *a: slots.run(10.0, fn, *a)) if WITH_NRO else None) else 0
    data_thread.join()
    report(build.OBJ)
    print(tu_prepare.neongen.report(), flush=True)
    if tu_prepare.spromo.ON:
        print(tu_prepare.spromo.report(), flush=True)
    if _split_stats and _split_stats.get('files', [0])[0]:
        s = _split_stats
        print('-O0 units: %d files, %.0fs of compiler time; functions over %d statements: %d (%d statements); never executed '
              'in competitive play: %d (%d statements)' % (s['files'][0], s['files'][2], SPLIT_LINES, s.get('long', [0, 0])[0],
                                                          s.get('long', [0, 0])[1], s.get('cold', [0, 0])[0], s.get('cold', [0, 0])[1]), flush=True)
    rc = unstable_end(rc, 'main', jobs)            # (fix/setup-0278, SSBU_BUILD_UNSTABLE) no link on a PC that gave two results
    if rc:
        if UNSTABLE_ON and _unstable and nro_thread:
            nro_join()                             # the modules' lines would push the mark out of the log's tail setup.py shows
            unstable_end(rc, 'main', jobs)
        return rc
    with open(stamp, 'w') as f:
        f.write(want + chr(10))
    with open(sstamp, 'w') as f:
        f.write(swant + chr(10))
    rc = build.build_game_dll()
    print('main: compile + link %.0fs' % (time.time() - t0))
    nro_join()
    return unstable_end(rc, 'main', jobs)          # (the modules' queue may have seen it)


# ---- modules: build_nro.run_clang replaced --------------------------------------------------------------------
# The script modules' coverage list (2026-10-24): coverage\\<game build>_nro.txt beside this script (RECOMP_NRO_COVERAGE_LIST
# another file, 'off' none; RECOMP_COVERAGE=off turns it off too): the guest addresses of the module functions executed in
# competitive play (runtime-independent: tools/lifter/nro_cov.c in a coverage build, tools/competitive/nro_coverage.sh).
# Every other function of a module goes to the module file's -O0 unit, like the game's. Each module's addresses lie in
# its own range (ro_study\\nro_map.json); a module with no address in the list (never loaded by the campaign) or whose
# addresses are not functions of its lift (another game build) is compiled as before (only the long functions split).
_nro_cov = {}
_nro_cov_lock = threading.Lock()


def nro_coverage(module):
    """(set of executed addresses, sha1 of them) for one script module, or None."""
    with _nro_cov_lock:
        if 'list' not in _nro_cov:
            path = os.environ.get('RECOMP_NRO_COVERAGE_LIST', '')
            if not path and COVERAGE != 'off':
                ver = os.path.basename(os.path.normpath(os.environ.get('RECOMP_BIN', ''))) if os.environ.get('RECOMP_BIN') else ''
                path = os.path.join(HERE, 'coverage', ver + '_nro.txt') if ver else ''
            addrs = None
            if path and path != 'off' and os.path.isfile(path) and not build_nro.COVERAGE_BUILD:
                with open(path, 'rb') as f:
                    lines = (l.strip() for l in f.read().decode('ascii', 'replace').splitlines())
                addrs = sorted(set(int(l, 16) for l in lines if l and not l.startswith('#')))
                print('coverage list of the modules %s: %d executed functions' % (path, len(addrs)), flush=True)
            _nro_cov['list'] = addrs
            _nro_cov['map'] = {e['name']: e for e in build_nro.load_map()}
        if module in _nro_cov:
            return _nro_cov[module]
        addrs, e = _nro_cov['list'], _nro_cov['map'].get(module)
        res = None
        if addrs and e:
            import bisect
            lo = int(e['base'], 16)
            mine = addrs[bisect.bisect_left(addrs, lo):bisect.bisect_left(addrs, lo + e['image_size'])]
            gen = os.path.join(HERE, 'gen_nro' + os.environ.get('RECOMP_NRO_GEN_SUFFIX', os.environ.get('RECOMP_NRO_SUFFIX', '_eh')), module)
            have = set(int(n[2:], 16) for n in tu_prepare.decls(gen) if n and n[:2] in ('f_', 'u_')) if mine else set()
            if mine and len(set(mine) & have) >= 0.98 * len(mine):
                res = (set(mine), hashlib.sha1(' '.join('%x' % a for a in mine).encode()).hexdigest())
            elif mine:
                print('coverage list of the modules: %s: only %d of its %d addresses are functions of this lift: not used'
                      % (module, len(set(mine) & have), len(mine)), flush=True)
        _nro_cov[module] = res
        return res


# (test 0.2.94-test2) The NEON generator's rules (neongen.py, _NG) are for the game's units only: the script modules are compiled
# without GAME_DEFS (no -DRECOMP_NEON_VEC: neon_vec.h's nv_u4 undefined) and their DLLs import nothing from the game's (no
# rt_rsqrte_tab / rt_recpe_tab for RECOMP_NEON_EST), so a clean build with the rules on failed in the modules (0.2.93 candidate,
# 0.2.94-test1; builds over objects from before the rules had nothing to compile and passed). compile_unity / run_clang_nro call
# tu_prepare with neon=False: the modules compile as in 0.2.92. NRO_NEON_OFF goes into the modules' split stamp whenever the rules
# are on for the game (Windows x86-64 default), so the objects of a build that applied them, or compiled them some other way, are
# all compiled again once; with the rules off (Linux / macOS, RECOMP_NEON_* = 0) the stamp is the one of before.
NRO_NEON_OFF = 'nro-neongen-off' if _NG else None


def nro_split_signature(module):
    cov = nro_coverage(module)
    return repr((tu_prepare.VERSION, SPLIT_LINES, cov[1] if cov else None) + ((NRO_NEON_OFF,) if NRO_NEON_OFF else ()))


# RECOMP_NRO_UNITY (default 8): generated files of a module per compile unit (build_nro.unity): the -O1 parts of 8 files
# are one unit, their -O0 parts another (compile_unity). Measured 2026-10-24 (10 fighter modules, 12 jobs): compiler time
# 411 s per file, 345 s by 4, 329 s by 8; clang's peak memory on the largest unit of 8: 170 MB. The main's units stay one per file: their compile times
# differ a lot (the hints order them) and the ladder's limits are per unit.
UNITY = max(1, int(os.environ.get('RECOMP_NRO_UNITY') or 8))


def compile_unity(srcs, obj, base_flags, opt_compile, cold_fn, agg):
    """Several generated files as one unit (obj = <obj dir>\\g_<first>.obj): each file's parts by tu_prepare.prepare, then
    <obj dir>_tu\\g_<first>.c #includes the optimised parts and g_<first>_b.c the -O0 parts (compiled into
    <obj dir>_big\\g_<first>_b.obj). If the -O0 unit does not compile, the files are compiled whole as one unit."""
    objdir, name = os.path.dirname(obj), os.path.basename(obj)[:-4]
    tu = objdir + '_tu'
    bobj = os.path.join(objdir + '_big', name + '_b.obj')
    stats = {}
    hot, big = [], []
    for s in srcs:
        parts = tu_prepare.prepare(s, tu, SPLIT_LINES, cold_fn, False, stats, neon=False)    # (test2) no NEON rules: nro_split_signature
        hot.append(parts[0][0])
        big += [p for p, k in parts if k == 'big']
    os.makedirs(tu, exist_ok=True)
    unit, bunit = os.path.join(tu, name + '.c'), os.path.join(tu, name + '_b.c')
    tu_prepare._write_if_changed(unit, build_nro.unity_text(hot))
    if big:
        tu_prepare._write_if_changed(bunit, build_nro.unity_text(big))
    elif os.path.exists(bunit):
        os.remove(bunit)
    code, out, secs, note = opt_compile(unit, obj)
    if code != 0 or not big:
        if os.path.exists(bobj):
            os.remove(bobj)
        return code, out, secs, note
    bcode, bout, bsecs = compile_big(bunit, bobj, base_flags)
    with _split_lock:
        for why, (n, st) in stats.items():
            s = agg.setdefault(why, [0, 0, 0])
            s[0] += n
            s[1] += st
        agg.setdefault('files', [0, 0, 0])[0] += len(srcs)
        agg['files'][2] += bsecs
    what = ', '.join('%d %s (%d statements)' % (n, {'long': 'long', 'cold': 'never executed'}[w], st) for w, (n, st) in sorted(stats.items()))
    note = (note + '; ' if note else '') + '-O0 unit %.0fs: %s' % (bsecs, what)
    if bcode == 0:
        return code, out, secs + bsecs, note
    if os.path.exists(bobj):
        os.remove(bobj)
    print('  %s: the -O0 unit did not compile (%s): its files are compiled whole' % (name, (bout or '').strip()[-300:]), flush=True)
    whole = os.path.join(tu, name + '_w.c')
    tu_prepare._write_if_changed(whole, build_nro.unity_text(srcs))
    code, out, secs2, note2 = compile_file(whole, obj, base_flags)
    return code, out, secs + bsecs + secs2, 'split failed, whole files' + ('; ' + note2 if note2 else '')


def run_clang_nro(job):
    args, label = job[0], job[1]
    srcs = job[2] if len(job) > 2 else [args[-3]]
    src, obj = srcs[0], args[-1]
    base = [a for a in args[:-3] if a not in ('-c', '-O0', '-O1', '-O2')]
    if len(srcs) > 1 and not (SPLIT_LINES and os.path.basename(src).startswith('c_')):     # a unit of whole files
        tu = os.path.dirname(obj) + '_tu'
        os.makedirs(tu, exist_ok=True)
        src = os.path.join(tu, label)
        tu_prepare._write_if_changed(src, build_nro.unity_text(srcs))
    if SPLIT_LINES and os.path.basename(src).startswith('c_'):
        # scenario D: the long functions of a module (item: 230k statements in one file) in an -O0 unit of their own, the
        # rest -O1 as before (154 -> 22 s for item\c_0000.c), and with the modules' coverage list the functions never
        # executed in competitive play too; the modules keep their small funcs.h (it also declares the module's struct)
        # reduced pipeline, WITHOUT the inlined helpers as before (measured 2026-10-24: same fight fps with or without them,
        # compile of all modules 658 -> 502 s, module DLLs 966 -> 746 MB)
        opt_compile = ((lambda part, o: compile_pipeline(part, o, base, False)) if PIPE == 'llvm19' else
                       (lambda part, o: compile_file(part, o, base)))
        cov = nro_coverage(os.path.basename(os.path.dirname(src)))
        cold_fn = None
        if cov:
            hot = cov[0]

            def cold_fn(name):
                if name[:2] not in ('f_', 'u_'):
                    return False
                try:
                    return int(name[2:], 16) not in hot
                except ValueError:
                    return False
        # (fix/setup-0278, SSBU_BUILD_UNSTABLE) unit_retry: once more on errors in the generated code
        tag = os.path.basename(os.path.dirname(srcs[0])) + '/' + label
        if len(srcs) > 1:
            code, out, secs, note = unit_retry(tag, lambda: compile_unity(srcs, obj, base, opt_compile, cold_fn, _nro_split_stats))
        else:
            code, out, secs, note = unit_retry(tag, lambda: compile_split(src, obj, base, opt_compile, cold_fn, False, agg=_nro_split_stats,
                                                                          neon=False))
        if code == 0 and TU_DROP:              # (os-light-fast) the unit's parts: made again whenever it is compiled again
            tu, name = os.path.dirname(obj) + '_tu', os.path.basename(obj)[:-4]
            tu_drop([os.path.join(tu, x) for s in srcs for x in (os.path.basename(s), os.path.basename(s)[:-2] + '_b.c')] +
                    [os.path.join(tu, name + x) for x in ('.c', '_b.c', '_w.c')])
    else:
        code, out, secs, note = unit_retry(os.path.basename(os.path.dirname(srcs[0])) + '/' + label,
                                           lambda: compile_pipeline(src, obj, base, False) if PIPE == 'llvm19' and os.path.basename(src).startswith('c_') else compile_file(src, obj, base))
    if note.startswith('-O0 unit') and secs <= 60:          # (most module files have one with the coverage list)
        note = ''
    if note or secs > 60:
        line = '%-40s %6.0fs  %s' % (os.path.basename(os.path.dirname(srcs[0])) + '/' + label, secs, note)
        _nro_report.append(line)
        print('  ' + line, flush=True)
    return label, code, out, secs


def cmd_nro(jobs, names, retry=True):
    own = interrupted_check()          # (inside cmd_main's queue: main's check and mark stand)
    try:
        return _cmd_nro(jobs, names, retry)
    finally:
        interrupted_end(own)


def _cmd_nro(jobs, names, retry=True):
    build_nro.run_clang = run_clang_nro
    build_nro.unity = UNITY
    if SPLIT_LINES:
        build_nro.split_signature = nro_split_signature
    limit_memory(jobs)
    if not names:
        names = [e['name'] for e in build_nro.load_map()]
    rc = build_nro.main(names + ['--jobs=%d' % jobs])
    # a compiler that crashed with many running at once usually ran out of memory (clang "due to signal"): the modules are
    # built again with far fewer at a time, then one; only the objects that failed are compiled again
    for again in (max(1, jobs // 4), 1) if retry else ():
        if not rc or again >= jobs:
            continue
        print('building the modules again with %d job(s): some compiles failed (usually out of memory with %d at once)' % (again, jobs), flush=True)
        rc = build_nro.main(names + ['--jobs=%d' % again])
    if _nro_split_stats:
        s = _nro_split_stats
        print('-O0 units of the modules: %d files, %.0fs of compiler time; functions over %d statements: %d (%d statements); '
              'never executed in competitive play: %d (%d statements)' % (s['files'][0], s['files'][2], SPLIT_LINES, s.get('long', [0, 0])[0],
                                                                          s.get('long', [0, 0])[1], s.get('cold', [0, 0])[0], s.get('cold', [0, 0])[1]), flush=True)
    report(os.path.join(HERE, 'obj_nro' + os.environ['RECOMP_NRO_SUFFIX']), _nro_report)
    return unstable_end(rc, 'nro', jobs)           # (fix/setup-0278, SSBU_BUILD_UNSTABLE)


if __name__ == '__main__':
    cmd = sys.argv[1]
    if cmd == 'main':
        sys.exit(cmd_main(int(sys.argv[2]) if len(sys.argv) > 2 else 28))
    if cmd == 'nro':
        rest = sys.argv[2:]
        jobs = int(rest.pop(0)) if rest and rest[0].isdigit() else 28
        sys.exit(cmd_nro(jobs, rest))
    if cmd == 'tu_seal':
        # (os-light-fast) scripts/setup.py's cleanup, before it removes <obj dir>_tu: every game -O0 unit gets its record
        # (cold_seal) while its parts and the lifted C are there; exit 0 when every unit has one (then the folder can go)
        bigdir, missing = build.OBJ + '_big', []
        if os.path.isdir(bigdir) and os.path.isdir(build.GEN):
            for unit, grp in cold_groups():
                if cold_record(unit):
                    continue
                parts = [p for p in (os.path.join(build.OBJ + '_tu', n[:-2] + '_b.c') for n in grp) if os.path.exists(p)]
                if not os.path.exists(os.path.join(bigdir, unit + '_b.obj')):
                    if not parts:
                        cold_seal(unit, grp, [])            # (a group with no -O0 code: not made again by the next update)
                    continue
                if parts:
                    cold_seal(unit, grp, parts)
                else:
                    missing.append(unit)
            print('-O0 units of the game: records written; %d unit(s) without parts or record' % len(missing), flush=True)
        sys.exit(1 if missing or not os.path.isdir(build.GEN) else 0)
    if cmd == 'one':
        os.makedirs(build.OBJ, exist_ok=True)
        src = sys.argv[2] if os.path.isabs(sys.argv[2]) else os.path.join(build.GEN, sys.argv[2])
        obj = os.path.join(os.environ.get('RECOMP_ONE_OUT', build.OBJ), os.path.basename(src)[:-2] + '.obj')
        code, out, secs, note = compile_file(src, obj, ['-w', '-fno-strict-aliasing', '-I', HERE, '-I', os.path.dirname(src)], float(sys.argv[3]) if len(sys.argv) > 3 else None)
        print('%s: exit %s  %.1fs  %s  %s' % (os.path.basename(src), code, secs, note or 'fully optimised', out.strip()[:500]))
    if cmd == 'sizes':
        rows = []
        for n in sorted(os.listdir(sys.argv[2])):
            if n.startswith('c_') and n.endswith('.c'):
                rows += [(s, name, n) for s, name, _ in function_sizes(os.path.join(sys.argv[2], n))]
        rows.sort(reverse=True)
        print('functions: %d   statements: %d' % (len(rows), sum(r[0] for r in rows)))
        for limit in (1000, 2000, 4000, 8000, 16000, 32000):
            big = [r for r in rows if r[0] > limit]
            print('  over %6d statements: %5d functions, %9d statements (%.1f%%)' % (limit, len(big), sum(r[0] for r in big), 100.0 * sum(r[0] for r in big) / sum(r[0] for r in rows)))
        for r in rows[:25]:
            print('  %7d  %s  %s' % r)
