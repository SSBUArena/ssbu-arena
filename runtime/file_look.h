/* file_look.h: looks at a file that may have changed are made on a small thread of their own, never on a thread the game or the match waits
 * for. (29/12) GetFileAttributesEx takes microseconds until another program keeps the disk busy, then up to seconds: the once-a-second look at
 * controllers.ini stood in the game's thread, and the fight stood still for 0.2 to 1.9 s, for both players online.
 * SSBU_FILE_LOOK=<mask>, default 3: 1 = controllers.ini, 2 = the online pass; 0: as before, on those threads. SSBU_TEST_SLOW_FILES=<ms> (TEST ONLY): every such look takes that long. */
#pragma once
static int file_look_on(int what) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_FILE_LOOK"); on = e && *e ? atoi(e) : 3; } return on & what; }
static void file_look_slow(void) { static int ms = -1; if (ms < 0) { const char *e = getenv("SSBU_TEST_SLOW_FILES"); ms = e ? atoi(e) : 0; } if (ms > 0) Sleep((DWORD)ms); }
