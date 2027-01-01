/* The stage page of a Ranked set has a song of its own, "Tourney: Battle List", where the menus' went on.
 * It starts from its beginning when the page is first seen, each time the page comes, and fades out as the page closes. The
 * game's own player plays it (hle_set_select.c), so its music volume counts and it goes round as in Tourney; the game asks for
 * the menus' song itself wherever it goes next. The rule alone is here: tests/test_set_song.py */
#pragma once

enum { SONG_NOTHING, SONG_START, SONG_STOP };
enum { SONG_OFF, SONG_ON, SONG_OVER };
#define SONG_ID     0xd9ffff17d8a015fcull   /* ui_bgm_crs2_07_vs_table, as the game's own code writes it */
#define SONG_FADE   21                      /* frames */
#define SONG_GONE   10                      /* pictures without a frame of the page: its match was torn down */

/* once a frame while the page's scene is there. is: 0 as the scene is asked for; seen: the page is shown; closing: its scene was told to end */
static inline int song_frame(int *is, int seen, int closing) {
    if (*is == SONG_ON && closing) { *is = SONG_OVER; return SONG_STOP; }
    if (*is == SONG_OFF && seen && !closing) { *is = SONG_ON; return SONG_START; }
    return SONG_NOTHING;
}
/* The scene asks for the menus' song as it starts, before the page is seen: it would be heard for a second over the black picture,
 * then cut off by the page's own. So it is kept out from the moment the scene is asked for until it is gone. Another may stop what
 * plays as it goes: not while the page has its own. away: the pictures shown since the page's last frame */
static inline int song_keeps_menus_out(unsigned long long away) { return away <= SONG_GONE; }
static inline int song_keeps_playing(int is, unsigned long long away) { return is == SONG_ON && away <= SONG_GONE; }
