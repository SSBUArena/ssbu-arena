/* The end of a Ranked set, a part of gpu_set.c: after the set's last game the results are left out (hle_set_skip.c), and the stage page
 * comes back in their place. The last point lands, the band says who won and the rating counts (SetBoard.over), and then the fighter
 * select is there. Meanwhile the game leaves the room under the picture held since "GAME!" (set_between_*), which nothing else ends.
 *
 * It begins on the game's thread, which knows the fighters, and runs on the thread that presents: the game's own may be loading. */
enum { ENDING_DRAWN_MS = 8000,       /* the page is not there by then: it won't come, and the band or the plate says it later */
       ENDING_MAX_MS = 30000,        /* should the fighter select never come */
       ENDING_SETTLES_MS = 500,      /* the fighter select has its title: it comes up under the page for so long */
       ENDING_LIGHT_MS = 300 };      /* and then out of black */
/* ending_on, ending_select (gpu_set.c): the fighter select (or a menu) is under it */

static struct { SetBoard board; u32 id; int theirs; char won[96]; } ending_new;   /* written before ending_on, read after it */

static int set_ending_words(char *game, char *set, size_t n, const NetSet *s, const char *you, const char *they) {   /* the line before the band, and with it; 0: a set's end that has no page */
    int won = s->why == RS_WHY_WON || s->why == RS_WHY_THEY_LEFT;
    if (s->why == RS_WHY_WON || s->why == RS_WHY_LOST) {
        snprintf(game, n, "%s won Game %d!", won ? you : they, s->wins + s->losses);
        snprintf(set, n, "%s won the set %d-%d!", won ? you : they, won ? s->wins : s->losses, won ? s->losses : s->wins);
    } else if (s->why == RS_WHY_THEY_LEFT || (s->why == RS_WHY_YOU_LEFT && s->how_left != RS_HOW_DROPPED)) {
        char left[64];
        set_left_text(left, sizeof left, s);
        snprintf(set, n, "%s%s", left, s->how_left == RS_HOW_FORFEITED ? " the set" : "");
        snprintf(game, n, "%s", set);
    } else return 0;
    return 1;
}
int set_ending_due(void) {   /* (the game's thread) 1: the lobby has said the end, and it has a page; 0: it hasn't yet; -1: no page */
    NetSet s;
    char a[96], b[96];
    if (!set_banner_on() || !set_page_slices() || set_board_state() < 0) return -1;
    if (!set_closed() || !net_set_get(&s)) return 0;
    if (s.mmr > SET_BANNER_MOST || s.mmr_was > SET_BANNER_MOST || tell_lost == s.id) return -1;
    return set_ending_words(a, b, sizeof a, &s, "", "") ? 1 : -1;
}
int set_ending_begin(const SetBoard *who) {   /* (the game's thread) who: the names, the fighters and the ratings; 0: not begun */
    NetSet s;
    if (ending_on || !net_set_get(&s) || !s.id) return 0;
    SetBoard *b = &ending_new.board;
    int won = s.why == RS_WHY_WON || s.why == RS_WHY_THEY_LEFT;
    *b = *who;
    if (!set_ending_words(b->say, ending_new.won, sizeof b->say, &s, b->name[0], b->name[1])) return 0;
    b->key = 0; memset(b->does, 0, sizeof b->does);
    b->look = 3; b->one = 1; b->secs = -1; b->hand = -1; b->stage = -1;
    b->wins[0] = s.wins; b->wins[1] = s.losses;
    b->game = s.wins + s.losses > 0 ? s.wins + s.losses : 1;
    b->over = won ? 1 : 2; b->turn = b->over;
    b->point = s.why == RS_WHY_WON ? 1 : s.why == RS_WHY_LOST ? 2 : 0;
    b->end_was = (unsigned)s.mmr_was; b->end_now = (unsigned)s.mmr;
    b->rating[0] = (int)s.mmr_was;
    ending_new.id = s.id;
    ending_new.theirs = s.theirs_new > SET_BANNER_MOST ? 0 : (int)s.theirs_new;
    InterlockedExchange(&ending_select, 0);
    InterlockedExchange64(&ending_lights, 0);
    InterlockedExchange(&way_out_on, 0);
    InterlockedExchange(&between_won, won);
    InterlockedExchange(&between_score, s.wins | s.losses << 4 | b->game << 8);
    InterlockedExchange64(&between_next, 0);
    InterlockedExchange(&between_read, 1);
    InterlockedExchange(&ending_on, 1);
    InterlockedExchange64(&between_at, (LONG64)between_now());
    os_log("[set] the end: the last picture is held, the stage page comes: %s, rating %u to %u\n", ending_new.won, b->end_was, b->end_now);
    return 1;
}
int set_ending(void) { return ending_on != 0; }
/* What is heard of the count: a tick as the number moves, and how it ended. ms: the band's own; once a frame */
static void ending_count_sounds(unsigned was, unsigned now, int ms) {
    static int last = -1;
    static unsigned moved;
    static int tick;
    if (ms < last || last < 0) { moved = 0; tick = -END_TICK_MS; }
    if (was != now && ms >= 0) {
        unsigned is = set_banner_moved(was, now, ms), all = now > was ? now - was : was - now;
        if (is == all && moved != all) set_end_sound(now > was ? END_SOUND_UP : END_SOUND_DOWN);
        else if (is != moved && is != all && ms - tick >= END_TICK_MS) { set_end_sound(END_SOUND_TICK); tick = ms; }
        if (is != all || moved != all) moved = is;
    }
    last = ms;
}
static void ending_over(const char *why) {
    set_board_end(1);
    set_board_band(-1);
    InterlockedExchange(&banner_seen, 0);
    InterlockedExchange64(&ending_lights, (LONG64)between_now());
    InterlockedExchange(&ending_on, 0);
    set_between_end(why);
}
static void ending_follow(void) {   /* (the thread that presents) every frame */
    static int was_on, band, heard, seen, leaves;   /* band: 1 it is there */
    static ULONGLONG band_from, select_at, leaves_at;
    static SetBoard b;
    static const SetMark none[SET_MARKS];
    if (!ending_on) { if (was_on) { set_board_band(-1); set_board_end(1); } was_on = 0; return; }
    ULONGLONG now = between_now();
    LONG64 from = between_at;
    if (!was_on) {
        was_on = 1; band = heard = seen = leaves = 0; band_from = select_at = 0;
        b = ending_new.board;
        set_notice.on = 0;   /* (the page says it) */
        InterlockedExchange(&banner_a, 0); InterlockedExchange(&banner_seen, 0);
    }
    if (!from) { ending_over("the picture is not held any more"); return; }
    int held = (int)(now - (ULONGLONG)from);
    if (ending_select && !select_at) select_at = now;
    if (held > ENDING_MAX_MS) { os_log("[set] the end: NO fighter select after %d ms\n", held); ending_over("no fighter select came"); return; }
    if (leaves) {
        if (now - leaves_at > 1500 || !set_board_up()) ending_over("the fighter select is shown");
        return;
    }
    if (!set_between_black()) {
        set_board_ready(&b);
        if (set_board_there()) set_between_next();
        else if (set_board_state() < 0 || held > ENDING_DRAWN_MS) {   /* (black until the fighter select is there; then the plate) */
            if (set_board_state() >= 0 && !select_at && held < ENDING_MAX_MS) return;
            if (!select_at) return;
            os_log("[set] the end: the page did NOT come\n");
            NetSet s;
            if (net_set_get(&s) && s.id == ending_new.id) { set_end_say(&s); set_end_shown(&s); }
            ending_over("the page did not come");
        }
        return;
    }
    int due = set_board_band_due(), ms = -1;
    if (due >= 0 && !band) {
        band = 1; band_from = now;
        memcpy(b.say, ending_new.won, sizeof b.say);
        os_log("[set] the end: the band is up %d ms after the last picture\n", held);
    }
    if (band) {
        ms = (int)(now - band_from);
        if (ms >= SET_BANNER_IN_MS && InterlockedExchange(&banner_a, 0)) {
            int to = set_banner_press(ms);
            if (to != ms) { band_from = now - (ULONGLONG)to; ms = to; os_log("[set] the end: A: %s\n", to == SET_BANNER_DONE_MS ? "the count is done" : "on to the fighter select"); }
        }
        if (ms >= SET_BANNER_DONE_MS && !b.key) {   /* (both halves have the new ratings; the band counts this player's) */
            b.rating[0] = (int)b.end_now;
            if (ending_new.theirs) b.rating[1] = ending_new.theirs;
            b.key = 2; snprintf(b.does, sizeof b.does, "Continue");
        }
        if (ms >= SET_SEEN_MS && !seen) { seen = 1; net_set_seen(ending_new.id); InterlockedExchange(&set_mmr_said, (LONG)(b.end_now + 1)); }
        InterlockedExchange(&banner_seen, ms < SET_BANNER_GOES_MS);
        ending_count_sounds(b.end_was, b.end_now, ms);
        if (ms >= SET_BANNER_GOES_MS) {   /* (it stays until there is something to go to) */
            ms = SET_BANNER_GOES_MS - 1;
            if (select_at && now - select_at >= ENDING_SETTLES_MS) { leaves = 1; leaves_at = now; }
        }
    }
    int point = set_board_point_heard();
    if (point > heard) { heard = point; set_end_sound(point == 1 ? END_SOUND_POINT : END_SOUND_LANDS); }
    set_board_enter(set_page_enter());
    set_board_show(&b, none);
    set_board_band(ms);
    if (leaves) set_board_end(0);
}
/* What comes after it, out of black (over everything) */
static void ending_light(float w, float h) {
    LONG64 at = ending_lights;
    if (!at) return;
    int ms = (int)(between_now() - (ULONGLONG)at);
    if (ms >= ENDING_LIGHT_MS) { InterlockedExchange64(&ending_lights, 0); return; }
    ovl_rect(0, 0, w, h, OVL_RGBA(0, 0, 0, (unsigned)(255 * (1 - (float)ms / ENDING_LIGHT_MS))));
}
