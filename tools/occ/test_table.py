#!/usr/bin/env python3
"""Runs test_table.c (a sweep while a thread is held opening a page of the mark table) on runtime/r1_table.h as it is, then with planted
faults, each of which it must find.   python tools/occ/test_table.py [work folder]      (Windows)"""
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TABLE = os.path.join(HERE, '..', '..', 'runtime', 'r1_table.h')
CLANG = os.environ.get('RECOMP_CLANG', r'C:\llvm-9.0.0\bin\clang.exe')
BUSY = '    long n = 0, m = g_bt_n; if (!g_bt_busy) return 0;\n'
FAULTS = [
    ('a sweep asks the list alone', [(BUSY, '    return 0; long n = 0, m = g_bt_n;\n')]),
    ('a page says it is open only when it is listed (the way before 29/12: open first, list after)',
     [('        int was = __atomic_exchange_n(&g_bt_page[i], 1, __ATOMIC_ACQ_REL); BT_TEST(1);\n', '        int was = 1;\n'),
      ('    BT_TEST(4); InterlockedDecrement(&g_bt_busy);\n', '    BT_TEST(1); BT_TEST(4); if (!__atomic_exchange_n(&g_bt_page[p], 1, __ATOMIC_ACQ_REL)) { LONG k = InterlockedIncrement(&g_bt_n) - 1; BT_TEST(2); BT_TEST(3); '
       '__atomic_store_n(&g_bt_list[k], (uint32_t)p + 1, __ATOMIC_RELEASE); } InterlockedDecrement(&g_bt_busy);\n')]),
    ('the table given back while a thread is held there', [('    if (g_bt_busy) return 0; ', '    ')]),
]


def run(work, name, text):
    folder = os.path.join(work, name)
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, 'r1_table.h'), 'w', newline='\n') as f:
        f.write(text)
    exe = os.path.join(folder, 'test.exe')
    r = subprocess.run([CLANG, '-O2', '-w', '-I', folder, os.path.join(HERE, 'test_table.c'), '-o', exe], capture_output=True, text=True)
    if r.returncode:
        sys.exit(name + ': ' + r.stderr[-3000:])
    r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    return r.returncode, r.stdout.strip()


def main():
    work = sys.argv[1] if len(sys.argv) > 1 else tempfile.mkdtemp()
    with open(TABLE, encoding='utf-8') as f:
        text = f.read()
    code, out = run(work, 'as_is', text)
    print(out)
    ok = code == 0
    for i, (what, changes) in enumerate(FAULTS):
        t = text
        for a, b in changes:
            if t.count(a) != 1:
                sys.exit('%s: its text is there %d times' % (what, t.count(a)))
            t = t.replace(a, b)
        code, out = run(work, 'fault%d' % i, t)
        ok &= code != 0
        print('fault: %-90s %s' % (what, 'found: ' + out.replace('\n', ' | ')[:330] if code else 'NOT FOUND'))
    print('ok' if ok else 'FAILED')
    return not ok


if __name__ == '__main__':
    sys.exit(main())
