/* (10/12) SSBU_QUIT_NOTICE (rb_net.c): when the other game's silence after a match's normal end means "it closed".
 * Header-only so tools/net/quitnote_test.c can test it. Times in ms (GetTickCount64). 0 wait, 1 show the notice, -1 give up.
 *   end        the match's end (0 = not armed)
 *   last_rx    the last thing heard from the other game: its rollback messages (pings every 100 ms, also on the results
 *              screen) or the game's own traffic (Pia), whichever came later; 0 = never
 *   lobby_ago  ms since this game's lobby last answered, -1 = not joined
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
static int rbn_qn_decide(long long now, long long end, long long last_rx, long long lobby_ago, int quiet_s) {
    if (!end) return -1;
    if (now - end > 60000) return -1;                   /* too late: whatever goes on now is not the end of that match */
    if (last_rx <= 0 || last_rx < end - 10000) return -1;      /* already silent before the end (the 15 s rule's case, or never heard) */
    if (last_rx > end + 20000) return -1;               /* heard well after the end: it did not close at the end */
    if (now - last_rx < (long long)quiet_s * 1000) return 0;
    if (lobby_ago < 0 || lobby_ago > 2500) return 0;    /* our own link is the one in doubt: wait (gives up at 60 s) */
    return 1;
}
/* (SSBU_QUIT_NOERR) the game's connection error after that end: its fight netcode (the other station gone: debug_mode.c errq_hook
 * lists the callers) queues it with 0x710167ebf0 (codes -0x3dd / -0x3e1 / -0x3de); the queue opens the game's "connection error"
 * dialog. Dropped (1) only when it comes from there, the notice was shown for this match's end (gone_end, 0 = not) and at most
 * 120 s after it. */
static int rbn_qn_drop_error(long long now, long long gone_end, int code, int from_fight_end) {
    if (!gone_end || !from_fight_end) return 0;
    if (code != -0x3e1 && code != -0x3de && code != -0x3dd) return 0;
    return now - gone_end <= 120000;
}
/* (10/12 night) SSBU_QUIT_NOERR, the hold: the station handler queues its error AT ONCE when the other station is already gone
 * (OpenSmash run qn_key_rb: 0.45 s after the end), before 3 s of silence can decide the notice; Arena's dc4 had it at 3.4 s only by
 * chance of timing. Such an error (those callers, those codes), coming before the decision (decided: 0), from the end to 20 s
 * after it, with this game's own lobby link alive (lobby_ago <= 2500), is HELD (1) instead of queued; else (0) as before. */
static int rbn_qn_hold(long long now, long long end, int decided, int code, int from_fight_end, long long lobby_ago) {
    if (!end || decided || !from_fight_end) return 0;
    if (code != -0x3e1 && code != -0x3de && code != -0x3dd) return 0;
    if (now < end || now - end > 20000) return 0;
    return lobby_ago >= 0 && lobby_ago <= 2500;
}
/* A held error, looked at on the game's thread: 0 keep it, 1 drop it (the notice shown: verdict 1), 2 queue it now as the game
 * would have: the notice given up or its watch over (verdict -1), the other game heard 500 ms after the hold (it is up), or no
 * decision within quiet_s + 3 s (this game's own link in doubt). last_rx: the other game last heard, 0 never. */
static int rbn_qn_held(long long now, long long held_at, long long last_rx, int verdict, int quiet_s) {
    if (verdict > 0) return 1;
    if (verdict < 0) return 2;
    if (last_rx > held_at + 500) return 2;
    if (now - held_at > (long long)quiet_s * 1000 + 3000) return 2;
    return 0;
}
