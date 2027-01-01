/* Whose connection is out, while a Ranked set's fight waits for the other player's pads (gpu_set.c): the lobby
 * answers this game's PING four times a second then, so a lobby that is silent too is this player's own connection (or the lobby
 * itself, which is the same to them). An answering lobby says nothing of why the other game is silent. */
#pragma once
#include <stdint.h>

enum { LINK_THERE, LINK_LOST, LINK_LONG };   /* LINK_LONG: too long for the set to be saved, as far as this game can know */
enum { LINK_SILENT_MS = 1000,   /* four answers missing; the plate itself comes after 1 s of waiting */
       LINK_SAVED_MS = 3000,    /* the lobby's --gone-after 3, which it doesn't tell the games */
       LINK_BACK_MS = 1000 };   /* heard again: the word stays while the other game's pads come, no other for a moment */
typedef struct { int is; uint64_t back; } LinkWatch;

/* Every frame. heard_ms: since the lobby answered last, -1 not connected to it; now: ms */
static inline int link_watch(LinkWatch *w, double heard_ms, uint64_t now) {
    if (heard_ms < 0 || heard_ms >= LINK_SAVED_MS) { w->is = LINK_LONG; w->back = 0; }
    else if (heard_ms >= LINK_SILENT_MS) { if (!w->is) w->is = LINK_LOST; w->back = 0; }
    else if (w->is) {
        if (!w->back) w->back = now;
        if (now - w->back >= LINK_BACK_MS) { w->is = LINK_THERE; w->back = 0; }
    }
    return w->is;
}
