/* macOS on Apple silicon, and Linux on x86-64: what the rollback engine (r1_state.c and the files it includes, os_threads.c) asks of Windows and
 * nothing else in the runtime does: other threads held and their registers read, faults offered to handlers in order, the
 * thread block (TEB) fields that say which stack and which fiber a thread runs on. Implemented in plat_posix.c. */
#pragma once
#include "windows.h"

#define EXCEPTION_ACCESS_VIOLATION 0xC0000005u
#define EXCEPTION_SINGLE_STEP 0x80000004u
#define EXCEPTION_CONTINUE_SEARCH 0
#define EXCEPTION_CONTINUE_EXECUTION (-1)
/* Rip / Rsp: the program counter and the stack pointer; Rcx / Rdx / EFlags: 0 on macOS (x86-64 names in reports) */
typedef struct CONTEXT { DWORD ContextFlags, EFlags; uint64_t Rip, Rsp, Rcx, Rdx; } CONTEXT;
#define CONTEXT_CONTROL 1
#define CONTEXT_FULL 3
typedef struct EXCEPTION_RECORD { DWORD ExceptionCode, ExceptionFlags; void *ExceptionAddress; DWORD NumberParameters; ULONG_PTR ExceptionInformation[4]; } EXCEPTION_RECORD;
struct EXCEPTION_POINTERS { EXCEPTION_RECORD *ExceptionRecord; CONTEXT *ContextRecord; };
typedef LONG (CALLBACK *PVECTORED_EXCEPTION_HANDLER)(struct EXCEPTION_POINTERS *);
void *AddVectoredExceptionHandler(ULONG first, PVECTORED_EXCEPTION_HANDLER fn);      /* memory faults only; never removed */
BOOL GetThreadContext(HANDLE thread, CONTEXT *c);          /* a thread held by SuspendThread */
/* a held thread's pc stands right after a system call instruction: it waits in the kernel (or is just back from it) */
int plat_pc_after_syscall(uint64_t pc);

/* unwinding of a thread's host stack is only used by diagnoses (SSBU_RB_SIM_PROF=3, SSBU_RB_SRVDIAG): they stop at the first frame */
typedef struct RUNTIME_FUNCTION { DWORD BeginAddress; } RUNTIME_FUNCTION, *PRUNTIME_FUNCTION;
#define UNW_FLAG_NHANDLER 0
static inline RUNTIME_FUNCTION *RtlLookupFunctionEntry(uint64_t pc, DWORD64 *base, void *hist) { (void)pc; (void)hist; *base = 0; return NULL; }
static inline void *RtlVirtualUnwind(DWORD t, DWORD64 b, uint64_t pc, RUNTIME_FUNCTION *f, CONTEXT *c, void **hd, DWORD64 *est, void *p) { (void)t; (void)b; (void)pc; (void)f; (void)hd; (void)est; (void)p; c->Rip = 0; return NULL; }
#define RtlCaptureContext(c) (memset((c), 0, sizeof *(c)), (void)((c)->Rip = (uint64_t)(uintptr_t)__builtin_return_address(0)))

/* No list of threads or modules: thread and fiber stacks never lie inside the game's address windows (the whole windows are
 * reserved by the exe), and no module carries write marks, which is all the lists are asked for. */
#define TH32CS_SNAPTHREAD 4
#define TH32CS_SNAPMODULE 8
typedef struct THREADENTRY32 { DWORD dwSize, th32ThreadID, th32OwnerProcessID; } THREADENTRY32;
typedef struct MODULEENTRY32 { DWORD dwSize, modBaseSize; BYTE *modBaseAddr; HMODULE hModule; char szModule[256]; } MODULEENTRY32;
#define CreateToolhelp32Snapshot(what, pid) INVALID_HANDLE_VALUE
#define Thread32First(s, e) ((void)(e), FALSE)
#define Thread32Next(s, e) ((void)(e), FALSE)
#define Module32First(s, e) ((void)(e), FALSE)
#define Module32Next(s, e) ((void)(e), FALSE)
#define OpenThread(access, inherit, id) ((HANDLE)NULL)

#ifdef __APPLE__
#undef K32GetProcessMemoryInfo
BOOL K32GetProcessMemoryInfo(HANDLE p, void *out, DWORD cb);
#endif

#define GetSystemTimePreciseAsFileTime GetSystemTimeAsFileTime
#define __readgsqword(o) ((uint64_t)GetCurrentThreadId())  /* (memo.c: offset 0x48, the thread's id) */
#if defined(__x86_64__)
#include <x86intrin.h>
#else
static inline uint64_t __rdtsc(void) { uint64_t v; __asm__ __volatile__("isb; mrs %0, cntvct_el0" : "=r"(v)); return v; }
#endif

/* The learned-set save's page protection (rb_learned.c). The rights of a page belong to three parties: the game (the table of
 * plat_posix.c), the write watch (a page not written since the last question has no write right) and the learned set (a page
 * not written since the base has none either). One write opens the page for all of them, in one step, with every party told
 * first; host pages are 16 KB, so it opens four of the game's pages at once.
 *   plat_ro_region: [lo, hi) can be held read-only; open(page, pc) is called before a held host page gets its write right
 *     back (at the first write, or before the kernel writes into it), from any thread, maybe more than once at a time;
 *   plat_ro_begin / end: around a change of many pages: no page is being opened meanwhile (the caller must not write to one);
 *   plat_ro_set: the host pages of [lo, hi) held (1) or not (0). */
int plat_ro_region(void *lo, size_t n, void (*open)(uintptr_t page, uint64_t pc));
void plat_ro_begin(void);
void plat_ro_end(void);
void plat_ro_set(void *lo, size_t n, int held);
int plat_ro_held(const void *a);
void plat_ro_open(void *a, size_t n);                     /* the held pages of [a, a + n) opened as a write would */
#ifdef __APPLE__
#define PLAT_HOST_PAGE 16384u
#else
#define PLAT_HOST_PAGE 4096u
#endif
