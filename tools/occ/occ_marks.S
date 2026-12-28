/* The stores of the code occ_opt.c writes: compare, mark the page, store. runtime.h's wr / wrv / stl (R1_MARK, and with
 * R1_GAMEDLL the compare of R1_MARKCMP) as routines, the one place that code marks pages in. test_marks.c runs each beside
 * runtime.h's own over every offset in a page, both windows and their ends, r1_mcmp 0 and 1.
 *
 *   occ_w8 .. occ_w64       r11 the address, r10 the value (its low bits): a plain store
 *   occ_l8 .. occ_l64       the same, ordered (stlr): marks without a compare
 *   occ_w128_0 .. _4        16 bytes from xmm0 .. xmm4; xmm5 and r10 are theirs
 *
 * They keep every other register; EFLAGS, r10 and r11 not. The script modules' (no R1_GAMEDLL) mark at every store.
 * As in runtime.h the page is marked before the store is made: a store may fault (the ring's pages that are read-only
 * until their first write), and the mark is there by then.
 * The quick way (nothing changed) is a leaf; the other pushes a register and has its unwind data. */

#ifdef __ELF__
/* Linux: the build has no page marks yet (R1_MARK), so the same routines are the stores alone. An ordered store is a plain one on
 * x86. occ_target's arguments are System V's: rsi the guest address, rdx the site's cache word; it keeps rdi, rsi, rdx. */
#ifdef R1_MARK
#error "occ_marks.S: the page marks are not written for ELF yet"
#endif
.macro STORE name, ins:vararg
    .globl  \name
    .hidden \name
    .type   \name, @function
    .p2align 4
\name:
    .cfi_startproc
    \ins
    retq
    .cfi_endproc
    .size   \name, . - \name
.endm
    .text
    STORE   occ_l8, movb %r10b, (%r11)
    STORE   occ_l16, movw %r10w, (%r11)
    STORE   occ_l32, movl %r10d, (%r11)
    STORE   occ_l64, movq %r10, (%r11)
    STORE   occ_w8, movb %r10b, (%r11)
    STORE   occ_w16, movw %r10w, (%r11)
    STORE   occ_w32, movl %r10d, (%r11)
    STORE   occ_w64, movq %r10, (%r11)
    STORE   occ_w128_0, movups %xmm0, (%r11)
    STORE   occ_w128_1, movups %xmm1, (%r11)
    STORE   occ_w128_2, movups %xmm2, (%r11)
    STORE   occ_w128_3, movups %xmm3, (%r11)
    STORE   occ_w128_4, movups %xmm4, (%r11)
#ifdef RECOMP_ICACHE
    .globl  occ_target
    .hidden occ_target
    .hidden rt_ic_miss
    .type   occ_target, @function
    .p2align 4
occ_target:
    .cfi_startproc
    movq    (%rdx), %rax
    leaq    rt_ic_miss(%rip), %r9
    testq   %rax, %rax
    je      1f
    movabsq $-0x7100000000, %r10
    addq    %rsi, %r10
    movq    %rax, %r11
    shrq    $32, %r11
    cmpq    %r10, %r11
    jne     1f
    movslq  %eax, %rax
    addq    %r9, %rax
    retq
1:  movq    %r9, %rax
    retq
    .cfi_endproc
    .size   occ_target, . - occ_target
#endif
    .section .note.GNU-stack, "", @progbits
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

    .text
    MARKED  occ_l8, 1, movb %r10b, (%r11)
    MARKED  occ_l16, 2, movw %r10w, (%r11)
    MARKED  occ_l32, 4, movl %r10d, (%r11)
    MARKED  occ_l64, 8, movq %r10, (%r11)

#ifdef R1_GAMEDLL
.macro PLAIN name, slow, cmp:vararg
    .globl  \name
    .def \name; .scl 2; .type 32; .endef
    .p2align 4
\name:
    \cmp
    jne     \slow
    cmpl    $0, r1_mcmp(%rip)
    je      \slow
.endm
    PLAIN   occ_w8, occ_l8, cmpb %r10b, (%r11)
    movb    %r10b, (%r11)
    retq
    PLAIN   occ_w16, occ_l16, cmpw %r10w, (%r11)
    movw    %r10w, (%r11)
    retq
    PLAIN   occ_w32, occ_l32, cmpl %r10d, (%r11)
    movl    %r10d, (%r11)
    retq
    PLAIN   occ_w64, occ_l64, cmpq %r10, (%r11)
    movq    %r10, (%r11)
    retq
.macro WIDE k
    MARKED  occ_m128_\k, 16, movups %xmm\k, (%r11)
    .globl  occ_w128_\k
    .def occ_w128_\k; .scl 2; .type 32; .endef
    .p2align 4
occ_w128_\k:
    movdqu  (%r11), %xmm5
    pcmpeqb %xmm\k, %xmm5
    pmovmskb %xmm5, %r10d
    cmpl    $0xffff, %r10d
    jne     occ_m128_\k
    cmpl    $0, r1_mcmp(%rip)
    je      occ_m128_\k
    movups  %xmm\k, (%r11)
    retq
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
#endif                                                      /* __ELF__ */
