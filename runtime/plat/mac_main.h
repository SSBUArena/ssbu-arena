/* macOS: windows, menus and events belong to the process's first thread. So main() (boot.c) runs on a thread of its own,
 * and the first thread waits here until display.c hands it the window loop, which it then runs for good. Without a window
 * (tools, self-tests) it only waits for main() to return. */
#ifndef PLAT_MAC_MAIN_H
#define PLAT_MAC_MAIN_H
#ifdef __APPLE__
#include <SDL3/SDL.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
extern unsigned int (*mac_window_loop)(void *);        /* boot.c: set by mac_main_window */
extern dispatch_semaphore_t mac_window_ask;
static inline void mac_main_window(unsigned int (*loop)(void *)) { mac_window_loop = loop; dispatch_semaphore_signal(mac_window_ask); }
/* one call on the first thread, waited for (its event loop serves it) */
static inline void mac_on_main(void (*fn)(void *), void *arg) { if (!SDL_RunOnMainThread(fn, arg, true)) fn(arg); }
#endif
#endif
