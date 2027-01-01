/* The leaderboard over Ranked's fighter select (hle_ranked_board.c) */
#pragma once
#include "os_types.h"
void ranked_board_frame(int state);   /* (hle_set_guide.c, the game's thread, after the tutorial's) each frame of that select; state: its view's, -1 not known */
int ranked_board_pad(unsigned id, unsigned long long *buttons, int *lx, int *ly);   /* (os_port.c os_pads, after the tutorial's) 1: this pad is its own, and the game gets nothing of it */
