/* The one switch of Ranked's sets (ranked_sets.h) */
#define _CRT_SECURE_NO_WARNINGS
#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include "gfx_options.h"
#include "ranked_sets.h"

int ranked_sets_on(void) {
    static volatile LONG on = -1;
    if (on < 0) {
        const char *e = getenv("SSBU_RANKED_SETS");
        InterlockedExchange(&on, e && *e ? !strcmp(e, "1") || !_stricmp(e, "on") : gfx_ranked_sets());
    }
    return on;
}
