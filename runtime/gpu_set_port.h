/* What the drawing of Ranked's sets (gpu_set.c, gpu_set_pictures.c) needs of the runtime around it, and no more: tests/set_page_test.c
 * has it all made up. Everything here is called only with sets on (ranked_sets.h). */
#pragma once
#include <windows.h>
#undef small   /* (rpcndr.h) */
#undef near
#undef far
#include "os_types.h"

#include "ranked_sets.h"
int os_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* (os_port.c) */
int arc_host_font(const char *name, char *path, size_t size);   /* (arc_host.c) where that console font's file is; 0: nowhere */
int game_fight_on(void);                           /* (the hooks) 1: a fight can be seen: both players' panels are up */
int gfx_present_again(void);                       /* (the renderer) the last picture once more, with what is drawn over it; 0: it can't */
double net_link_heard_ms(void);                    /* (net_relay.c) since the lobby answered last; -1: not connected to it */
const char *net_player_name(void);                 /* (net_set.c) this player's name as the lobby has it, "" before that */
