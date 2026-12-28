"""macOS: the game's address range reserved in the exe itself (tools/lifter/build.py cmd_link calls reserve()).

The game's code and data hold absolute addresses (main at 0x7100000000, the script modules, the SDK and the runtime's
placeholders up to 0x7600000000: runtime/hostrt.h), so the runtime must get exactly those pages. On macOS the system's own
allocator reserves about 26 GB at a random place in 0x7000000000..0x7e00000000 before any code of ours runs, and Metal more
later: the range was taken in most starts. A segment without content and without rights, written into the linked exe, makes
the kernel set the range aside when it loads the program, before all of them. It costs address space only. plat_posix.c
VirtualAlloc finds it by its name and maps the game's memory over it.

The kernel moves the whole program by a random distance under 1 GB at each start: the segment begins 4 GB early for it.
The exe is signed again (ad hoc) afterwards: the linker's own signature no longer fits.
"""
import struct
import subprocess
import sys

NAME = b'__GUEST'
LOW, SIZE = 0x7000000000, 0x640000000           # .. 0x7640000000
LINK_FLAGS = ['-Wl,-headerpad,0x400']           # room for one more load command
LC_SEGMENT_64, LC_CODE_SIGNATURE = 0x19, 0x1d


def add_segment(d):
    """the Mach-O file `d` (a bytearray) with the segment added before __LINKEDIT, which has to stay the last"""
    magic, _, _, _, n, size = struct.unpack_from('<6I', d, 0)
    if magic != 0xfeedfacf:
        raise SystemExit('mac_reserve: not a 64-bit Mach-O file')
    at, room, last = 32, len(d), None
    for _ in range(n):
        cmd, length = struct.unpack_from('<2I', d, at)
        if cmd == LC_SEGMENT_64:
            name = bytes(d[at + 8:at + 24]).rstrip(b'\0')
            if name == NAME:
                return d
            if name == b'__LINKEDIT':
                last = at
            for k in range(struct.unpack_from('<I', d, at + 64)[0]):
                off = struct.unpack_from('<I', d, at + 72 + 80 * k + 48)[0]
                room = min(room, off or room)
        at += length
    if last is None or room - at < 72:
        raise SystemExit('mac_reserve: no room for a load command (link with %s)' % LINK_FLAGS[0])
    d[last + 72:at + 72] = d[last:at]
    d[last:last + 72] = struct.pack('<2I16s4Q2i2I', LC_SEGMENT_64, 72, NAME, LOW, SIZE, 0, 0, 3, 0, 0, 0)
    struct.pack_into('<2I', d, 16, n + 1, size + 72)
    return d


def reserve(exe):
    subprocess.run(['codesign', '--remove-signature', exe], check=True, capture_output=True)
    with open(exe, 'rb') as f:
        d = add_segment(bytearray(f.read()))
    with open(exe, 'wb') as f:
        f.write(d)
    subprocess.run(['codesign', '-s', '-', '-f', exe], check=True, capture_output=True)


if __name__ == '__main__':
    reserve(sys.argv[1])
