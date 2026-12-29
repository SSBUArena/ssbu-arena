#!/usr/bin/env python3
"""The Mac's pipeline list (runtime/nvn_vk_m4.c "THE MAC'S LIST"): pipes_seed_mac.bin, shipped beside ssbu_native.

  python3 tools/vk/seed_mac.py merge <out pipes_seed_mac.bin> <collected file> [<collected file> ...]
  python3 tools/vk/seed_mac.py info <file>
  python3 tools/vk/seed_mac.py check <file>          every byte is a field within its range (make_release_posix.py asks the same)

A collected file is what one run wrote with SSBU_VK_SEED_OUT=<file> (with SSBU_VK_NOHOLD=0 SSBU_VK_PREWARM=0 SSBU_VK_SEED=0:
every draw waits for its pipeline, and none is known before). It holds pipeline state and hashes of the stages' code only: no
code, no shader text. Unlike pipes_seed.bin the state includes the blend state and the vertex layout, because Metal makes
them part of a pipeline. The merged list names every pipeline once, those of the menus first, then the ones that
most runs used; bit 1 of a record's first word: not used in the menus, bits 8-15: the share of the runs in percent, bits
16-23: the same of the runs in which the game had handed over both its stages (from <collected file>.codes beside it).
"""
import os
import struct
import sys

HDR = struct.Struct('<4I')                 # magic, version, sizeof(PKey), flags
MAGIC, VERSION = 0x44454553, 1
# one record, 536 bytes (SeedRec): first word, has_fs; two stages (code hash, variant key[4], forced outputs, stage number); PKey:
# vs, fs, chanmask, sample_mask, cfmt[8], dfmt, twelve bytes of state, blend[8][8]; then the vertex layout (NvkVl, nvn_vk_draw.c):
# na, nb, rate, loc[16], fmt[16], bind[16], off[16], div[17]
STAGE = struct.Struct('<Q4IIi')
PKEY = struct.Struct('<4I8ii12B64B84I')
RECORD = 72 + PKEY.size
BLEND = {0, *range(1, 0xC), *range(0x10, 0x14), *range(0x61, 0x65)}      # blend_factor's codes (nvn_vk_draw.c); 0: never set


def read(path):
    data = open(path, 'rb').read()
    magic, version, key, flags = HDR.unpack_from(data)
    if magic != MAGIC or version != VERSION:
        raise SystemExit('%s: not a pipeline list' % path)
    size = 72 + key                        # compute, has_fs, two stages of 32 bytes, the key
    return (key, flags), [data[i:i + size] for i in range(HDR.size, len(data) - size + 1, size)]


def check(path):
    """The problems of a shipped list (empty: none). Every byte of it is one of the fields above, within what the game can write there
    (seed_out, vi_key) and merge makes of it. Free values are only the 8-byte hashes of the stages' code
    and two bit masks (outputs, blended targets)."""
    name = os.path.basename(path)
    with open(path, 'rb') as f:
        data = f.read()
    if len(data) < HDR.size:
        return ['%s: shorter than its header' % name]
    head = HDR.unpack_from(data)
    if head[:3] != (MAGIC, VERSION, PKEY.size):
        return ['%s: not a Mac list of this version (magic %#x, version %d, key size %d)' % ((name,) + head[:3])]
    if head[3]:                            # Metal: no SNORM decode, no 24-bit depth, no dynamic state 3, no dynamic vertex input
        return ['%s: header flags %#x: not collected on a Mac' % (name, head[3])]
    if len(data) == HDR.size or (len(data) - HDR.size) % RECORD:
        return ['%s: %d bytes after the header: not a whole number of %d-byte records' % (name, len(data) - HDR.size, RECORD)]
    bad, seen, last = [], set(), None
    for i, at in enumerate(range(HDR.size, len(data), RECORD)):
        r = data[at:at + RECORD]
        bad += ['%s record %d: %s' % (name, i, why) for why in check_record(r)]
        same = bytes([r[0] & 1]) + r[4:]
        if same in seen:
            bad.append('%s record %d: a duplicate' % (name, i))
        seen.add(same)
        order = (r[0] & 2, -r[1])
        if last is not None and order < last:
            bad.append('%s record %d: not in merge\'s order (the menus first, then by share)' % (name, i))
        last = order
        if len(bad) > 20:
            return bad + ['... (more not listed)']
    return bad


def check_record(r):
    first, has_fs = struct.unpack_from('<2I', r)
    compute, share, given = first & 1, first >> 8 & 255, first >> 16 & 255
    vs, fs = STAGE.unpack_from(r, 8), STAGE.unpack_from(r, 40)
    bad = []
    if first & 0xff0000fc or not 1 <= share <= given <= 100:
        bad.append('first word %#x' % first)
    if has_fs > 1 or compute and has_fs:
        bad.append('kind %d / %d' % (compute, has_fs))
    if not vs[0] or vs[6] != (5 if compute else 0):
        bad.append('first stage %d, hash %#x' % (vs[6], vs[0]))
    if any(vs[1:5]) or vs[5] > (0 if compute else 0xffff):      # (a variant key: no pipeline of the Mac has had one)
        bad.append('variant of the first stage %s, outputs %#x' % (vs[1:5], vs[5]))
    if compute:
        return bad + (['state in a compute record'] if any(r[40:]) else [])
    if has_fs == 1 and (not fs[0] or fs[6] != 1 or any(fs[1:6])):
        bad.append('second stage %d, hash %#x, variant %s' % (fs[6], fs[0], fs[1:6]))
    if not has_fs and any(fs):
        bad.append('bytes in the absent second stage')
    k = PKEY.unpack_from(r, 72)
    chan, samplemask, cfmt, dfmt, b, blend = k[2], k[3], k[4:12], k[12], k[13:25], k[25:89]
    topo, ncolor, samples, poly, a2c, dclamp, logic, sshade = b[:8]
    if k[0] or k[1]:
        bad.append('stage ids in the key (they are made at load)')
    if topo > 2 or ncolor > 8 or samples not in (1, 2, 4, 8, 16) or poly > 2 or a2c > 1 or dclamp > 1 or logic > 15 or sshade > 1 or any(b[9:]):
        return bad + ['state out of range %s' % (b,)]           # (b[8]: one bit for each of the eight targets)
    if any(chan >> 4 * i & 15 not in (0, 15) for i in range(ncolor, 8)) or samplemask != 0xffffffff and samplemask >> samples:
        bad.append('masks %#x, %#x' % (chan, samplemask))
    if any(not 0 <= f <= 123 for f in cfmt) or any(cfmt[ncolor:]) or dfmt and not 124 <= dfmt <= 130:
        bad.append('formats that are not of a colour or depth target: %s' % (cfmt + (dfmt,),))
    if any(v not in BLEND if j % 8 < 4 else v > (5 if j % 8 < 6 else 0) for j, v in enumerate(blend)):
        bad.append('blend state out of range')
    vi = k[89:]
    na, nb, rate, loc, fmt, bind, off, div = vi[0], vi[1], vi[2], vi[3:19], vi[19:35], vi[35:51], vi[51:67], vi[67:]
    if not na:                             # a pipeline without vertex input
        return bad + (['bytes in the absent vertex layout'] if any(vi) else [])
    if na != 16 or loc != tuple(range(16)) or not 1 <= nb <= 17 or set(bind) != set(range(nb)):
        bad.append('vertex layout: %d attributes, %d bindings %s' % (na, nb, bind))
    elif any(not 1 <= f <= 123 for f in fmt) or any(o > 2047 or o & 3 for o in off):          # (Metal: at multiples of 4)
        bad.append('vertex layout: formats %s, offsets %s' % (fmt, off))
    elif rate >> nb or any(bool(d) != bool(rate >> i & 1) or d > 16 for i, d in enumerate(div)):
        bad.append('vertex layout: rates %#x, divisors %s' % (rate, div))
    return bad


def merge(out, files):
    head, share, only, given, codes, count = None, {}, {}, {}, [], 0
    for f in files:
        h, recs = read(f)
        if head not in (None, h):
            raise SystemExit('%s: from another kind of device or version (%s, not %s)' % (f, h, head))
        head = h
        count += 1
        c = open(f + '.codes', 'rb').read() if os.path.exists(f + '.codes') else b''
        codes.append({c[i:i + 8] for i in range(0, len(c), 8)})
        seen = {}
        for r in recs:                     # a pipeline used in the menus of any run is one of the menus
            first, k = struct.unpack_from('<I', r)[0], struct.pack('<I', struct.unpack_from('<I', r)[0] & 1) + r[4:]
            seen[k] = seen.get(k, 2) & first & 2
        for k, fight in seen.items():
            share[k] = share.get(k, 0) + 1
            only[k] = only.get(k, 2) & fight
    for k in share:                        # code hashes: the first 8 bytes of each stage
        both = sum(k[8:16] in c and (not k[4] or k[40:48] in c) for c in codes)
        given[k] = min(100, share[k] * 100 // both) if both else 100
    order = sorted(share, key=lambda r: (only[r], -share[r], r))
    with open(out, 'wb') as fp:
        fp.write(HDR.pack(MAGIC, VERSION, *head))
        for r in order:
            fp.write(struct.pack('<I', r[0] | only[r] | (share[r] * 100 // count) << 8 | given[r] << 16) + r[4:])
    print('%s: %d pipelines of %d runs, %.1f KB; in the menus: %d, in 30 %% of the runs or more: %d' % (
        out, len(order), count, (HDR.size + sum(map(len, order))) / 1024.0, sum(not only[r] for r in order), sum(share[r] * 100 // count >= 30 for r in order)))
    print('drawn in less than 30 %% of the runs that had both stages: %d' % sum(given[r] < 30 for r in order))


def info(path):
    (key, flags), recs = read(path)
    s = [struct.unpack_from('<I', r)[0] >> 8 & 255 for r in recs]
    print('%s: %d pipelines (%d compute), key of %d bytes, flags %x; by share of the runs: %s' % (
        path, len(recs), sum(r[0] & 1 for r in recs), key, flags,
        ', '.join('>=%d %%: %d' % (p, sum(x >= p for x in s)) for p in (90, 50, 30, 10, 5, 0))))


if __name__ == '__main__':
    if len(sys.argv) > 3 and sys.argv[1] == 'merge':
        merge(sys.argv[2], sys.argv[3:])
    elif len(sys.argv) == 3 and sys.argv[1] == 'check':
        raise SystemExit('\n'.join(check(sys.argv[2])) or None)
    elif len(sys.argv) == 3 and sys.argv[1] == 'info':
        info(sys.argv[2])
    else:
        raise SystemExit(__doc__)
