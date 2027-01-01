/* The stage strikes of a Ranked best-of-3 set (gpu_set.c; ranked_set.h, net.h NetSet): the screen, drawn as the settings
 * menu is, by whose hooks it gets its keys and its place in the picture (gpu_menu.c). It is shown in a hold of the game's
 * thread (set_screen_hold: hle_rb_core.c, at the match's set-up). */
#pragma once
#include "set_vote.h"

enum { SET_NAV_UP = 1, SET_NAV_DOWN = 2, SET_NAV_LEFT = 4, SET_NAV_RIGHT = 8, SET_NAV_A = 16, SET_NAV_B = 32, SET_NAV_PLUS = 64,
       SET_NAV_L = 128, SET_NAV_R = 256 };
int set_screen_up(void);                    /* it is shown, and has the pads and the keys */
void set_screen_frame(unsigned nav);        /* every present: the buttons held now (SET_NAV_*), and the set's messages */
void set_screen_pad(unsigned long long buttons, int lx, int ly);   /* (any thread, at each poll of the player's pad) the buttons held, in the game's own order, and the left stick, -32768..32767 */
void set_screen_press(unsigned nav);        /* a key of the window's: pressed once */
void set_screen_draw(float w, float h);
int set_line_shown(void);                   /* a small plate at the top, only when something matters: who left, who is waited for, a search to start, the set's end */
void set_line_draw(float w, float h);
void set_menu_up(void);                     /* the main menu is up (its help line is where the fighter select's title is): until the next set_search_on or fight */
void set_search_on(int on);                 /* (the game's thread) this game's search: 1 the waiting stage is set up; 0 the fighter select or the Online panel is shown */
void set_fight_on(int on);                  /* (the game's thread) a fight runs, 0 when its results come: no such line meanwhile */
void set_other_left(void);                  /* (the game's thread) the other player is gone from the fight that runs */
void set_fight_waits(int on);               /* (the game's thread) the fight stands still for the other player's pads: the plate says so */
int set_results_cover(void);                /* (the game's thread) the results start: 1 when the set was called off, and black is put over them */
int set_cover_presses(void);                /* (os_pads) 1: A is pressed for the player now, so that what is under it is read */
int set_cover_on(void);                     /* 1: it is there, until the fighter select or 20 s */
void set_results_cover_read(void);          /* (the game's thread) the results under it count as read */
int set_cover_fast(void);                   /* (ipc_vi.c) how many frames more in a refresh what is under it, or under the picture held between two games, may run; 0: none */
/* Between two games of a set: the fight's last picture is held, darker, over the winner's scene, the
 * result cards, the loading and the waiting stage, which run faster meanwhile, until the stage page or the fighter select is up. */
typedef struct {
    int up, ms;                             /* 1: it is held; since when */
    int won;                                /* the game just played: 1 this player's, 0 the other's, -1 nobody's */
    int mine, theirs, game;                 /* games won, that one counted; its number */
    char name[2][40];                       /* this player, the other */
} SetBetween;
int set_quick(void);                        /* the switch */
int set_between_shown(SetBetween *b);       /* (any thread) b->up; b may be NULL */
int set_between_drawn(void);                /* 1: the held picture is shown again at every refresh, also while the game shows none */
void set_between_next(void);                /* (the game's thread) the next page is drawn: the held picture goes black for it */
int set_between_black(void);                /* 1: it has been black for a moment: that page may come */
int set_between_held(void);                 /* 1: the renderers show no new picture of the game, its pads are still */
void set_between_begin(int won, int mine, int theirs, int game);   /* (the game's thread) the results of a game after which the set goes on */
void set_between_read(void);                /* (the game's thread) those results are being left */
void set_between_end(const char *why);      /* the next page is up, or there is none */
void set_way_stage(void);                   /* (the game's thread) the waiting stage runs */
int set_way_press(void);                    /* (any thread) WAY_*, set_way_out.h: what is pressed for the player to leave it, the set being over */
void set_results_frame(int n);              /* (the game's thread) the n-th frame of a set's fight's results, from 1 on: the band for the set's end waits for the winner's name */
int set_closed(void);                       /* 1: the lobby has ended this player's set, and is heard */
int set_left_said(void);                    /* the other player went after the fight: 1 when the plate says so (a set is on), 0: say it another way */
void set_results_said_mmr(void);            /* the results page shows the set's MMR: the plate needn't any more */
int set_screen_said_mmr(unsigned mmr);      /* 1: the message of a set's end told of this MMR */

int set_screen_decided(int *game, unsigned *id);   /* the stage the lobby has decided for the game to be played now; -1: none yet */

/* The stages' pictures (gpu_set_pictures.c), read once, on a thread of their own, from the first start on: one RGBA picture of
 * them all, SET_PICTURES_ACROSS in a row in ranked_set.h's order. NULL: none yet, or none. *have: the stages it has. */
enum { SET_PICTURE_W = 512, SET_PICTURE_H = 256, SET_PICTURES_ACROSS = 3 };
void set_pictures_start(void);
const unsigned char *set_pictures(unsigned *have);

/* The last loser's choice of a fighter, after the strikes of games 2 and 3 (RS_FIGHTER): who plays now and who can be picked, by
 * the numbers of set_fighters.h's list. */
typedef struct {
    int mine, mine_colour, theirs, theirs_colour;   /* -1: not known */
    unsigned char can[96];                          /* 1: this player's game has that fighter to pick */
} SetFighters;
void set_screen_fighters(const SetFighters *f);     /* (the game's thread, before set_screen_hold) */
unsigned long long set_fighter_id(int number);      /* its ui_chara id; 0: no such fighter */

int set_screen_due(void);                   /* 1: Ranked is picked and played in sets: a match set up now is a set's */
/* (the game's thread, at a Ranked match's set-up) Shows the strikes and waits until the lobby has decided this game's
 * stage, and its loser's fighter: its number (ranked_set.h), *game and *id the set's. -1: play the match as the game set it up (not a Ranked
 * one, no set, or it is over); the log says why.
 * pump: called every frame of the wait (rollback's messages). */
int set_screen_hold(void (*pump)(void), int *game, unsigned *id);

/* The set's screens as the game's own menus (gpu_set_pictures.c): its stage select, and its fighter select for the last loser's
 * choice, drawn from the player's own game files. What is on it (all of it, zeroed first: it is compared by its bytes): */
enum { SET_PAGE_STAGES = 1, SET_PAGE_FIGHTERS };
enum { SET_FACES_ACROSS = 12, SET_PAGE_BAR = 200 };
typedef struct {
    int kind;
    char rule[72], tab[48], note[96];  /* the bar at the top; the tab beside it, whose turn it is; the line over the tiles */
    int secs, urgent;                  /* the seconds left, in the tab (-1: none); in red */
    int stage;                         /* the one on the card, ranked_set.h's; -1 none */
    unsigned char dark[6], coin[6];    /* the tiles: not open; marked now */
    char say[6][16];                   /* on a dark one */
    char bar[2][48];                   /* Confirm; Keep and Change; "" none */
    int bar_state[2];                  /* 0 can't be pressed, 1 can, 2 the cursor is on it */
    unsigned char list[96];            /* the fighters, by set_fighters.h's numbers */
    int count, number, colour;         /* the one on the player's panel, -1: not known */
    char player[64];
} SetPage;
void set_page_warm(void);              /* it is needed soon: read the files (and keep them) */
/* cursor: a tile (a place in list), RS_CONFIRM, SET_PAGE_BAR or the one after it; -1 none. coin: the hand has one.
 * 1: drawn; -1: not read yet, the picture is black; 0: it can't be, draw something else. */
int set_page_draw(const SetPage *n, int cursor, int coin, float w, float h);

/* The set's menu as it is drawn (gpu_set_hud.h), zeroed first, compared by its bytes. page: over the stage page */
typedef struct { int up, page, game, popup; VoteMenu vote; } SetMenuView;   /* popup: its questions in a window of their own (set_menu_popup) */
int set_board_menu(const SetMenuView *n);  /* (the thread that presents, every frame, before set_board_draw; NULL: none) 1: the page's picture has it */

/* The line at the top as the game's own bars (gpu_set_pictures.c), read from the player's own files: the fighter select's bar of a
 * computer player's level, a word on its dark part and a value on its light one, a bar for each thing said; the change of the MMR in
 * the bubble the results page has for its own points. All of it zeroed first (it is compared by its bytes). */
enum { SET_PLATE_ROWS = 3 };
enum { SET_VOTE_NONE, SET_VOTE_OPEN, SET_VOTE_DONE, SET_VOTE_NO };
typedef struct {
    char label[SET_PLATE_ROWS][48], value[SET_PLATE_ROWS][64], more[16];   /* more: in the bubble at the last bar; "" none */
    int vote, share, hold, number, colour;  /* SET_VOTE_*: not bars but the vote's plate, label[0] its text, share: the time left, of 100; hold: + agrees, 1 held, 2 in the menu it opens; whose icon */
    int rows, across;                       /* across: side by side, for the fighter select's top edge */
    int own;                                /* each bar as wide as its own words need, not all as the longest */
    int clock, urgent, up;                  /* which bar's value is a clock, from 1 on (0: none); the first value is red; the bubble is green, not red */
} SetPlate;
/* Every frame it is wanted; s: the picture's height / 1080. 1: there, *wide and *high the bars' size in the picture's pixels; 0: not
 * yet; -1: it can't be, draw something else. */
int set_plate(const SetPlate *n, float s, float *wide, float *high);
void set_plate_put(float x, float y);       /* (after a 1, the same frame) the bars' upper left corner */
/* What a set puts over a fight in one picture (gpu_set_hud.h), zeroed first: its menu, the vote's plate, the stars of the games won, [0] for
 * the left panel, which is this player's in both games. set_hud: every frame, s as for set_plate: -1 it can't be; 0 nothing yet; 1 there,
 * then set_hud_draw. */
typedef struct { char line[96], low[64]; } SetTell;   /* the game's own message window with OK alone; line "": none */
int set_tell_on(void);                 /* (gpu_set.c) the switch */
int set_tell_up(void);                                                          /* 1: that window is on, drawn already or not */
int set_tell_pad(unsigned id, unsigned long long *buttons, int *lx, int *ly);   /* 1: that window is up and has the pad */
int set_tell_leaves(void);             /* (the game's thread) the player was told in the fight that the connection is gone, and pressed OK */
int set_conn_line(char *to, unsigned size, const char *they);   /* the stage page's words for a connection that is out: 1 this player's, 2 the other's; 0: none is */
typedef struct { SetPlate plate; SetMenuView menu; SetTell tell; int stars, wins[2]; } SetHud;
typedef struct { float x[2], y[2], z[2], a[2]; } SetHudPlace;   /* the two damage panels: 1920 x 1080 about the middle, y up; their scale; how much is seen of them */
int set_hud(const SetHud *n, float s);
void set_hud_draw(const SetHud *n, const SetHudPlace *p, float w, float h);
int set_hud_leaving(void);             /* the menu slides out */
int set_stars_on(void);                /* 1: they are wanted */
int set_stars_shown(void);             /* (the thread that presents) */
int set_panels_look(SetHudPlace *p);   /* (host.c, any thread) where a fight's damage panels are; 0: not seen now, -1: no fight's scene */
/* When that band comes (gpu_set.c banner_due): frames into the results, once the winner's name and place stand (seen some 5.5 s in; the
 * wipe to the winner's scene is over some 1.3 s in, all there is time for when a player left: those results are cut short), or so long
 * after the fight when no results come. */
enum { SET_BANNER_AFTER = 360, SET_BANNER_AFTER_LEFT = 84, SET_BANNER_ALONE_MS = 5000 };
/* A set's end as a band across the picture (gpu_set_banner.h), zeroed first. */
typedef struct { int won; unsigned was, now; } SetBanner;   /* the rating before the set and after it */
enum { SET_BANNER_MS = 4300, SET_BANNER_GOES_MS = 4050, SET_BANNER_MOST = 9999 };     /* how long it takes, all of it; the highest rating it has room for */
/* A on that band: it goes on from the ms returned. The count is done at once; once it has been there to read, the band goes. */
enum { SET_BANNER_IN_MS = 300, SET_BANNER_DONE_MS = 2300, SET_BANNER_READ_MS = 2550 };   /* its halves have met; the count is done; so long after it no press is taken */
static inline int set_banner_press(int ms) {
    return ms < SET_BANNER_DONE_MS ? SET_BANNER_DONE_MS : ms >= SET_BANNER_READ_MS && ms < SET_BANNER_GOES_MS ? SET_BANNER_GOES_MS : ms;
}
void set_banner_pad(unsigned id, unsigned long long *buttons);   /* (gpu_set.c, each poll of a pad) A on that band is taken */
int set_banner(const SetBanner *n, float s);                /* as set_plate */
unsigned set_banner_moved(unsigned was, unsigned now, int ms);   /* how far its count is, of the whole change */
void set_banner_draw(int ms, float w, float h);             /* (after a 1, the same frame) ms since its first frame; the game behind it goes darker */

/* The stage a Ranked search waits in (hle_set_room.c) has a tag in the top right corner (gpu_set_corner.h): since when it
 * searches; then, once and with a sound, that there is an opponent, until the game goes to black. Not between two games of a set, where nobody is searched for. */
int set_room_quiet(void);              /* that stage is what was set up last, and is Ranked's */
int set_room_black(void);              /* the game goes to black, or is there: from the first frame of it until it comes back */
void set_corner_stage(void);           /* (the game's thread) every frame of the waiting stage's clock: not its last 2 s, when the time is up */
int set_corner_heard(void);            /* (the game's thread) 1, once: the opponent's sound is due */
typedef struct {
    int ms;                            /* since the tag came */
    int secs, found_ms;                /* searched for so long; since when there is an opponent, -1: none yet */
    int players;                       /* how many players are in sets now, -1: the lobby doesn't say */
    float shown;                       /* how much it covers, 0..1 */
} SetCorner;
int set_corner(float s);               /* as set_plate */
void set_corner_draw(const SetCorner *c, float w, float h);   /* (after a 1, the same frame) */

/* What lies over the game's own stage select while a set's steps run in it (hle_set_select.c; drawn in gpu_set_pictures.c out of
 * pieces of the game's other menus, read from the player's own files): a panel for each player with the games they won, the
 * starters' and counterpicks' labels, the button for what is to be done, and the crosses and checks on the tiles. The scene's
 * cursor hand is under it. All of a SetBoard zeroed first (it is compared by its bytes); [0] is this player, [1] the other. */
enum { SET_NO_FIGHTER = -1, SET_HIDDEN_FIGHTER = -2, SET_RANDOM_FIGHTER = -3 };   /* no picture; the game's own "?"; (the third look) "?" and "Random", in a colour */
enum { SET_TIME_OUT = -2 };   /* (secs) */
typedef struct {
    char name[2][40], word[12];        /* word: "STRIKE", "": no button */
    int wins[2], number[2], colour[2]; /* number: set_fighters.h's, or one of the above */
    int game, turn;                    /* turn: 1 this player's, 2 the other's, 0 nobody's */
    int decided, locked;               /* decided: both are ready; locked: the counterpicks are not open yet */
    int mine, keys, ready;             /* the button: this player's to press; A does something; + does */
    int to_mark, marked, check;        /* its marks, how many are made; checks, not crosses */
    int look;                          /* 2: the second look (gpu_set_board.h; set_page_second), 3: the third (gpu_set_slices.h; set_page_slices), which have these too: */
    int one;                           /* set_one_press: no button to confirm with, `key` and `does` tell what one press does */
    int rating[2], secs, unmark;       /* 0: not known; the seconds left, -1: none, SET_TIME_OUT: "Time's up" in their place (the third look); A takes a mark back */
    char say[96];                      /* what is done now, and by whom */
    int key;                           /* with `one`: the button of the capsule after those words: 1 X, 2 A, 0 no capsule; */
    char does[12];                     /* what it does */
    char hint[48];                     /* the vote to cancel: at the lower left, "" none; */
    int hint_key;                      /* 1: with -, 2: with -, but not now, 3: with + */
    int select, stage;                 /* 1: not the stage page but the loser's fighter select: only the time, the other's card and a card with the stage
                                        * (RANKED_STAGES' order, -1: none), its name in say and what B does in hint */
    char notice[64];                   /* how the vote ended, on the plate a fight has for it; "" none */
    int vote, vote_share;              /* or that the other player's request is open: 1 it is agreed to in the menu, 2 it was; 3: this player's own is (the third look); the time left, of 100 */
    int point;                         /* who won the game before this one, 1 this player, 2 the other: their point (wins has it) comes as the page does (gpu_set_point.h); 0: not said */
    int again;                         /* (the third look) the game was a draw and is played again: with so many stocks; 0: not */
    int ask, sel;                      /* its window: 1 this player's question, 2 the other's (secs: to answer it); the button under the cursor */
    int over;                          /* (the third look) the set is over: 1 this player won it, 2 the other: the stages are dark, and the band for the set's end comes over them (set_board_band): */
    unsigned end_was, end_now;         /* the rating before the set and after it */
    int hand, shut;                    /* (the third look's) the stage under the cursor, -1 none; who won on the stages closed for it: 1 this player, 2 the other, 0 none is */
    SetMenuView menu;                      /* (set_board_menu's) */
} SetBoard;
int set_one_press(void);               /* 1: X strikes or bans at once, A picks at once */
int set_page_second(void);             /* 1: the second look, or the third */
int set_page_slices(void);             /* 1: the third */
int set_page_enter(void);              /* 1 through black, 2 the page comes together; 0: at once */
int set_enter_black(void);             /* as 2, once the held picture is black */
const char *set_rating_word(void);     /* "Rating" */
enum { SET_MARK_NONE, SET_MARK_CROSS, SET_MARK_CHECK, SET_MARK_LOCK, SET_MARK_THEIRS, SET_MARK_SHUT };   /* (the second look's: a padlock; a cross the other player has not confirmed, drawn as any other; the third's: closed for who won there. Its marks are in RANKED_STAGES' order, not the tiles') */
typedef struct { int kind, open; float x, y; int by; } SetMark;   /* open: not confirmed yet (it breathes); the tile's middle, 1920 x 1080 from the top left; by (the second look): who struck it, 1 this player, 2 the other */
enum { SET_MARKS = 6 };
void set_board_ready(const SetBoard *n);                  /* (the game's thread) shown soon: draw it, show nothing yet */
void set_board_show(const SetBoard *n, const SetMark mark[SET_MARKS]);   /* (the game's thread) every frame it is up: it fades in */
enum { SET_NO_TURN = -2, SET_NO_BUTTON };                 /* what says no to a press: the header (not this player's turn), the button (with `one`: in the header), or else a tile's mark */
int set_board_band_due(void);                             /* (SetBoard.over) for how long that band could have been there: not before the point is over; -1: not yet */
void set_board_band(int ms);                              /* (the thread that presents, before set_board_draw) how far it is, as set_banner_draw; -1: not there */
/* The end of a set on that page (gpu_set_end.h): after its last game, in place of the results */
int set_ending_due(void);                                 /* (the game's thread) 1: the lobby has said the end, and it has a page; 0: not yet; -1: it has none */
int set_ending_begin(const SetBoard *who);                /* (the game's thread) who: its names, fighters and ratings. 1: the last picture is held, and the page comes by itself */
int set_ending(void);                                     /* 1: it is on, until the fighter select is shown */
void set_board_no(int what);                              /* (the second look's) it shakes for a moment */
void set_board_end(int now);                              /* it fades out; now: it is gone at once */
int set_board_state(void);                                /* 1 drawn, 0 not yet, -1 it can't be: say it another way */
int set_board_there(void);                                /* the picture of it: 0 not drawn yet, or still another game's or fighters'; 1 this one's; 2 and it is all the way in */
enum { ENTER_HELD_MS = 380 };                            /* The page comes once the picture has been held for so long. It is about as dark then as it gets */
enum { SET_READ_MS = 2000 };                             /* after a draw the page's words stand still for this long before it goes, or the versus screen begins */
int set_board_read_ms(void);                             /* how long the words about a draw (SetBoard again) have stood still, all the way in; -1: they are not there */
void set_board_enter(int how);                            /* (the game's thread, before set_board_show) how it comes, next time: gpu_set_enter.h's */
int set_board_dims(unsigned black);                       /* (the thread that presents, before set_board_draw) 1: it lays so much black (of 255) over the held picture itself, under all of its own; 0: not this frame */
int set_board_up(void);
void set_board_dark(int on);                               /* (the game's thread, every frame; the third look) the picture is black until the board is there, which then comes up from black */
int set_board_darkens(void);
int set_board_point(void);                                /* its point (SetBoard.point): 1 on its way, 2 landed, sparks; 0 none, or over */
int set_board_point_heard(void);                          /* what of it should have been heard by now: 1 it came up, 2 it lands; 0 nothing yet, or over */
/* The versus screen (gpu_set_versus.h): the stage page goes on into it, and the fight comes from under it */
int set_versus_on(void);                                  /* (gpu_set.c) the switch, with the third look */
int set_versus_due(void);                                 /* (gpu_set.c) the lobby has said that the game is played now */
int set_versus_up(void);
int set_versus_takes(void);                              /* (any thread) whether the set's menu has no place now: 1: the stage is decided, it comes next: none is opened; 2: it is up: one that is open goes */
void set_versus_end(const char *why);                     /* (any thread) the fight is there, or won't come: it opens */
int set_versus_draw(float w, float h);                    /* (the thread that presents, before set_board_draw) 0: nothing of it is shown (yet) */
int set_board_select(void);                               /* it is up over the fighter select */
/* The leaderboard over the Ranked fighter select (hle_ranked_board.c, gpu_set_ranking.h). Zeroed first, compared by its bytes. */
enum { SET_RANKING_ROWS = 8 };
typedef struct { unsigned place, rating, won, lost; int mine, number; char name[36]; } SetRankingRow;   /* number: set_fighters.h's, -1 none */
typedef struct {
    int page, pages, count;                               /* page: from 1 */
    SetRankingRow rows[SET_RANKING_ROWS], own;            /* own: this player's, when it is not on this page; place 0: none */
    char say[64];                                         /* instead of rows */
    int regions; char region[32];                         /* 1: Y opens the list of the regions; the one shown */
    int guide;                                            /* 1: the tag says the guide's button too */
    int picks, only; char pick[4][32];                    /* that list, 0: not in the picture; only: nothing else is in it (the menu's page is the game's) */
} SetRanking;
/* (the game's thread) every frame; not open: only its tag is shown; pick: the line of the list the cursor is on, -1: the list is not up */
void set_ranking_show(const SetRanking *n, int open, int pick);
int set_ranking_list(void);                               /* the list is drawn: 1, not yet: 0, it can't be: -1 */
int set_ranking_there(void);                              /* it is drawn: it can be opened */
int set_ranking_up(void);                                 /* 0 no, 1 its tag, 2 the page */
int set_ranking_draw(float w, float h);
/* The Ranked guide over the same select (hle_set_guide.c, gpu_set_guide.h) */
enum { SET_GUIDE_PAGES = 7 };
void set_guide_show(int page, int open);                  /* (the game's thread) every frame of the select; page: from 0; not open: its first page is made ready */
int set_guide_there(void);                                /* it is drawn: it can be opened */
int set_guide_up(void);                                   /* 0 no, 1 it can be opened, 2 it is open */
int set_guide_draw(float w, float h);                     /* 0: nothing of it is shown (yet) */
int set_guide_tag(void);                                  /* (hle_set_guide.c) its button is to be said */
int set_guide_tag_draw(float w, float h);                 /* that tag, at the upper right: "ZL Rules"; 0: nothing is shown (yet) */
int set_guide_pad(unsigned id, unsigned long long *buttons, int *lx, int *ly);   /* (os_port.c os_pads) 1: this pad is its own */
/* The bottom of the Ranked fighter select (hle_set_bottom.c, gpu_set_bottom.h). Zeroed first,
 * compared by its bytes. A tile is a picture of the game's menu: 568 x 376, packed as it is in its file; a sixth of the bottom lies in it on
 * its side (its rows are the screen's columns), with an edge of some dots of what is beside it */
enum { SET_BOTTOM_TILES = 6, SET_BOTTOM_TILE_W = 568, SET_BOTTOM_TILE_H = 376, SET_BOTTOM_TILE = 294912, SET_BOTTOM_EDGE = 8 };
typedef struct {
    int number, colour;                                   /* set_fighters.h's; SET_NO_FIGHTER, SET_RANDOM_FIGHTER */
    int lit, pick;                                        /* the hand is on the tag; a costume is being chosen */
    int gc;                                               /* player 1's controller is a GameCube one */
} SetBottom;
void set_bottom_show(const SetBottom *n);                 /* (the game's thread) what it is to show */
int set_bottom_there(void);                               /* it is drawn: 1, not yet: 0, it can't be: -1 */
int set_bottom_take(void *const to[SET_BOTTOM_TILES], unsigned have[SET_BOTTOM_TILES]);   /* the tiles that are newer than those one has; how many */
int set_board_draw(float w, float h);                     /* 0: nothing of it is shown (yet), the picture of this frame is free */
