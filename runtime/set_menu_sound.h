/* The sounds of a Ranked set's menu (hle_set_vote.c). In a fight the game can't be asked
 * to play them: that would change its state in one of the two games alone. So they are read out of the player's own files, and mixed
 * into what the output device plays, after everything the game itself has done. */
#pragma once
#include <stdint.h>
enum { MENU_SOUND_OPEN, MENU_SOUND_MOVE, MENU_SOUND_PICK, MENU_SOUND_BACK, MENU_SOUND_NO, MENU_SOUND_THEIRS,
       END_SOUND_POINT, END_SOUND_LANDS, END_SOUND_TICK, END_SOUND_UP, END_SOUND_DOWN,   /* a set's end (gpu_set_end.h): the point comes up, and lands; the rating counts; it went up, or down */
       VERSUS_SOUND,       /* (gpu_set_versus.h) the stage page begins to turn into the versus screen: a whoosh */
       VERSUS_HIT,         /* and it stands: a hit */
       MENU_SOUNDS };   /* NO: a row that can't be picked; THEIRS: not the menu's, set_theirs_sound */
int set_mixed_sounds_on(void);          /* are they wanted: is there something to read */
int set_menu_sounds_read(const uint8_t *audio, uint64_t n, const uint8_t *bank, uint64_t bank_n);   /* (once) se_common.nus3audio and .nus3bank; how many of them are there */
void set_menu_sound(int which);         /* (any thread) nothing in a pass the rollback runs again */
enum { END_TICK_MS = 60 };              /* (the tick is 70 ms long: they run into each other while it counts fast) */
void set_end_sound(int which);          /* (any thread) one of END_SOUND_*, or VERSUS_* */
int set_theirs_sound(void);             /* the other player strikes or bans a stage (any thread); 0: off, or not there: the game is to play its own */
void set_menu_sound_mix(int16_t *out, unsigned frames, float volume);   /* (nnaudio.c, the output's thread; no lock, no allocation) onto 48 kHz stereo */
