/* Which of the game's own menu sounds the stage page plays, told from what the set's steps say, so that the
 * other player's bans are heard as well as this one's. The rule alone: hle_set_select.c plays them, tests/test_set_sounds.py
 * the test. ranked_set.h and set_steps.h first. */
#pragma once

enum { SOUND_NONE, SOUND_BAN, SOUND_THEIRS, SOUND_BACK, SOUND_STAGE, SOUND_NO, SOUND_POINT, SOUND_LANDS, SOUND_THERE, SOUNDS };
/* (their names in the game's bank sound/bank/common/se_common) */
static const char *const SOUND_NAME[SOUNDS] = {
    [SOUND_BAN] = "se_system_plate_off_stageselect",   /* this player strikes or bans a stage */
    [SOUND_THEIRS] = "se_result_all_battle_icon",      /* the other one does (se_system_messege is played 13 dB lower: not heard over the music). Only when the thud of set_menu_sound.h can't be read */
    [SOUND_BACK] = "se_system_zoom2_in",               /* this player takes one back */
    [SOUND_STAGE] = "se_system_fixed_l",               /* the stage is picked, by whoever */
    [SOUND_NO] = "se_system_cancel",                   /* a press that is not taken (se_system_beep is lost in the music) */
    [SOUND_POINT] = "se_system_allbattle_countup",     /* the point for the game before comes up: Smashdown's, where a win counts too */
    [SOUND_LANDS] = "se_system_allbattle_reach",       /* and lands on the winner's side */
    [SOUND_THERE] = "se_system_allbattle_reach",       /* (set_first.h) game 1, whose page has no point: the other player is there after all, and so is their fighter */
};
typedef struct {
    unsigned id;                /* of the set; 0: nothing seen yet */
    int game, step;
    unsigned out;               /* the stages heard to go */
    int stage;                  /* 1: the pick was heard */
} SetSounds;                    /* all 0: a page begins */

/* Once a frame: is what set_board_point_heard says new? (one missed is not made up for) */
static inline int set_point_sound(int *heard, int is) {
    int fresh = is > *heard;
    *heard = is;
    return !fresh ? SOUND_NONE : is == 1 ? SOUND_POINT : SOUND_LANDS;
}
/* Once a frame. A stage that goes is heard once, when it is marked, not again when the step ends; what had gone when the page
 * came up is not heard */
static inline int set_sound(SetSounds *h, const SetSteps *s) {
    if (!s->id) return SOUND_NONE;
    int marking = rs_marking(s->phase), banning = marking && s->phase != RS_PICK;
    unsigned out = s->yours | s->theirs | (banning ? s->marks : 0);
    if (h->id != s->id || h->game != s->game) {
        *h = (SetSounds){s->id, s->game, s->step, out, s->stage >= 0};
        return SOUND_NONE;
    }
    unsigned fresh = out & ~h->out;
    int back = 0;
    if (h->step == s->step && banning && !s->confirmed) {   /* (only here can one come back: as the step ends its marks may be gone for a moment) */
        back = (h->out & ~out) != 0;
        h->out = out;
    } else h->out |= out;
    h->step = s->step;
    if (!h->stage && (s->stage >= 0 || (s->phase == RS_PICK && s->marks))) { h->stage = 1; return SOUND_STAGE; }
    if (fresh) return fresh & s->yours || (s->my_turn && fresh & s->marks) ? SOUND_BAN : SOUND_THEIRS;
    return back && s->my_turn ? SOUND_BACK : SOUND_NONE;
}
