/* The bottom of the Ranked fighter select (hle_set_bottom.c). The game's thread. */
#pragma once
#include "os_port.h"

void set_bottom_frame(u64 view);            /* each frame of that select; view: its view, 0 not known */
u64 set_bottom_file(u64 file);              /* (hle_set_layout.c, as a layout is built) the file to build it from: ours, or 0 */
void set_bottom_built(u64 layout, u64 file);   /* and when it is; file: its own */
void set_bottom_over(void);                 /* a fighter select has ended, whichever: its memory may be gone from here on */
