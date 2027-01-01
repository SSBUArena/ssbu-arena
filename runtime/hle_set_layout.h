/* The stage select's places while a Ranked set's steps are up (hle_set_layout.c): the stage's picture above, the six
 * stages' tiles below, five and one, no back button. Off (offline, and every other mode): the game's own layout, untouched. */
#pragma once
#include "os_port.h"
#include "ranked_set.h"

void set_layout_on(int on);          /* 1: before the scene is asked for; 0: when it is over. The game's thread */
void set_layout_room(int quiet);     /* 1: the waiting stage's plates, status and clock are taken out of its layout (hle_set_room.c) */
u64 set_layout_pane(u64 layout, const char *const *names, int n);   /* the pane names[n - 1] of a live layout, through the parts before it; 0: not there */
void set_layout_frame(Cpu *c);       /* once a frame, after the scene's own update, on its thread; nothing while off */
int set_layout_shown(void);          /* 1: the screen is up in this layout: say its texts here */
void set_layout_turn(const char *utf8);   /* the tab at the right */
void set_layout_tile_say(int tile, const char *note, const char *name);   /* note: at its top, "" none; name: at its bottom */
enum { SET_LAYOUT_TILES = RS_STAGES };
int set_layout_tile(int i, float *x, float *y, float *w, float *h);   /* a tile's middle and size: 1920 x 1080 about the middle, y up */
enum { SET_TILE_AS_IT_IS, SET_TILE_OPEN, SET_TILE_MARKED, SET_TILE_CLOSED };
void set_layout_tile_dark(int tile, int how);   /* how dark its picture is: marked in this step, less than struck or closed */
