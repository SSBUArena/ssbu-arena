"""runtime/nvn_vk_store_list.h: where the shader containers are in data.arc, so that an install reads those places and not all of its 16 GB.

    1. one whole read by the game:  SSBU_VK_STORE_DUMP=<dump file>  SSBU_VK_CONTAINERS=<new folder>     (nvn_vk_store.c)
    2. python tools/vk/store_list.py <dump file> <that folder> <size of data.arc>

The header holds places, sizes and fingerprints only, nothing of the files' content. Of files that hold the same containers the smallest
set is kept."""
import os
import struct
import sys


def programs(path):
    """the programs of a .nush file (nvn_vk_store.c vks_nush_in: records {'NUSH', control bytes, code bytes, 0}, control, code)"""
    b, at, n = open(path, 'rb').read(), 0, 0
    while at + 16 <= len(b):
        m, a, c, _ = struct.unpack_from('<4I', b, at)
        if m != 0x4853554E:
            raise SystemExit('%s is not a .nush file' % path)
        at += 16 + ((a + 15) & ~15) + ((c + 15) & ~15)
        n += 1
    return n


def main(dump, store, total):
    rows = []
    for line in open(dump):
        p = line.split()
        rows.append((int(p[0]), int(p[1]), int(p[2], 16), frozenset(p[3:])))
    want = frozenset().union(*(r[3] for r in rows))
    left, keep = set(want), []
    while left:                                             # the file that brings most of what is still missing for its size
        r = max(rows, key=lambda r: (len(r[3] & left) / r[1], -r[0]))
        keep.append(r)
        left -= r[3]
    keep.sort()
    kind = {h: 'nush' if os.path.isfile(os.path.join(store, h + '.nush')) else 'bnsh' for h in want}
    lost = [h for h in want if not os.path.isfile(os.path.join(store, h + '.' + kind[h]))]
    if lost:
        raise SystemExit('not in %s: %s' % (store, lost[:5]))
    nush = [h for r in keep for h in r[3] if kind[h] == 'nush']
    out = ['/* made by tools/vk/store_list.py from one whole read of 13.0.5\'s data.arc: places, sizes, fingerprints (fnv-1a 64 of the',
           ' * compressed bytes) of the files that hold shader containers. No game data. */',
           '#define VKS_NPLACE %d' % len(keep), '#define VKS_LIST_TOTAL %dull' % total,
           '#define VKS_LIST_NCONT %d' % sum(k == 'bnsh' for k in kind.values()), '#define VKS_LIST_NNUSH %d' % len(nush),
           '#define VKS_LIST_NPROG %d' % sum(programs(os.path.join(store, h + '.nush')) for h in nush),
           'static const VksPlace vks_place[VKS_NPLACE ? VKS_NPLACE : 1] = {']
    out += ['    {%dull, %d, 0x%016xull},' % r[:3] for r in keep] + ['};', '']
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'runtime', 'nvn_vk_store_list.h')
    with open(path, 'w', newline='\n') as f:
        f.write('\n'.join(out))
    print('%d files of %d kept (%.0f MB compressed), %d containers and materials' % (len(keep), len(rows), sum(r[1] for r in keep) / 1e6, len(want)))


if __name__ == '__main__':
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    main(sys.argv[1], sys.argv[2], int(sys.argv[3]))
