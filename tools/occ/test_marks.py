#!/usr/bin/env python3
"""Runs test_marks.c: the mark routines as they are (game DLL's flags, then the script modules'), then with planted faults,
each of which it must find.   python tools/occ/test_marks.py [work folder]"""
import os, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
RUNTIME = os.path.join(HERE, '..', '..', 'runtime')
CLANG = os.environ.get('RECOMP_CLANG', r'C:\llvm-9.0.0\bin\clang.exe')

STUB = '''
    .text
    .globl occ_test_call
    .def occ_test_call; .scl 2; .type 32; .endef
occ_test_call:
''' + ''.join('    pushq %%%s\n' % r for r in 'rbx rbp rsi rdi r12 r13 r14 r15'.split()) + '''    subq $0xc8, %rsp
''' + ''.join('    movups %%xmm%d, %d(%%rsp)\n' % (k, 16 * (k - 6)) for k in range(6, 16)) + '''    movq %rdx, 0xa8(%rsp)
    movq %r8, 0xb0(%rsp)
''' + ''.join('    movups %d(%%rcx), %%xmm%d\n' % (128 + 16 * k, k) for k in range(16)) \
    + ''.join('    movq %d(%%rcx), %%%s\n' % (8 * k, r) for k, r in enumerate('rax . rdx rbx . rbp rsi rdi r8 r9 r10 r11 r12 r13 r14 r15'.split()) if r != '.') + '''    movq 8(%rcx), %rcx
    call *0xb0(%rsp)
    movq %rax, 0xb8(%rsp)
    movq 0xa8(%rsp), %rax
''' + ''.join('    movq %%%s, %d(%%rax)\n' % (r, 8 * k) for k, r in enumerate('. rcx rdx rbx . rbp rsi rdi r8 r9 r10 r11 r12 r13 r14 r15'.split()) if r != '.') + '''    movq 0xb8(%rsp), %rcx
    movq %rcx, (%rax)
''' + ''.join('    movups %%xmm%d, %d(%%rax)\n' % (k, 128 + 16 * k) for k in range(16)) \
    + ''.join('    movups %d(%%rsp), %%xmm%d\n' % (16 * (k - 6), k) for k in range(6, 16)) + '''    addq $0xc8, %rsp
''' + ''.join('    popq %%%s\n' % r for r in 'r15 r14 r13 r12 rdi rsi rbp rbx'.split()) + '    retq\n'

# (what, [(text in occ_marks.S, instead, how many times it is there)], the build it is for: 'game', 'modules' or both)
FAULTS = [
    ('a mark left out', [('    movb    $1, 0x10000000(%r11)\n', '', 1)], 'game'),
    ('the mark of the block after', [('    movb    $1, 0x10000000(%r11)\n', '    movb    $1, 0x10000001(%r11)\n', 1)], 'game'),
    ('the block of a store\'s last byte', [('    shrq    $8, %r11\n', '    addq    $7, %r11\n    shrq    $8, %r11\n', 1)], 'game'),
    ('the mark before the store', [('    \\mov    \\reg, (%r11)\n    BLOCK\n', '    pushq   %r11\n    BLOCK\n    popq    %r11\n    \\mov    \\reg, (%r11)\n', 1)], 'game'),
    ('the table\'s end not kept', [('    andl    $0x1fffffff, %r11d\n', '    andl    $0x0fffffff, %r11d\n', 1)], 'game'),
    ('an ordered store that compares', [('    \\mov    \\reg, (%r11)\n    BLOCK\n', '    \\cmp    \\reg, (%r11)\n    je      1f\n    \\mov    \\reg, (%r11)\n    BLOCK\n1:\n', 1)], 'game'),
    ('the compare of 32 bits for every size', [('    \\cmp    \\reg, (%r11)\n    jne', '    cmpl    %r10d, (%r11)\n    jne', 1)], 'game'),
    ('the compare of 16 bytes sees 8', [('cmpl    $0xffff, %r10d', 'cmpb    $0xff, %r10b', 1)], 'game'),
    ('a register lost', [('    shrq    $8, %r11\n', '    movq    %r11, %rax\n    shrq    $8, %r11\n', 1)], 'game'),
    ('a mark left out', [('    addq    r1_m1(%rip), %rax\n    movb    $1, (%rax)\n', '', 1)], 'modules'),
    ('the second window\'s mark left out', [('    addq    r1_m2(%rip), %rax\n    movb    $1, (%rax)\n', '', 1)], 'modules'),
    ('the mark of the page before', [('    addq    r1_m1(%rip), %rax\n    movb    $1, (%rax)\n', '    addq    r1_m1(%rip), %rax\n    movb    $1, -1(%rax)\n', 1)], 'modules'),
    ('a store over two pages marks one', [('    ja      21f\n', '', 1)], 'modules'),
    ('the second page looked for a byte late', [('$(0x1000 - \\bytes)', '$(0x1001 - \\bytes)', 1)], 'modules'),
    ('the second page of a store at a page\'s end marked for nothing', [('$(0x1000 - \\bytes)', '$(0xfff - \\bytes)', 1), ('MARK    (\\bytes - 1)', 'MARK    \\bytes', 1)], 'modules'),
    ('the mark after the store', [('    MARK    0\n', '    \\ins\n    MARK    0\n', 1)], 'modules'),
    ('the window\'s end taken in', [('    cmpq    r1_n1(%rip), %rax\n    jae     11f', '    cmpq    r1_n1(%rip), %rax\n    ja      11f', 1)], 'modules'),
    ('a register lost', [('    popq    %rax\n#ifdef __ELF__\n    .cfi_adjust_cfa_offset -8\n', '    leaq 8(%rsp), %rsp\n#ifdef __ELF__\n    .cfi_adjust_cfa_offset -8\n', 1)], 'modules'),
    ('an indirect call: the word not compared', [('    cmpq    %r10, %r11\n    jne     1f\n', '', 1)], 'game'),
    ('an indirect call: 32 bits of the address compared', [('    cmpq    %r10, %r11\n', '    cmpl    %r10d, %r11d\n', 1)], 'game'),
    ('an indirect call: the offset not signed', [('    movslq  %eax, %rax\n', '    movl    %eax, %eax\n', 1)], 'game'),
]


def build(work, name, marks, flags):
    s, stub, exe = (os.path.join(work, name + e) for e in ('.S', '_stub.S', '.exe'))
    open(s, 'w', newline='\n').write(marks)
    open(stub, 'w', newline='\n').write(STUB)
    r = subprocess.run([CLANG, '-O2', '-w', '-DR1_MARK', '-fno-strict-aliasing', *flags, '-I', RUNTIME, os.path.join(HERE, 'test_marks.c'), s, stub, '-o', exe], capture_output=True, text=True)
    if r.returncode:
        sys.exit('%s: %s' % (name, r.stderr[-3000:]))
    r = subprocess.run([exe], capture_output=True, text=True, creationflags=subprocess.IDLE_PRIORITY_CLASS)
    return r.returncode, r.stdout.strip()


def main():
    work = sys.argv[1] if len(sys.argv) > 1 else tempfile.mkdtemp()
    os.makedirs(work, exist_ok=True)
    text, jobs = open(os.path.join(HERE, 'occ_marks.S')).read(), []
    both = [('game', ['-DR1_GAMEDLL', '-DRECOMP_ICACHE']), ('modules', [])]
    for name, flags in both:
        jobs.append((None, name, name, text, flags))
    for k, (what, changes, only) in enumerate(FAULTS):
        t = text
        for a, b, n in changes:
            if t.count(a) != n:
                sys.exit('%s: its text is there %d times' % (what, t.count(a)))
            t = t.replace(a, b)
        jobs += [(what, name, 'fault%d_%s' % (k, name), t, flags) for name, flags in both if name == only]
    ok = True
    with ThreadPoolExecutor(2) as pool:                    # (two at a time, idle priority: the machine is shared)
        for (what, name, *_), (code, out) in zip(jobs, pool.map(lambda j: build(work, *j[2:]), jobs)):
            good = (code == 0) == (what is None)
            ok &= good
            print('%-8s %s' % (name, out if what is None else 'fault: %-66s %s' % (what, 'found: ' + out.split('\n')[-1] if good else 'NOT FOUND')), flush=True)
    print('ok' if ok else 'FAILED')
    return not ok


if __name__ == '__main__':
    sys.exit(main())
