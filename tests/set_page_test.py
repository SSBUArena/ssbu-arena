"""Ranked's stage page, and what a set has over a fight, painted on the processor and looked at as pictures: no game, no window, no graphics card (set_page_test.c).

    python tests/set_page_test.py --out <folder outside this tree> [state ...]

Without more it runs what needs nothing of the game's. With SET_PAGE_ROMFS=<a RomFS folder of Arena's: data.arc, data.arcp or data.arcl>,
or SET_PAGE_ROMFS_CFG=<OpenSmash's romfs.cfg, of an unencrypted copy>, the page's states are painted from the player's own files,
which are only read, into the folder, as .bmp and .png. Those pictures are the game's: they never belong in this tree.
CLANG names the compiler, or else the installed deps/llvm is taken; INCLUDE and LIB are the environment's (Visual C++'s and Windows')."""
import argparse
import bisect
import os
import struct
import subprocess
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RUNTIME = Path(os.environ.get('SET_PAGE_RUNTIME') or ROOT / 'runtime')
SOURCES = ('gpu_set.c', 'gpu_set_pictures.c', 'ovl_arena.c', 'arc_host.c', 'tex_decode.c')
STATES = ('strike', 'strike_theirs', 'strike_last', 'pick_two', 'pick_two_theirs', 'decided_two',
          'ban', 'ban_counterpick', 'ban_theirs', 'pick', 'pick_shut', 'decided',
          'versus_grows', 'versus', 'versus_names', 'versus_opens', 'corner_search', 'corner_comes', 'corner_found',
          'time_out', 'time_out_theirs', 'draw', 'point_up', 'point_lands', 'point', 'point_lands_theirs',
          'end_won_point', 'end_won_in', 'end_won_up', 'end_won', 'end_lost', 'end_won_left', 'end_won_whole', 'end_lost_whole',
          *('fight_' + s for s in ('menu', 'menu_agree', 'menu_asked', 'menu_cancel', 'menu_forfeit', 'vote_theirs', 'vote_mine', 'vote_no', 'stars', 'waits', 'lost',
                                   'lost_window', 'left', 'they_forfeited', 'they_dropped', 'you_forfeited')),
          *(f'guide_{i}' for i in range(1, 8)), 'guide_tag',
          *('bottom_' + s for s in ('fighter', 'tag', 'costume', 'gc', 'random', 'none', 'wide')),
          'board_page', 'board_own', 'board_list', 'board_empty', 'board_tag', 'board_tag_alone')
LOW = 0x4000   # BELOW_NORMAL_PRIORITY_CLASS
ZEROS = 0xFFFFFFFF


def build(out):
    clang = os.environ.get('CLANG') or str(ROOT / 'deps/llvm/bin/clang.exe')
    exe, objs = out / 'set_page_test.exe', []
    for src in [ROOT / 'tests/set_page_test.c', *(RUNTIME / s for s in SOURCES)]:
        obj = out / (src.stem + '.test.obj')
        subprocess.run([clang, '-c', '-O2', '-w', '-fno-strict-aliasing', '-D_CRT_SECURE_NO_WARNINGS', '-I', str(RUNTIME), str(src), '-o', str(obj)], check=True, creationflags=LOW)
        objs.append(str(obj))
    subprocess.run([clang, '-fuse-ld=lld', *objs, '-o', str(exe), '-lkernel32', '-luser32'], check=True, creationflags=LOW)
    return exe


def link_of(cfg, folder):
    """OpenSmash's layered RomFS as a linked archive (arclink.c's data.arcl): a map of where data.arc's bytes are, none of them in it."""
    lines = [s.strip() for s in Path(cfg).read_text(encoding='utf-8-sig').splitlines() if s.strip()]
    if lines[0] != 'layered' or (Path(cfg).parent / 'romfs.crypt').exists():
        sys.exit(f'{cfg}: only an unencrypted, layered one can be used here')
    layers, paths = Path(lines[1]).read_bytes(), lines[2:]
    if layers[:8] != b'SSBUROM1':
        sys.exit(f'{lines[1]}: not a layer map')
    size, count = struct.unpack_from('<QI', layers, 8)
    entries = [struct.unpack_from('<QQI', layers, 24 + 24 * i) for i in range(count)]
    starts = [e[0] for e in entries]
    files = [open(p, 'rb') for p in paths]

    def spans(at, n):
        k = bisect.bisect_right(starts, at) - 1
        while n > 0:
            begin, off, src = entries[k]
            end = entries[k + 1][0] if k + 1 < count else size
            m = min(n, end - at)
            yield at, m, src, off + at - begin
            at, n, k = at + m, n - m, k + 1

    def read(at, n):
        b = b''
        for _at, m, src, off in spans(at, n):
            if src >= len(files):
                b += bytes(m)
            else:
                files[src].seek(off)
                b += files[src].read(m)
        return b
    head = struct.unpack('<10Q', read(0, 80))
    table = read(head[7], head[8])
    at = 0
    while at < len(table):   # (the files: parent, sibling, offset, size, hash, name's length)
        _parent, _next, off, n, _hash, name = struct.unpack_from('<IIQQII', table, at)
        if table[at + 32:at + 32 + name] == b'data.arc':
            break
        at += 32 + (name + 3 & ~3)
    else:
        sys.exit('no data.arc in it')
    ranges, done = [], 0
    for _at, m, src, off in spans(head[9] + off, n):
        ranges.append(struct.pack('<QQQII', done, m, 0 if src >= len(files) else off, ZEROS if src >= len(files) else src, 0))
        done += m
    out = b'SSBUARCL' + struct.pack('<QII', n, len(paths), len(ranges))
    for p in paths:
        s = os.stat(p)
        name = str(Path(p)).encode()
        out += struct.pack('<QQI', s.st_size, s.st_mtime_ns // 100 + 116444736000000000, len(name)) + name
    folder.mkdir(exist_ok=True)
    (folder / 'data.arcl').write_bytes(out + b''.join(ranges))
    return folder


def png_of(bmp):
    b = bmp.read_bytes()
    w, h = struct.unpack_from('<ii', b, 18)
    row, rows = w * 3 + 3 & ~3, []
    for y in range(h - 1, -1, -1):
        line = bytearray(b[54 + y * row:54 + y * row + w * 3])
        line[0::3], line[2::3] = line[2::3], line[0::3]
        rows.append(b'\0' + bytes(line))
    part = lambda kind, data: struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    bmp.with_suffix('.png').write_bytes(b'\x89PNG\r\n\x1a\n' + part(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + part(b'IDAT', zlib.compress(b''.join(rows), 6)) + part(b'IEND', b''))


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--out', required=True, type=Path)
    a.add_argument('states', nargs='*')
    o = a.parse_args()
    out = o.out.resolve()
    if out == ROOT or ROOT in out.parents:
        sys.exit('--out: a folder outside this tree (what is painted is the game\'s)')
    out.mkdir(parents=True, exist_ok=True)
    exe = build(out)
    env = {k: v for k, v in os.environ.items() if not k.startswith('SSBU_')}
    env['SSBU_FONTS'] = str(ROOT / 'runtime/fonts_open')
    run = lambda *arg, **more: subprocess.run([str(exe), *map(str, arg)], env={**env, **more}, creationflags=LOW).returncode
    bad = run('--check') + run(out, 'test_page', SSBU_SET_PAGE_TEST='1')
    romfs, cfg = os.environ.get('SET_PAGE_ROMFS'), os.environ.get('SET_PAGE_ROMFS_CFG')
    if romfs or cfg:
        bad += run(out, *(o.states or STATES), SSBU_ROMFS=romfs or str(link_of(cfg, out / 'romfs')), SSBU_SHARED_STRICT='0')
    else:
        print('SET_PAGE_ROMFS isn\'t set: the page itself is not painted')
    for bmp in out.glob('*.bmp'):
        png_of(bmp)
    sys.exit(bad != 0)


if __name__ == '__main__':
    main()
