/* runtime/upper_halves.h - Windows: the C library's copies and fills without 32-byte registers (included once, by boot.c; the game
 * library has no C library of its own, and nothing in it is compiled with 32-byte registers).
 *
 * In a rollback match a page of the game's memory that nobody wrote since the base is read-only (r1_ring.c, the lazy base); the first
 * write to it faults, lb_veh takes the page and the write goes again. On a Ryzen 5 3600 with Windows 11 the registers Windows then
 * gives back can lack the upper halves of ymm0-15 (shown in OpenSmash on 25/12/2026: a memmove went on with zeros, a list of the
 * stage's shapes got empty entries, and the game crashed). Nothing in the handler can bring them back, so no copy that writes the
 * game's memory may keep data there: the C library picks its memcpy, memmove and memset by this variable (2: SSE4.2, 3: AVX).
 * SSBU_UPPER_HALVES=1: as before. */
#if defined(_WIN32) && defined(_M_X64)
extern int __isa_available;
static int __cdecl upper_halves_start(void) {          /* (a C start function: after the C library has looked at the processor, before main) */
    char v[8];
    unsigned long n = GetEnvironmentVariableA("SSBU_UPPER_HALVES", v, sizeof v);
    if (!(n && n < sizeof v && v[0] != '0') && __isa_available > 2) __isa_available = 2;
    return 0;
}
#pragma section(".CRT$XIU", long, read)
__declspec(allocate(".CRT$XIU")) __attribute__((used)) static int (__cdecl *const upper_halves_entry)(void) = upper_halves_start;
#endif
