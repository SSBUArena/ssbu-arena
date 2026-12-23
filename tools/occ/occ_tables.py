"""Where each `br` of a compiler's jump table goes (OpenSmash's tools/lift.py, Lifter.analyze_tables, the same analysis).

Arena's own lifter needs none of it: its C jumps to any address of the function through one big switch. Code that is to know its
jumps (occ_opt.c) needs the tables."""
import bisect
import struct


def sx(v, bits):
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


def gpr_defs(w):
    """General-purpose registers an instruction writes (branches excluded: see callers)."""
    op0 = (w >> 25) & 0xF
    if op0 in (8, 9) or op0 & 7 == 5:
        return (w & 31,)
    if op0 & 5 == 4:
        group, vec, rn, rt = (w >> 27) & 7, (w >> 26) & 1, (w >> 5) & 31, w & 31
        out = []
        if group == 1:
            if vec:
                if (w >> 23) & 1:
                    out.append(rn)                      # post-indexed structure access
            elif (w >> 22) & 1:
                out.append(rt)                          # load-exclusive / load-acquire
                if (w >> 21) & 1:
                    out.append((w >> 10) & 31)
            else:
                out.append((w >> 16) & 31)              # store-exclusive status
        elif group == 3:
            if not vec:
                out.append(rt)
        elif group == 5:
            if (w >> 22) & 1 and not vec:
                out += [rt, (w >> 10) & 31]
            if (w >> 23) & 1:
                out.append(rn)
        elif group == 7:
            if not vec and (w >> 22) & 3:
                out.append(rt)
            if not (w >> 24) & 1 and not (w >> 21) & 1 and (w >> 10) & 1:
                out.append(rn)
        return tuple(out)
    if op0 & 7 == 7:
        if w & 0x7F200000 == 0x1E200000 and not (w >> 10) & 0x3F:   # fp <-> integer
            return (w & 31,) if (w >> 16) & 7 in (0, 1, 4, 5, 6) else ()
        if w & 0x7F200000 == 0x1E000000:                            # fp -> fixed point
            return (w & 31,) if (w >> 16) & 7 in (0, 1) else ()
        if w & 0xBFE08400 == 0x0E000400 and (w >> 11) & 15 in (5, 7):   # umov / smov
            return (w & 31,)
        return ()
    if w >> 20 == 0xD53:                                            # mrs
        return (w & 31,)
    return ()


class Tables:
    """find(start, end): ({pc of a `br`: its sorted targets}, [the ones that look like a table's and are not known for sure]).
    A `br` in neither is a tail call. All are offsets in img."""

    def __init__(self, img):
        self.img = img

    def find(self, start, end):
        self.fstart, self.fend, self.unresolved, self.assumed = start, end, [], set()
        self.words = struct.unpack_from('<%dI' % ((end - start) // 4), self.img, start)
        self.analyze_tables()
        sure = {start + 4 * i: sorted(t) for i, t in self.table_at.items() if t and i not in self.assumed}
        return sure, [start + 4 * i for i in sorted(self.assumed | set(self.unresolved) | {i for i, t in self.table_at.items() if not t})]

    def find_def(self, r, i):
        """Index of the nearest instruction before index i that writes xR, or None if
        straight-line control cannot be followed back that far."""
        ws = self.words
        for j in range(i - 1, max(i - 256, -1), -1):
            w = ws[j]
            if (w >> 25) & 0xE == 0xA and w >> 20 != 0xD53:   # branches, exceptions, system
                if w & 0xFC000000 == 0x14000000 or w & 0xFFFFFC1F in (0xD65F0000, 0xD61F0000):
                    return None                           # b / ret / br: nothing falls through
                if (w & 0xFC000000 == 0x94000000 or w & 0xFFFFFC1F == 0xD63F0000) and (r <= 18 or r == 30):
                    return None                           # calls clobber caller-saved registers
            elif r in gpr_defs(w):
                return j
        return None

    def analyze_tables(self):
        """Resolve each `br` of the current function that is a compiler jump-table dispatch:

            ldrsw off, [table, idx, lsl #2] ; add t, off, table ; br t

        Entries are 32-bit offsets from the table. The table address is often hoisted into a
        callee-saved register far from the dispatch, so it is found by walking definitions
        backwards over the function's direct control-flow edges: every definition reached
        must evaluate to the same link-time constant. Table edges themselves are not added to
        the graph - whatever lies behind a case block is the dispatch that jumped to it, which
        the walk reaches anyway. A table's length is bounded by the next table of the same
        function (the compiler lays them out back to back) and by its entries staying inside
        the function; an over-long table only adds cases that are never taken."""
        ws, n = self.words, len(self.words)
        self.table_at = {}
        brs = [i for i, w in enumerate(ws) if w & 0xFFFFFC1F == 0xD61F0000]
        if not brs:
            return
        falls, preds = [True] * n, {}
        for i, w in enumerate(ws):
            t = None
            if w & 0x7C000000 == 0x14000000:
                if not w >> 31:
                    falls[i], t = False, i + sx(w & 0x3FFFFFF, 26)
            elif w & 0x7E000000 == 0x34000000 or w & 0xFF000010 == 0x54000000:
                t = i + sx((w >> 5) & 0x7FFFF, 19)
            elif w & 0x7E000000 == 0x36000000:
                t = i + sx((w >> 5) & 0x3FFF, 14)
            elif w & 0xFFFFFC1F in (0xD65F0000, 0xD61F0000) or w >> 16 == 0 or w == 0xE7FFDEFE:
                falls[i] = False
            if t is not None and 0 <= t < n:
                preds.setdefault(t, []).append(i)

        def before(i):
            return ([i - 1] if i and falls[i - 1] else []) + preds.get(i, [])

        def reach(r, i, strict, depth=0):
            """Link-time constants xR can hold on entry to instruction i.

            Strict: None unless every definition reaching i is such a constant. Lenient: just
            the constants found, ignoring paths that end in a call clobber, a non-constant
            definition or the function entry - the graph has infeasible paths (e.g. the
            fall-through after a call that never returns), so callers must validate."""
            if depth > 3 or i == 0:
                return None if strict else set()
            values, seen, stack = set(), set(), before(i)
            while stack:
                j = stack.pop()
                if j in seen:
                    continue
                seen.add(j)
                w = ws[j]
                if (w >> 25) & 0xE == 0xA and w >> 20 != 0xD53:
                    if (w & 0xFC000000 == 0x94000000 or w & 0xFFFFFC1F == 0xD63F0000) and (r <= 18 or r == 30):
                        if strict:
                            return None
                        continue
                elif r in gpr_defs(w):
                    pc = self.fstart + j * 4
                    if w & 0x1F000000 == 0x10000000:              # adr / adrp
                        imm = sx((((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3), 21)
                        values.add((pc & ~0xFFF) + (imm << 12) if w >> 31 else pc + imm)
                        continue
                    if w & 0xFFC00000 == 0x91000000:              # add xR, xS, #imm
                        src, add = reach((w >> 5) & 31, j, strict, depth + 1), (w >> 10) & 0xFFF
                    elif w & 0xFFE0FFE0 == 0xAA0003E0:            # mov xR, xS
                        src, add = reach((w >> 16) & 31, j, strict, depth + 1), 0
                    else:
                        src = None
                    if strict and (src is None or len(src) != 1):
                        return None
                    values.update(v + add for v in src or ())
                    continue
                if j == 0:
                    if strict:
                        return None
                    continue
                stack += before(j)
            return values

        def entry(table, k):
            """Target of table entry k, if it is a plausible case label of this function."""
            at = table + 4 * k
            if table & 3 or at < 0 or at + 4 > len(self.img):
                return None
            t = table + struct.unpack_from("<i", self.img, at)[0]
            return t if self.fstart <= t < self.fend and not t & 3 else None

        def resolve(i):
            """The table address the dispatch at index i reads, or None."""
            j = self.find_def((ws[i] >> 5) & 31, i)
            if j is None or ws[j] & 0xFFE0FC00 != 0x8B000000:     # add xT, xA, xB
                return None
            r1, r2 = (ws[j] >> 5) & 31, (ws[j] >> 16) & 31
            for off, other in ((r1, r2), (r2, r1)):
                k = self.find_def(off, j)
                if k is None:
                    continue
                load = ws[k]
                if load & 0xFFE00C00 != 0xB8A00800 or not (load >> 12) & 1:
                    continue
                base = (load >> 5) & 31   # the table, as the load addressed it
                looked.add(i)
                tables = reach(base, k, True)
                strict = bool(tables) and len(tables) == 1
                if not strict:
                    tables = {t for t in reach(base, k, False) if entry(t, 0) is not None}
                if len(tables) == 1:
                    table = next(iter(tables))
                    # The add's other operand must hold that same table address. Usually it is
                    # the load's base register itself; sometimes a copy made before the load
                    # overwrote the original.
                    again = self.find_def(other, j)
                    same = other == base and off != base and (again is None or again < k)
                    if not same:
                        held = reach(other, j, True)
                        if not held or len(held) != 1:
                            held = reach(other, j, False)
                        same = held == {table}
                    if same and entry(table, 0) is not None:
                        if not strict:
                            self.assumed.add(i)
                        return table
                return None
            return None

        def small(i):
            """The other form (LLVM's for small tables, as in Rust code): entries of 1 or 2 bytes,
            each a count of instructions past an anchor the code takes with adr:
                adr xT, table ; adr xA, anchor ; ldrb/ldrh wE, [xT, xI] ; add xA, xA, xE, lsl #2 ; br xA
            (anchor, table, entry size, signed, shift), or None."""
            j = self.find_def((ws[i] >> 5) & 31, i)
            if j is None or ws[j] & 0xFFE00000 != 0x8B000000:      # add xD, xN, xM, lsl #s
                return None
            shift, rn_, rm_ = (ws[j] >> 10) & 63, (ws[j] >> 5) & 31, (ws[j] >> 16) & 31
            k = self.find_def(rm_, j)
            if k is None:
                return None
            load = ws[k]
            # ldrb / ldrh (register), or ldrsw (register, lsl #2): a debug build's table of 32-bit
            # offsets from an anchor of its own (adr xA, .), not from the table
            size, signed = {0x38600800: (1, False), 0x78600800: (2, False), 0xB8A00800: (4, True)}.get(load & 0xFFE00C00, (0, False))
            if not size:
                return None
            if i not in looked:
                looked.add(i)
            anchor = reach(rn_, j, True)
            table = reach((load >> 5) & 31, k, True)
            if not anchor or len(anchor) != 1 or not table or len(table) != 1:
                guessed[i] = frozenset(reach((load >> 5) & 31, k, False))
                return None
            spec = (next(iter(anchor)), next(iter(table)), size, signed, shift)
            return spec if small_targets(spec, len(self.img)) else None

        def small_targets(spec, limit):
            """A small table's targets: its entries up to `limit`, each leading into the function
            (the first that doesn't, or that leads between two of its instructions, ends it)."""
            anchor, table, size, signed, shift = spec
            targets = set()
            for e in range(min({1: 256, 2: 4096, 4: 4096}[size], (min(limit, len(self.img)) - table) // size)):
                at = table + e * size
                t = anchor + (int.from_bytes(self.img[at:at + size], "little", signed=signed) << shift)
                if not self.fstart <= t < self.fend or t & 3:   # (past the table's end: no instruction there)
                    break
                targets.add(t)
            return targets

        def large_targets(table, limit):
            targets = set()
            for e in range((min(limit, len(self.img), table + 4 * 4096) - table) // 4):
                t = entry(table, e)
                if t is None:
                    break
                targets.add(t)
            return targets

        def tables_found(guesses=()):
            """{index of `br`: targets} of the tables found so far, each ending where the next
            table of the function starts (the compiler lays them out back to back). A small
            table's entries can't show where it ends, and ones read past it are the next table's
            cases: edges from the wrong dispatch, which hide the definitions behind the right one.
            `guesses`: where tables not found yet may start, ending tables for the graph only (a
            wrong one could cut a table short; an over-long table only adds cases never taken)."""
            starts = sorted(set(bases.values()) | {s[1] for s in smalls.values()} | set(guesses))

            def limit(table):
                nxt = bisect.bisect_right(starts, table)
                return starts[nxt] if nxt < len(starts) else len(self.img)
            out = {i: large_targets(t, limit(t)) for i, t in bases.items()}
            out.update((i, small_targets(s, limit(s[1]))) for i, s in smalls.items())
            return out

        # Case blocks are reached only through their table, so a dispatch inside a case of
        # another table cannot see the definitions before that table until its edges exist:
        # resolve in passes, the graph's table edges made again after each from every table found
        # so far (small tables' too: in Rust code one match's case is often another's dispatch).
        # The small tables still to find are where the found ones may end: the table addresses
        # their dispatches could read (lenient) end tables for the graph, and a pass that changes
        # those guesses goes again even if it found nothing.
        plain = {t: list(p) for t, p in preds.items()}
        bases, smalls, pending, looked = {}, {}, list(brs), set()
        guessed, guesses = {}, set()
        for attempt in range(8):
            found = 0
            for i in pending:
                table = resolve(i)
                if table is not None:
                    bases[i], found = table, found + 1
                    continue
                spec = small(i)
                if spec:
                    smalls[i], found = spec, found + 1
            pending = [i for i in pending if i not in bases and i not in smalls]
            now = {t for i in pending for t in guessed.get(i, ())}
            if not found and now <= guesses:
                break
            guesses |= now
            preds.clear()
            preds.update((t, list(p)) for t, p in plain.items())
            for i, targets in tables_found(guesses).items():
                for t in targets:
                    ti = (t - self.fstart) // 4
                    if 0 <= ti < n:
                        preds.setdefault(ti, []).append(i)
            if not pending:
                break
        for i in pending:
            if i in looked:
                self.unresolved.append(i)
        self.table_at.update(tables_found())
