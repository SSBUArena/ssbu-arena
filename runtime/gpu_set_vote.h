/* The vote to cancel a Ranked set, a part of gpu_set_pictures.c: the game's own message window with No and Yes
 * over the stage page's second look, and its "waiting for an opponent" plate over a fight and every other screen. */

enum { OWN_FRAME_W = 675, OWN_FRAME_H = 166 };   /* its cursor (measured in the game) */
#define OWN_SHADOW 0.27f            /* half in the game, which adds light; here it is laid over shown colours */
/* Pane `name` cut to the box of pane `box` (the layouts' own cutting panes hold no picture) */
static void vote_cut(const GuiCanvas *c, GuiLay *l, const char *name, const char *box, GuiAt at) {
    static u16 full[4] = {65535, 65535, 65535, 65535};
    static const GuiTex FULL = {1, 1, full};
    GuiPane *p = gui_pane(l, name), *b = gui_pane(l, box);
    p->shown = 1;
    gui_mask.t = &FULL; gui_mask.in = gui_back(gui_where(l, box, at)); gui_mask.w = b->w; gui_mask.h = b->h;
    gui_draw(c, l, name, gui_where(l, p->parent >= 0 ? l->pane[p->parent].name : box, at), 1);
}
/* The message window: its lines and its two buttons (sel: the one the cursor is on), about its middle. own: its buttons as wide as the
 * pause menu's own window has them */
static struct { u16 *px; int w, h, one; GuiAt at; } window_kept;   /* (the page's thread) that window with nothing on it: it takes a fifth of a second to draw, what is on it a few milliseconds */
static void window_forget(void) { free(window_kept.px); memset(&window_kept, 0, sizeof window_kept); }
static int message_window(const GuiCanvas *c, GuiAt at, const char *line, const char *low, const char *const *word, int sel, int own) {   /* line NULL: only make it ready; word[1] NULL: one button */
    GuiLay *l = board_lay(LAY_POPUP);
    size_t all = (size_t)c->w * (size_t)c->h * 8;
    int one = word && !word[1], kept = own && window_kept.px && window_kept.one == one && window_kept.w == c->w && window_kept.h == c->h && !memcmp(&window_kept.at, &at, sizeof at);
    if (!l) return 0;
    gui_pose(l, "popup_in", 200);
    gui_pose(l, one ? "popup_btn_num_01" : "popup_btn_num_02", 0);
    gui_pose(l, "popup_normal_view_01", 0);
    gui_pose(l, "popup_image_color_default", 0);
    gui_pane(l, "set_bg_00")->shown = 0;   /* (what is behind goes dark by itself) */
    gui_pane(l, "cricle_sc")->shown = 0;
    if (own) gui_pane(l, "sdw_m")->alpha = OWN_SHADOW;
    if (kept) memcpy(c->px, window_kept.px, all);
    else {
        gui_draw(c, l, "anim_POP_00", at, 1);
        vote_cut(c, l, "cricle_sc", "mask_m", at);
    }
    if (own && !kept) {
        window_forget();
        window_kept.px = malloc(all);
        if (window_kept.px) { memcpy(window_kept.px, c->px, all); window_kept.w = c->w; window_kept.h = c->h; window_kept.at = at; window_kept.one = one; }
    }
    if (!line) return 1;
    GuiAt text = gui_where(l, "set_txt_01", at), row = gui_where(l, "nul_btn_sc_pos", at);
    gui_text(c, text, 0, 34, 44.8f, 1260, TEXT_MIDDLE, 0x141414, 1, line);
    gui_text(c, text, 0, -34, 44.8f, 1260, TEXT_MIDDLE, 0x141414, 1, low);
    for (int i = 0; i < 2 - one; i++) {
        GuiLay *b = board_lay(LAY_POPUP_BUTTON);
        if (!b) return 0;
        gui_pose(b, own ? "popup_btn0_00_size_01" : "popup_btn0_00_size_00", 0);
        gui_pose(b, i == sel ? "popup_btn0_00_BlinkOn" : "popup_btn0_00_BlinkOff", 0);
        GuiAt to = gui_in(row, one ? 0 : i ? 350.0f : -350.0f, -316, 0, 1, 1);
        gui_draw(c, b, NULL, own && i == sel ? gui_in(to, 0, 0, 0, 1.03f, 1.03f) : to, 1);
        gui_text(c, to, 0, 0, own ? 53 : 57.6f, 600, TEXT_MIDDLE | TEXT_ULTRA | (i == sel ? TEXT_EDGE : 0), i == sel ? 0xFFFFFF : 0xF0F0F0, 1, word[i]);
        if (i != sel) continue;
        GuiLay *f = board_lay(LAY_POPUP_FRAME);
        if (!f) return 0;
        gui_pose(f, "com_csr_lct0_01_width_18px", 0);
        for (int j = 0; j < f->panes; j++) {
            if (f->pane[j].kind != 'w') continue;
            f->pane[j].w = own ? OWN_FRAME_W : 702; f->pane[j].h = own ? OWN_FRAME_H : 158;
            if (strstr(f->pane[j].name, "_hl_")) f->pane[j].shown = 0;
        }
        gui_draw(c, f, NULL, to, 1);
    }
    return 1;
}

static int vote_window(const GuiCanvas *c, GuiAt at, const char *line, const char *low, const char *const *word, int sel) { return message_window(c, at, line, low, word, sel, 0); }

/* The plate, in a picture of VOTE_W x VOTE_H at the right edge of the screen; the bar is the time left to answer */
enum { VOTE_W = 640, VOTE_H = 96, VOTE_X = 1920 - VOTE_W, VOTE_Y = 102, VOTE_DOWN = 112 };   /* VOTE_DOWN: under the fight's clock, not over it */
static int vote_plate(const GuiCanvas *c, const SetPlate *n, float k) {
    static const char *const STATE[] = {"waiting", "ready", "pause", "cancel"}, *const TITLE[] = {[1] = "txt_title_00", "txt_title_02", "txt_title_04"};
    int is = n->vote == SET_VOTE_NO ? 3 : n->vote == SET_VOTE_DONE ? 1 : 0;
    GuiLay *l = board_lay(LAY_WAIT);
    if (!l) return 0;
    gui_pose(l, "match_waiting_in", 200);
    gui_pose(l, "match_waiting_bg_in", 200);
    gui_pose(l, "match_waiting_plt_on", 200);
    gui_pose(l, "match_waiting_type_02", 0);
    gui_mat(l, "bg_simple")->flags |= GUI_HELD;   /* (its rounded end is at its left) */
    GuiAt at = {k, 0, 0, -k, (960 - VOTE_X) * k, (540 + VOTE_DOWN - VOTE_Y) * k};
    gui_draw(c, l, NULL, at, 1);
    GuiAt info = gui_where(l, "set_parts_waiting_info", at), key = gui_where(l, "set_parts_key_00", at);
    GuiLay *w = board_lay(LAY_WAIT_INFO);
    if (!w) return 0;
    for (int i = 0; i < 4; i++) { GuiPane *p = gui_pane(w, STATE[i]); p->shown = i == is; p->alpha = 1; }
    GuiPane *icon = gui_pane(w, "set_rep_icn_1");
    const GuiTex *who = is == 3 ? NULL : vote_icon(n->number, n->colour);
    gui_pane(w, "set_rep_icn_2")->shown = 0;
    gui_pane(w, "gauge_bg")->shown = is != 3;
    icon->shown = who != NULL;
    if (who && icon->mat >= 0 && icon->mat < w->mats) { w->mat[icon->mat].texes = 1; w->mat[icon->mat].tex[0] = who; }
    const char *bar = is ? "gauge_ready" : "set_gauge_waiting", *box = is ? "mask_gauge_ready_00" : "mask_gauge_waiting_00";
    if (!is) gui_pane(w, bar)->t[0] -= 102 * (1 - (float)n->share / 100);
    gui_pane(w, bar)->shown = gui_pane(w, "gauge_hl_ready")->shown = 0;
    gui_draw(c, w, NULL, info, 1);
    if (is != 3) vote_cut(c, w, bar, box, info);
    const char *title = TITLE[is == 3 ? 3 : is + 1];
    const float *ink = gui_mat(w, title)->white;
    unsigned colour = 0;
    for (int j = 0; j < 3; j++) colour |= (unsigned)gui_shown[(int)((ink[j] < 0 ? 0 : ink[j] > 1 ? 1 : ink[j]) * 4095)] << 8 * j;
    if (is == 3) colour = 0xFFFFFF;   /* (the game's own is a grey too dark to read in a glance) */
    gui_text(c, gui_where(w, title, info), 0, 0, 32, n->hold ? 228 : 400, TEXT_LEFT, colour, 1, n->label[0]);
    if (!n->hold) return 1;
    GuiLay *h = board_lay(LAY_WAIT_KEY);
    if (!h) return 0;
    gui_pose(h, "match_waiting_btn_keyhelp_00_all_on", 200);
    gui_pose(h, "match_waiting_btn_keyhelp_00_BlinkOff", 200);
    gui_draw(c, h, NULL, key, 1);
    gui_key(c, gui_where(h, "set_txt_icon", key), 0, 0, 29, 1, 0xE0EF);
    ink = gui_mat(h, "set_txt_help")->white;
    for (int j = colour = 0; j < 3; j++) colour |= (unsigned)gui_shown[(int)((ink[j] < 0 ? 0 : ink[j] > 1 ? 1 : ink[j]) * 4095)] << 8 * j;
    gui_text(c, gui_where(h, "set_txt_help", key), 0, 0, 24, 90, TEXT_LEFT, colour, 1, n->hold == 2 ? "Menu" : "Hold");
    return 1;
}
