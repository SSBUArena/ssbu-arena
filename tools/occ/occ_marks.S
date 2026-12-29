/* The stores of the code occ_opt.c writes, as routines: the one place that code marks what it wrote in. test_marks.c runs each beside
 * runtime.h's own over every offset in a page.
 *
 *   occ_w8 .. occ_w64       r11 the address, r10 the value (its low bits): a plain store
 *   occ_l8 .. occ_l64       the same, ordered (stlr): marks without a compare
 *   occ_w128_0 .. _4        16 bytes from xmm0 .. xmm4; xmm5 and r10 are theirs
 *
 * They keep every other register; EFLAGS, r10 and r11 not.
 *
 * The game DLL's (R1_GAMEDLL) set one byte for each 256-byte block in the table at R1_BT (runtime.h: what a mark covers): compare,
 * store, mark. A store that changes nothing is not made. The mark comes after the store: a thread stopped between the two has its store
 * found at the next sweep.
 *
 * The script modules' mark the page of a store in the runtime's maps, both pages of one over a page's end, at every store and before
 * it: a store may fault (the ring's pages that are read-only until their first write), and the mark is there by then. */

    .text
#ifdef R1_GAMEDLL
.macro BLOCK
    shrq    $8, %r11
    andl    $0x1fffffff, %r11d
    movb    $1, 0x10000000(%r11)
.endm
.macro ROUTINE name
    .globl  \name
    .def \name; .scl 2; .type 32; .endef
    .p2align 4
\name:
.endm
.macro STORE bits, cmp, mov, reg
    ROUTINE occ_w\bits
    \cmp    \reg, (%r11)
    jne     occ_l\bits
    retq
    ROUTINE occ_l\bits
    \mov    \reg, (%r11)
    BLOCK
    retq
.endm
    STORE   8, cmpb, movb, %r10b
    STORE   16, cmpw, movw, %r10w
    STORE   32, cmpl, movl, %r10d
    STORE   64, cmpq, movq, %r10
.macro WIDE k
    ROUTINE occ_w128_\k
    movdqu  (%r11), %xmm5
    pcmpeqb %xmm\k, %xmm5
    pmovmskb %xmm5, %r10d
    cmpl    $0xffff, %r10d
    je      1f
    movups  %xmm\k, (%r11)
    BLOCK
1:  retq
.endm

/* call_indirect with RECOMP_ICACHE (runtime.h): rdx the guest address, r8 the site's cache word; rax: the function to call
 * with rcx = c, rdx, r8. Keeps rcx, rdx, r8. */
    .globl  occ_target
    .def occ_target; .scl 2; .type 32; .endef
    .p2align 4
occ_target:
    movq    (%r8), %rax
    leaq    rt_ic_miss(%rip), %r9
    testq   %rax, %rax
    je      1f
    movabsq $-0x7100000000, %r10
    addq    %rdx, %r10
    movq    %rax, %r11
    shrq    $32, %r11
    cmpq    %r10, %r11
    jne     1f
    movslq  %eax, %rax
    addq    %r9, %rax
    retq
1:  movq    %r9, %rax
    retq
#else
/* the page of address off(%r11), if it is in a window; rax is free */
.macro MARK off
    leaq    \off(%r11), %rax
    subq    r1_lo1(%rip), %rax
    cmpq    r1_n1(%rip), %rax
    jae     11f
    shrq    $12, %rax
    addq    r1_m1(%rip), %rax
    movb    $1, (%rax)
    jmp     12f
11: movabsq $-0x7100000000, %rax
    leaq    \off(%rax, %r11), %rax
    cmpq    r1_n2(%rip), %rax
    jae     12f
    shrq    $12, %rax
    addq    r1_m2(%rip), %rax
    movb    $1, (%rax)
12:
.endm

/* name: marks and stores; bytes; the store instruction with its operand */
.macro MARKED name, bytes, ins:vararg
    .globl  \name
    .def \name; .scl 2; .type 32; .endef
    .p2align 4
    .seh_proc \name
\name:
    pushq   %rax
    .seh_stackalloc 8
    .seh_endprologue
    MARK    0
.if \bytes > 1
    movl    %r11d, %eax
    andl    $0xfff, %eax
    cmpl    $(0x1000 - \bytes), %eax
    ja      21f
.endif
20: \ins
    popq    %rax
    retq
.if \bytes > 1
21: MARK    (\bytes - 1)
    jmp     20b
.endif
    .seh_endproc
.endm

    MARKED  occ_l8, 1, movb %r10b, (%r11)
    MARKED  occ_l16, 2, movw %r10w, (%r11)
    MARKED  occ_l32, 4, movl %r10d, (%r11)
    MARKED  occ_l64, 8, movq %r10, (%r11)
.macro ALWAYS name, is
    .globl  \name
    .def \name; .scl 2; .type 32; .endef
    .p2align 4
\name:
    jmp     \is
.endm
    ALWAYS  occ_w8, occ_l8
    ALWAYS  occ_w16, occ_l16
    ALWAYS  occ_w32, occ_l32
    ALWAYS  occ_w64, occ_l64
.macro WIDE k
    MARKED  occ_w128_\k, 16, movups %xmm\k, (%r11)
.endm
#endif
    WIDE 0
    WIDE 1
    WIDE 2
    WIDE 3
    WIDE 4
