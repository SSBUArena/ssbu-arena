/* Host runtime interface for the fully lifted game. */
#ifndef RECOMP_HOSTRT_H
#define RECOMP_HOSTRT_H

#include <stdio.h>
#include <stdarg.h>
#include "runtime.h"

#define GUEST_BASE 0x7100000000ULL
#define IMPORT_BASE 0x7300000000ULL      /* placeholder addresses for symbols of other modules */
#define IMPORT_SLOT 256ULL

typedef void (*ImportFn)(Ctx *c);
typedef struct { const char *name; ImportFn fn; } ImportDef;

#define HOSTFN_BASE 0x7400000000ULL      /* placeholder addresses for host functions handed out at run time */

uint64_t hostfn_address(const char *name, ImportFn fn);
uint64_t main_export(const char *name);   /* guest address of a symbol main defines (malloc ...), 0 if none */
uint64_t hostfn_closure(const char *name, void (*fn)(Ctx *, void *), void *user);   /* a new guest-callable address that calls fn(c, user) */
ImportFn extra_import_lookup(const char *name);     /* handler registered for a name main does not import (plugins), or NULL */
int hostentry_hook(uint64_t addr, void (*fn)(Ctx *, void *), void *user, uint64_t *orig);   /* hook an import placeholder / host function */
void hostfn_placeholders_readable(void);  /* skyline.c, with plugins: HOSTFN_BASE.. readable (zeros) */
const char *hostfn_current_name(void);
unsigned long long hostfn_current_calls(void);
void print_hostfn_summary(FILE *out);
void report_and_exit(int code);
void log_drain(void);                    /* boot.c: the game log up to here is in its file; before a TerminateProcess of our own */
void runtime_init(const char *elf, const char *trace_path);
void *import_data(const char *name);
/* Make an imported data symbol resolve to host memory (call before runtime_init). */
void import_set_address(const char *name, void *addr);
#include "game_data.h"                  /* SdkData; the tables below live in the game DLL (gamedll.c binds them) */
extern GameData game_data;
#define sdk_data (game_data.sdk_data_tab)
#define sdk_data_count (game_data.sdk_data_n)
void register_imports(const ImportDef *defs, int count);
ImportFn import_lookup(const char *name);    /* registered handler of an imported function, or NULL */
void call_guest(Ctx *c, uint64_t addr);
uint64_t guest_function_of(uint64_t host_rip);
void print_import_summary(FILE *out);
void trace_printf(const char *fmt, ...);
/* nncxxrt.c (P3): regions of game-managed memory, and changes to guest memory, for the per-thread record of readable memory. */
void cxxrt_guest_region(uint64_t base, uint64_t size);
/* memory the game writes, put where its write marks reach (r1_table.h); type, prot: as VirtualAlloc */
#define R1_PUT_SMALL 0                                  /* a thread's stack, a thread block */
#define R1_PUT_GAME 1                                   /* the game's own address region (62 GB) */
#define R1_PUT_HEAP 2                                   /* the malloc arena */
void *r1_low_alloc(int what, size_t n, unsigned long type, unsigned long prot);
int cxxrt_guest_region_at(int i, uint64_t *base, uint64_t *size);     /* region i the game reserved (0 = no more) */
// PR #2 (jfb112697): shared prototype so a caller left with the old (void) form fails to build; size 0 = release of the region at base
void cxxrt_mem_changed(uint64_t base, uint64_t size);

/* Game builds (hostrt.c, docs/VERSIONS.md): 13.0.2, 13.0.4, 13.0.5. 13.0.4 is the reference: every game address written in the runtime is a
 * 13.0.4 address, and GA() gives the address of the same thing in the build that runs (identity on 13.0.4). The layout
 * of main (segments, relocation and symbol tables, init array) is read from main.elf at load, not written down. */
enum { GAME_13_0_4, GAME_13_0_5, GAME_13_0_2 };      /* (the numbers go into the rollback handshake and replays: never renumber) */
extern int g_game_build;
const char *game_build_label(int b);           /* the name of build b: "13.0.2", "13.0.4", "13.0.5" */
int game_xver(void);                          /* (cross-version) 1 = online play with the other builds of the family (SSBU_XVER, default on) */
int game_xver_with(int other);                /* 1 = a game of build other can play an online match with this one */
const char *game_build_name(void);                  /* "13.0.2", "13.0.4", "13.0.5" ("?" before main.elf is read) */
extern volatile long g_host_exiting;          /* the player asked to exit or restart: faults are not reported (hostrt.c crash_filter) */
typedef struct {
    uint64_t text_size, ro_start, data_start, file_image;         /* offsets from GUEST_BASE; file_image = bytes stored in the ELF */
    uint64_t rela, relasz, jmprel, pltrelsz, symtab, strtab, init_array, init_arraysz;   /* from the dynamic section */
} MainLayout;
extern MainLayout g_main;
uint64_t ga(uint64_t addr_13_0_4);
#define GA(a) ga(a)
int ga_code_check(uint64_t addr);             /* ga_code_check(GA(a)): 1 = the code there has a's 13.0.4 fingerprint, 0 = not, -1 = none */
void rt_memtag(const char *owner, const void *p, unsigned long long n);      /* (round 19) SSBU_MEMTAG=1: "memtag:" log line of a big block (hostrt.c) */
void fp_look(const char *where);              /* (hostrt.c) this thread's floating point mode, put back when it is not the usual one (fp_mode.h) */
void fp_odd_text(char *out, size_t cap);      /* how often another one was met, in words */

#endif
