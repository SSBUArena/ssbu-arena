#!/usr/bin/env python3
"""The Mac's pipeline list (runtime/nvn_vk_m4.c "THE MAC'S LIST"): pipes_seed_mac.bin, shipped beside ssbu_native.

  python3 tools/vk/seed_mac.py merge <out pipes_seed_mac.bin> <collected file> [<collected file> ...]
  python3 tools/vk/seed_mac.py info <file>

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


def read(path):
    data = open(path, 'rb').read()
    magic, version, key, flags = HDR.unpack_from(data)
    if magic != MAGIC or version != VERSION:
        raise SystemExit('%s: not a pipeline list' % path)
    size = 72 + key                        # compute, has_fs, two stages of 32 bytes, the key
    return (key, flags), [data[i:i + size] for i in range(HDR.size, len(data) - size + 1, size)]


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
    elif len(sys.argv) == 3 and sys.argv[1] == 'info':
        info(sys.argv[2])
    else:
        raise SystemExit(__doc__)
