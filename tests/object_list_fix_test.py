"""tools/lifter/recomp.py's GAME_FIXES, the list of a match's objects (71003af040): the game's own code run in the Unicorn emulator, with and
without the fix, on the same random insertions and removals.

    python tests/object_list_fix_test.py MAIN.ELF [MAIN.ELF ...]        (binaries/<version>/main.elf of a finished build; no game is started)

1. The lists are the same after every step, forwards and backwards; only the next link of an object that is out differs.
2. Removal twice changes nothing. An object goes in again after it was out.
3. The crash: a walker that stands at an object while it is taken out (and the one after it too) reads an empty next link without the fix
   and finds its way back into the list with it."""
import os
import random
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LIFTER = os.path.join(HERE, '..', 'tools', 'lifter')
TAKE, PUT = 0x3AF040, 0x3AEEF0
DATA, STACK, STOP = 0x20000000, 0x30000000, 0x40000000
MGR, GROUP, OBJ = DATA + 0x100, DATA + 0x1000, DATA + 0x4000


class Game:
    def __init__(self, code):
        from unicorn import UC_ARCH_ARM64, UC_HOOK_CODE, UC_MODE_ARM, Uc
        from unicorn import arm64_const as A
        self.A, self.uc = A, Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.mem_map(0, (len(code) + 0xFFFF) & ~0xFFFF)
        self.uc.mem_write(0, code)
        for a in (DATA, STACK, STOP):
            self.uc.mem_map(a, 0x10000)
        def goes_to(a):                                  # the target of the bl / b at a
            w, = struct.unpack_from('<I', code, a)
            assert w >> 26 & 0x1F == 5
            return a + ((w & 0x3FFFFFF ^ 0x2000000) - 0x2000000) * 4
        find = goes_to(PUT + 0x40)
        for a in (find, goes_to(TAKE + 0x20), goes_to(TAKE + 0xE0)):          # the id's object (given in x0), the lock, the unlock: ret
            self.uc.mem_write(a, struct.pack('<I', 0xD65F03C0))
        self.uc.hook_add(UC_HOOK_CODE, lambda uc, a, n, u: uc.reg_write(A.UC_ARM64_REG_X0, self.found), None, find, find)
        # group k's head: +0x28 previous, +0x30 next, +0x60 its order; the list goes from the highest order down to an end mark
        self.p64(MGR + 8, GROUP)
        for k in range(6):
            self.p64(GROUP + 0x68 * k + 0x30, GROUP + 0x68 * (k - 1) if k else GROUP + 0x68 * 6)
            self.p64(GROUP + 0x68 * k + 0x28, GROUP + 0x68 * (k + 1) if k < 5 else 0)
            self.uc.mem_write(GROUP + 0x68 * k + 0x60, bytes([k]))
        self.p64(GROUP + 0x68 * 6 + 0x28, GROUP)
        self.uc.mem_write(MGR + 0x60, b'\x06')

    def p64(self, a, v): self.uc.mem_write(a, struct.pack('<Q', v))
    def g64(self, a): return struct.unpack('<Q', self.uc.mem_read(a, 8))[0]

    def call(self, at, x0, x1, x2=0):
        A = self.A
        for r, v in ((A.UC_ARM64_REG_X0, x0), (A.UC_ARM64_REG_X1, x1), (A.UC_ARM64_REG_X2, x2), (A.UC_ARM64_REG_SP, STACK + 0x8000), (A.UC_ARM64_REG_X30, STOP)):
            self.uc.reg_write(r, v)
        self.uc.emu_start(at, STOP, count=20000)
        assert self.uc.reg_read(A.UC_ARM64_REG_PC) == STOP, 'did not return'

    def put(self, i, group, order):
        self.found = OBJ + 0x100 * i
        self.uc.mem_write(self.found + 0x3A, b'\x04')
        self.call(PUT, MGR, group << 28 | i, order)

    def take(self, i): self.call(TAKE, MGR, OBJ + 0x100 * i)
    def next(self, i): return self.g64(OBJ + 0x100 * i + 0x30)

    def walk(self):
        a, out = GROUP + 0x68 * 5, []
        while a and len(out) < 200:
            out.append(a)
            a = self.g64(a + 0x30)
        assert out[-1] == GROUP + 0x68 * 6, 'the list has no end'
        for x, y in zip(out, out[1:]):
            assert self.g64(y + 0x28) == x, 'a previous link is wrong'
        return out


def one(elf):
    os.environ['RECOMP_BIN'] = os.path.dirname(os.path.abspath(elf))
    sys.path.insert(0, LIFTER)
    import recomp as R
    fixes = R.GAME_FIXES.get(R.CODE_SHA)
    assert fixes, 'no fix for this version'
    raw = open(elf, 'rb').read()
    assert R.IMG == R.fixed(raw, fixes) != raw and len(R.IMG) == len(raw)
    assert [i for i in range(0, len(raw), 4) if raw[i:i + 4] != R.IMG[i:i + 4]] == sorted(a - R.BASE + R.FILE_OFF for a in fixes)
    try:
        R.fixed(R.IMG, fixes)
        raise SystemExit('put in twice without a word')
    except ValueError:
        pass
    code = lambda img: img[R.FILE_OFF:R.FILE_OFF + R.TEXT_SIZE]
    old, new = Game(code(raw)), Game(code(R.IMG))
    rnd, inside, steps, again, empty, met = random.Random(880), set(), 0, 0, 0, 0
    for _ in range(4000):
        i = rnd.randrange(24)
        if i not in inside:
            if rnd.random() < .15:                       # taken out while it is out already
                was = new.walk()
                old.take(i), new.take(i)
                assert new.walk() == was
                again += 1
            g, o = rnd.randrange(6), rnd.randrange(8)
            for m in (old, new):
                m.put(i, g, o)
            inside.add(i)
        else:
            chain = new.walk()
            run = [i]                                    # 1 to 3 in a row, the first one first: the walker stands at i
            while len(run) < 3 and rnd.random() < .5:
                n = chain[chain.index(OBJ + 0x100 * run[-1]) + 1]
                if n < OBJ:
                    break
                run.append((n - OBJ) // 0x100)
            for k in run:
                old.take(k), new.take(k)
                inside.discard(k)
            empty += old.next(i) == 0
            a, hops, live = new.next(i), 0, set(new.walk())
            while a not in live:
                assert a and hops < 5, 'the walker is lost'
                a, hops = new.g64(a + 0x30), hops + 1
            met += 1
        assert old.walk() == new.walk() and len(new.walk()) == len(inside) + 7
        steps += 1
    assert empty == met
    print('ok  %s: %d steps, the lists always the same; %d removals of an object already out changed nothing; a walker at a removed object: %d of %d '
          'empty links without the fix, 0 with it' % (os.path.basename(os.path.dirname(os.path.abspath(elf))), steps, again, empty, met))


if __name__ == '__main__':
    files = sys.argv[1:] or sys.exit(__doc__)
    if len(files) == 1:
        one(files[0])
    else:
        sys.exit(any([subprocess.run([sys.executable, os.path.abspath(__file__), f]).returncode for f in files]))
