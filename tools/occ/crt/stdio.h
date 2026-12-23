/* The few declarations occ_opt.c needs of <stdio.h>, <stdlib.h>, <string.h> and <setjmp.h>, so that it compiles on a PC that has
 * LLVM alone (no MSVC, no Windows SDK), as the game libraries do (runtime/nocrt). The functions are ucrtbase.dll's and ntdll.dll's
 * (ucrtbase.def, ntdll.def), part of Windows 10 and 11. */
#ifndef OCC_CRT_H
#define OCC_CRT_H
#include <stddef.h>
#include <stdarg.h>
typedef struct occ_file FILE;
FILE *__cdecl fopen(const char *name, const char *mode);
int __cdecl fclose(FILE *f);
#define _IOFBF 0
int __cdecl setvbuf(FILE *f, char *b, int mode, size_t n);
int __cdecl atoi(const char *s);
int __cdecl ferror(FILE *f);
size_t __cdecl fwrite(const void *p, size_t size, size_t n, FILE *f);
int __cdecl __stdio_common_vsprintf(unsigned __int64 options, char *s, size_t n, const char *format, void *locale, va_list a);
static inline int snprintf(char *s, size_t n, const char *format, ...) {
    va_list a; va_start(a, format); int r = __stdio_common_vsprintf(2, s, n, format, 0, a); va_end(a); return r;   /* 2: as the standard's */
}
__declspec(noreturn) void __cdecl abort(void);
void *__cdecl malloc(size_t n);
void *__cdecl calloc(size_t n, size_t size);
void *__cdecl realloc(void *p, size_t n);
void __cdecl free(void *p);
void *__cdecl memcpy(void *d, const void *s, size_t n);
void *__cdecl memmove(void *d, const void *s, size_t n);
void *__cdecl memset(void *d, int v, size_t n);
int __cdecl memcmp(const void *a, const void *b, size_t n);
size_t __cdecl strlen(const char *s);
int __cdecl strcmp(const char *a, const char *b);
typedef struct __declspec(align(16)) { unsigned __int64 part[2]; } occ_jmp;
typedef occ_jmp jmp_buf[16];
int __cdecl _setjmp(jmp_buf b);
#define setjmp _setjmp
__declspec(noreturn) void __cdecl longjmp(jmp_buf b, int v);
#endif
