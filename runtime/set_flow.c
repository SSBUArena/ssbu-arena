/* What is known of the set's fight that is on, or was the last: see set_flow.h. (In OpenSmash a part of its rollback, hle_rb_core.c.) */
#include "os_port.h"
#include "net_set.h"
#include "gpu_set.h"
#include "ranked_set.h"
#include "hle_set_select.h"
#include "set_flow.h"

static struct { int fight, said, won, ended, wins, losses, game, left_out, frames, covered; } flow;   /* wins, losses: before this fight; frames: of its results */
static int conduct;

void set_flow_begin(void) {
    SetMatch m;
    NetSet s;
    if (!set_match(&m)) return;
    conduct = 1;
    if (!net_set_get(&s)) return;
    memset(&flow, 0, sizeof flow);
    flow.fight = 1; flow.won = -1;
    flow.game = m.game; flow.wins = s.wins; flow.losses = s.losses;
}
void set_flow_none(const char *why) {
    if (flow.fight) os_log("[set] game %d of the set is behind: %s\n", flow.game, why);
    memset(&flow, 0, sizeof flow);
}
void set_flow_end(int won, int left) {
    NetSet s;
    if (!flow.fight) return;
    flow.said = 1; flow.won = won;
    flow.ended = left || (won == 1 && flow.wins == 1) || (won == 0 && flow.losses == 1) || (net_set_get(&s) && s.id && s.phase == RS_OVER);
    os_log("[set] game %d: %s%s (%d-%d before it)\n", flow.game, left ? "the other player left" : won == 1 ? "won" : won == 0 ? "lost" : "nobody won",
           flow.ended ? ", and the set is over" : "", flow.wins, flow.losses);
}
void set_flow_setup(void) { conduct = 0; set_flow_none("a new set-up"); }
int rb_set_conduct(void) { return conduct; }
int rb_set_fight(void) { return flow.fight; }
int rb_set_stage_on(void) { return flow.fight && !flow.said; }
int set_flow_said(void) { return flow.said; }
int rb_set_ended(void) { return flow.ended; }
void set_between_note(void) { set_between_begin(flow.won, flow.wins + (flow.won == 1), flow.losses + (flow.won == 0), flow.game); }
void set_flow_left_out(void) { flow.left_out = 1; }

/* The band for the set's end waits for the winner's name: set_results_frame counts from the winner's scene on, as the game itself has it */
static int result_mode(Cpu *c) {
    static u64 inst, ask;
    if (!inst) inst = rt_symbol("_ZN3lib9SingletonIN3app14FighterManagerEE9instance_E");
    if (!ask) ask = rt_symbol("_ZN3app8lua_bind35FighterManager__is_result_mode_implEPNS_14FighterManagerE");
    u64 mgr = inst ? ld64(inst) : 0;
    if (!ask || !mgr || !ld64(mgr)) return 0;
    Cpu saved = *c;
    c->x[0] = mgr;
    rt_call(c, ask);
    int is = (int)(c->x[0] & 0xff);
    *c = saved;
    return is;
}
void set_flow_results(Cpu *c) {
    if (!flow.fight || !flow.said || flow.left_out || flow.frames < 0) return;
    if (!flow.frames && !result_mode(c)) return;
    set_results_frame(++flow.frames);
    /* (nobody won a set that was called off; the lobby's word may come after they began) */
    if (!flow.covered && (flow.ended || set_closed()) && !set_between_held()) flow.covered = set_results_cover();
}
void set_flow_results_over(void) {
    if (flow.fight && flow.frames > 0) { flow.frames = -1; set_results_frame(-1); if (flow.covered) set_results_cover_read(); }
}
