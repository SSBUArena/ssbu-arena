/* tests/test_online_penalty.c - runtime/online_penalty.h alone: the switches of the game's online penalty (off by default,
 * SSBU_NET_PENALTY=game the game's own; SSBU_NET_PENALTY_LOG; SSBU_NET_PENALTY_TEST) and the emptying of the game's list of
 * penalty records (100 records of 16 bytes {i64 network time, u8 kind}, here in a plain buffer).
 * Build and run (any C compiler):  clang -O1 -Wall -o test_online_penalty.exe tests/test_online_penalty.c && test_online_penalty.exe
 * The game addresses of both builds are checked by tests/test_online_penalty.py. Exit 0 = all passed. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "../runtime/online_penalty.h"

static int fails;
static void eq(const char *what, long got, long want) { if (got != want) { printf("FAIL %s: %ld, want %ld\n", what, got, want); fails++; } }

static void put(uint8_t *list, int i, uint64_t t, uint8_t k) { memcpy(list + PEN_RECORD_SIZE * i, &t, 8); list[PEN_RECORD_SIZE * i + 8] = k; }

int main(void) {
    /* SSBU_NET_PENALTY: only "game" gives the game's own penalty back */
    eq("unset: off", pen_mode_game(NULL), 0);
    eq("empty: off", pen_mode_game(""), 0);
    eq("game", pen_mode_game("game"), 1);
    eq("GAME (only the exact word)", pen_mode_game("GAME"), 0);
    eq("0: off", pen_mode_game("0"), 0);
    eq("1: off", pen_mode_game("1"), 0);
    eq("off", pen_mode_game("off"), 0);
    eq("gamex", pen_mode_game("gamex"), 0);
    /* SSBU_NET_PENALTY_LOG */
    eq("log unset: on", pen_log_on(NULL), 1);
    eq("log 1", pen_log_on("1"), 1);
    eq("log 0: off", pen_log_on("0"), 0);
    /* SSBU_NET_PENALTY_TEST=<n>[,<frames>[,<kind>]] */
    { PenTest t = pen_test_parse(NULL); eq("test unset: n", t.n, 0); eq("test unset: frames", t.frames, 1800); eq("test unset: kind", (long)t.kind, 6); }
    { PenTest t = pen_test_parse("90"); eq("90: n", t.n, 90); eq("90: frames", t.frames, 1800); eq("90: kind", (long)t.kind, 6); }
    { PenTest t = pen_test_parse("90,600,2"); eq("90,600,2: n", t.n, 90); eq("frames", t.frames, 600); eq("kind", (long)t.kind, 2); }
    { PenTest t = pen_test_parse("500,10"); eq("500: at most 100", t.n, 100); eq("frames 10", t.frames, 10); eq("kind default", (long)t.kind, 6); }
    { PenTest t = pen_test_parse("3,5,12"); eq("kind 12 refused: 6", (long)t.kind, 6); }
    { PenTest t = pen_test_parse("3,5,0"); eq("kind 0 refused: 6", (long)t.kind, 6); }
    { PenTest t = pen_test_parse("-4"); eq("negative n: 0", t.n, 0); }
    { PenTest t = pen_test_parse("2,-7"); eq("negative frames: 0", t.frames, 0); }

    /* the list: emptied as the game drops an expired record (time 0, kind 0), counted by kind */
    static uint8_t buf[PEN_LIST + PEN_RECORDS * PEN_RECORD_SIZE + 64];
    uint8_t *list = buf + PEN_LIST;
    memset(buf, 0xab, sizeof buf);
    memset(list, 0, PEN_RECORDS * PEN_RECORD_SIZE);
    put(list, 0, 1764800000, 6); put(list, 1, 1764800000, 6); put(list, 2, 1764790000, 7); put(list, 99, 1764000000, 2);
    put(list, 50, 0, 3);                     /* (a broken record: dropped, not counted) */
    list[PEN_RECORD_SIZE * 3 + 12] = 0x5a;   /* (padding of an empty record: left as it is) */
    eq("count", pen_list_count(list), 4);
    int by[16];
    eq("dropped", pen_list_clear(list, by), 4);
    eq("kind 6", by[6], 2); eq("kind 7", by[7], 1); eq("kind 2", by[2], 1); eq("kind 3 (broken)", by[3], 0);
    eq("count after", pen_list_count(list), 0);
    { int z = 1; for (int i = 0; i < PEN_RECORDS; i++) { uint64_t t; memcpy(&t, list + PEN_RECORD_SIZE * i, 8); if (t || list[PEN_RECORD_SIZE * i + 8]) z = 0; } eq("all time 0 kind 0", z, 1); }
    eq("padding untouched", list[PEN_RECORD_SIZE * 3 + 12], 0x5a);
    eq("before the list untouched", buf[PEN_LIST - 1], 0xab);
    eq("after the list untouched", buf[PEN_LIST + PEN_RECORDS * PEN_RECORD_SIZE], 0xab);
    eq("empty list: 0 dropped", pen_list_clear(list, by), 0);
    { char s[200]; int k[16] = {0}; k[6] = 2; k[7] = 1; pen_kinds_text(s, sizeof s, k); eq("text", strcmp(s, " kind 6 x2 kind 7 x1"), 0); }
    { char s[8]; int k[16] = {0}; k[6] = 2; k[7] = 1; pen_kinds_text(s, sizeof s, k); eq("text cut, ended", (long)strlen(s) < 8, 1); }
    eq("layout: first record", PEN_LIST, 0xd30);
    eq("layout: 100 x 16", PEN_RECORDS * PEN_RECORD_SIZE, 0x640);

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
