/* (10/12) SSBU_QUIT_NOTICE (rb_net.c): when the other game's silence after a match's normal end means "it closed".
 * Header-only so tools/net/quitnote_test.c can test it. Times in ms (GetTickCount64). 0 wait, 1 show the notice, -1 give up.
 *   end        the match's end (0 = not armed)
 *   last_rx    the last rollback message (any: its pings come every 100 ms) from the other game, 0 = never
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
