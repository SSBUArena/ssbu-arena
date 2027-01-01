/* Host runtime for the fully lifted game: image loader, relocation, indirect
 * call dispatch, import dispatch with tracing, and crash reporting. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <psapi.h>                                  /* K32EnumProcessModules: module list of the crash report */
#include <dbghelp.h>                                /* minidump types; dbghelp.dll itself is loaded only when a dump is written */
#include "runtime.h"
#include "hostrt.h"
#include "fp_mode.h"

#define FILE_OFF 0x1000ULL
#define IMAGE_SIZE 0x7500000ULL          /* the whole image with bss: 13.0.2, 13.0.4 and 13.0.5 all end below it */

/* ---------------------------------------------------------------- game builds (docs/VERSIONS.md)
 * The layout of main is read from main.elf (load_layout): its PT_LOAD segments (nso2elf.py writes text, read-only data,
 * data with bss) and the dynamic section MOD0 points to. 13.0.4: text 0x0..0x39c7e90, read-only data from 0x39c8000, data
 * from 0x4f16000, 0x52a8570 bytes in the file; RELA 0x39c8070 / 0x7ad0d8, JMPREL 0x4175148 / 0xc600, SYMTAB 0x4197610,
 * INIT_ARRAY 0x52a7be0 / 0x990 (the constants this replaces). 13.0.5 (update v2031616): text 0x39c8440, everything after
 * it one page (0x1000) later with the same sizes. 13.0.2 (update v1835008): text 0x39c7a90, read-only data at the same
 * 0x39c8000 but 0x140 bytes longer (parts of it moved by 0 to +0x1c0; the relocation and symbol tables at its start did
 * not move), data and bss one page later with the same sizes.
 * GA(a): the running build's address of the 13.0.4 address a (g_builds below says how, build by build). On 13.0.5
 * read-only data, data and bss moved as whole segments, so those addresses move by the page; on 13.0.2 data and bss
 * do, and each read-only data address is in g_ro_13_0_2; code moved by different amounts in different places (13.0.5 changed a handful of
 * functions), so a code address must be in g_code_13_0_5, where each entry was found and checked as docs/VERSIONS.md says
 * (tools/port/verify_build.py repeats the check on a dump; g_code_13_0_2 likewise). A code address missing from it stops the program: calling the
 * wrong function silently would be worse. tools/port/ga_check.py (CI, arena_release.py) fails when a code address the sources name is missing
 * from either table (issue #10: 0.2.51 .. 0.2.59 stopped 13.0.5 and 13.0.2 games at start on addresses added after the tables). */
int g_game_build = -1;                               /* set by load_layout */
MainLayout g_main;
static const uint64_t g_code_13_0_5[][2] = {         /* 13.0.4 -> 13.0.5 offsets from GUEST_BASE, sorted by the first */
    /* (the entries marked "starts") each 13.0.5 address is a function start of 13.0.5's .eh_frame_hdr, and the 16 lifted
     * 13.0.4 functions around it (tools/lifter/coverage/13.0.4.txt) start there at the same delta; the entries "found on the
     * 13.0.5 dump" were checked on a real 13.0.5 main.elf: the fingerprint of ga_sig_13_0_4.inc is unique there and
     * verify_build.py's neighbours agree */
    {0x0382a0, 0x0382a0},       /* FUN_71000382a0 (nvn_gl.c), 2,884 bytes in both */
    {0x047d20, 0x047d20},       /* clock read return address (nnsdk.c, fixed seed) */
    {0x049ee0, 0x049ee0},     /* nn::ui2d::Layout's build (hle_set_layout.c); Ranked sets: starts */
    {0x058700, 0x058700},     /* nn::ui2d::Pane::Calculate (hle_set_panels.c); Ranked sets: starts */
    {0x0597e0, 0x0597e0},     /* a pane's first material (hle_fight_names.c); Ranked sets: starts */
    {0x07f870, 0x07f870},     /* the HUD font job (r1_state.c SSBU_RB_FONTWAIT); found on the 13.0.5 dump */
    {0x081980, 0x081980},       /* allocation site, caller of a 1.4 MB block (rb_learned.c, the presentation pool) */
    {0x0a3fd8, 0x0a3fd8},       /* allocation site, caller of an 8 MB block (rb_learned.c) */
    {0xba850, 0xba850},     /* Pia name resolve (nnonline.c, SSBU_ONLINE_NEX); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x138534, 0x138534},       /* clock read return address (nnsdk.c, fixed seed) */
    {0x1becd0, 0x1becd0},   /* NEX inet from name (nnonline.c, SSBU_ONLINE_NEX); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x249190, 0x249190},   /* NEX login job (nnonline.c, SSBU_ONLINE_NEX); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x2c55e0, 0x2c55e0},       /* nninitStartup */
    {0x2c5620, 0x2c5620},       /* nnMain */
    {0x45b940, 0x45b940},     /* replay clear-all (fighter_host.c); found on the 13.0.5 dump */
    {0x45b980, 0x45b980},     /* replay clear (fighter_host.c); found on the 13.0.5 dump */
    {0x653240, 0x653240},       /* entry set-up (debug_mode.c) */
    {0x6556b0, 0x6556b0},     /* squad element load (debug_mode.c); found on the 13.0.5 dump */
    {0x6b7ae0, 0x6b7ae0},     /* a CPU's thinking (hle_set_room.c); Ranked sets: starts */
    {0x134c690, 0x134c690},     /* fight scene clean-up (debug_mode.c, room rollback), starts: 12,080 bytes in 13.0.5, 0x2f30 to the next 13.0.4 function */
    {0x1357e20, 0x1357e20},     /* skipped in re-run passes until 0.2.58 (rb_rollback.c g_rbg_skipf_def, rb-ms 2026-11-11; kept for SSBU_RB_SKIPF); found on the dump by its masked code (128 / 128 / 32 words) */
    {0x1358ef0, 0x1358ef0},     /* skipped in re-run passes (rb_rollback.c g_rbg_skipf_def, rb-ms 2026-11-11); found on the dump by its masked code (128 / 128 / 32 words) */
    {0x13c5f80, 0x13c5f80},     /* the pause screen opens (debug_mode.c padscr_hook); 13.0.5 dump 2026-12-30, the delta of its neighbours; ga_code_check at run time */
    {0x13cdd00, 0x13cdd00},     /* the waiting stage's menu is made (hle_set_room.c); Ranked sets: starts */
    {0x147f330, 0x147f330},     /* path formatter (newmodule_host.c) */
    {0x147f480, 0x147f480},     /* results: its answer is taken (hle_set_between.c); Ranked sets: starts */
    {0x147f960, 0x147f960},     /* results: Rematch? is opened (hle_set_between.c); Ranked sets: starts */
    {0x14d8620, 0x14d8620}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x14d8964, 0x14d8964}, /* fight set-up: station check call site (debug_mode.c, Online A3); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x14e58f0, 0x14e58f0},     /* battle builder (competitive.c), starts */
    {0x150e5f0, 0x150e5f0},     /* the results' step, each frame (hle_set_skip.c); Ranked sets: starts */
    {0x1518820, 0x1518820}, /* result handler's reward (debug_mode.c, Online); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1519430, 0x1519430},     /* hook self-test function (hook_host.c) */
    {0x15637a0, 0x15637a0},     /* the waiting stage's clock (hle_set_select.c); Ranked sets: starts */
    {0x1565570, 0x1565570},   /* ... its step that waits for the error window and ends the stage; 13.0.5: read there */
    {0x1566f30, 0x1566f30},   /* the waiting stage's "Get Ready" state (debug_mode.c getready_hook) */
    {0x15792f0, 0x15792f0},     /* does a sudden death follow (hle_set_skip.c); Ranked sets: starts */
    {0x157c100, 0x157c100},     /* squad init (debug_mode.c); found on the 13.0.5 dump */
    {0x1589830, 0x1589830},     /* squad step (debug_mode.c); found on the 13.0.5 dump */
    {0x158a360, 0x158a360},     /* squad hook 4 (debug_mode.c); found on the 13.0.5 dump */
    {0x167ebf0, 0x167ebf0}, /* network error queue (debug_mode.c errq_hook); 13.0.5 dump 2026-12-29: the whole function the same but moved distances, one place */
    {0x1685520, 0x1685520}, /* step counter call (competitive.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1685cb0, 0x1685cb0}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x1686850, 0x1686850},     /* the online session's step (debug_mode.c seek_again_hook); 13.0.5 dump 2026-12-30: read there, the delta of its neighbours; ga_code_check at run time */
    {0x1698160, 0x1698160}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x16a2f40, 0x16a2da0},     /* are all stations ready (hle_set_select.c); Ranked sets: starts */
    {0x16acd80, 0x16acbe0}, /* result phase 0 (online_elo.c, SSBU_ONLINE_ELO_TRACE=2); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x16aced0, 0x16acd30},     /* the misconduct check (hle_set_skip.c); Ranked sets: starts */
    {0x16acff0, 0x16ace50}, /* result phase 1 (online_elo.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x16ad190, 0x16acff0}, /* result phase 2 (online_elo.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x16adb80, 0x16ad9e0}, /* result phase 3 (online_elo.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x16adf70, 0x16addd0}, /* result phase 4 (online_elo.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x16b4ab0, 0x16b4ab0},   /* (tests) the online session closes its network; 13.0.5: read there */
    {0x16b9e70, 0x16b9cd0},     /* the online session's stage copied to the match (debug_mode.c); Ranked sets: starts */
    {0x16cbe3c, 0x16cbc9c}, /* fight netcode, the peer-loss error queued, return address (errq_hook); 13.0.5 dump 2026-12-29: the whole function the same but moved distances, one place */
    {0x16ccae0, 0x16cc940},     /* input delay of a local-wireless match (ldn_online.inc), starts; 400 bytes in both */
    {0x16cd000, 0x16cce60}, /* fight netcode's clock reads, start of the range (debug_mode.c, SSBU_ONLINE_RB_CLOCK); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x16cd070, 0x16cced0}, /* fight netcode, session stop, start of the range (errq_hook); 13.0.5 dump 2026-12-29: the whole function the same but moved distances, one place */
    {0x16cd774, 0x16cd5d4}, /* fight netcode, session stop, end of the range (errq_hook); 13.0.5 dump 2026-12-29: the whole function the same but moved distances, one place */
    {0x16ce960, 0x16ce7c0}, /* fight netcode's end (debug_mode.c, Online A3); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x16cfdac, 0x16cfc0c}, /* fight netcode, error queued, return address (errq_hook); 13.0.5 dump 2026-12-29: the whole function the same but moved distances, one place */
    {0x16cfde4, 0x16cfc44}, /* fight netcode, error queued, return address (errq_hook); 13.0.5 dump 2026-12-29: the whole function the same but moved distances, one place */
    {0x16d5ff0, 0x16d5e50}, /* fight netcode (debug_mode.c, Online A3); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x16d78d0, 0x16d7730}, /* fight netcode (debug_mode.c, Online A3); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x16e0000, 0x16dfe60}, /* fight netcode's clock reads, end of the range (debug_mode.c), inside a function; 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x16ea430, 0x16ea290}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x1705310, 0x1705170}, /* penalty record writer (online_penalty.c); 13.0.5 dump 2026-12-04: the code 0x1705000..0x1706400 the same at -0x1a0 (masked), its 8 callers line up; OpenSmash's main+0x1705170 */
    {0x1705d80, 0x1705be0}, /* online ban check (online_penalty.c); 13.0.5 dump 2026-12-04: OpenSmash's 16-word signature 48d077dac9b83857 at both, the 6 callers line up */
    {0x1705f00, 0x1705d60}, /* online ban's end (online_penalty.c); 13.0.5 dump 2026-12-04: OpenSmash's 16-word signature bceb56e125fe8cf1 at both, its 2 callers line up */
    {0x17392c0, 0x1739120}, /* the game's online settings by key (online_elo.c, no Elite Smash); found on the 13.0.5 dump by its masked code (48 / 48 words, one place) */
    {0x17547f0, 0x1754650}, /* controls object's queue (debug_mode.c, Online A3); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1754990, 0x17547f0}, /* controls object's queue pop (debug_mode.c, Online A3); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1754d80, 0x1754be0}, /* controller slot set (debug_mode.c, Online A3); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1755300, 0x1755160}, /* controls object (debug_mode.c, Online A3); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x177aac8, 0x177a928}, /* stage set-up's wall clock read (nntime.c, SSBU_RB_FIXCLOCK); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1780440, 0x17802a0},     /* match controls set-up (debug_mode.c, room rollback: each player's own controls; 63 / 63 words) */
    {0x1788260, 0x17880c0},     /* player record builder (debug_mode.c) */
    {0x178c150, 0x178c070},     /* a fighter select set up anew (hle_set_keep.c); Ranked sets: starts */
    {0x1790100, 0x1790020},     /* the waiting stage is set up (hle_set_room.c); Ranked sets: starts */
    {0x17911dc, 0x17910fc},     /* return address of the room's waiting-stage record build (debug_mode.c; 43 / 43 words) */
    {0x179d0a0, 0x179d060},     /* the game's clear of the squad table (debug_mode.c); found on the 13.0.5 dump */
    {0x179e440, 0x179e400},     /* select screen table entry copy (debug_mode.c, R3 online: player 2's panel) */
    {0x179eb70, 0x179eb30}, /* station check (debug_mode.c, Online A3); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x17a55e0, 0x17a55a0}, /* rating update (online_elo.c, SSBU_ONLINE_ELO_UI); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x17acc60, 0x17acc20},     /* the melee mode of the MODE there is (hle_set_select.c); Ranked sets: starts */
    {0x17d14c0, 0x17d1480}, /* rating shown (online_elo.c, SSBU_ONLINE_ELO_UI); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x17df5f0, 0x17df5b0},     /* path sub-builder (newmodule_host.c) */
    {0x17dfe50, 0x17dfe10},     /* path sub-builder 2 (newmodule_host.c) */
    {0x17e4790, 0x17e4750}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x17e4940, 0x17e4900}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x1831c70, 0x1831c30},     /* a fighter select's update (hle_set_guide.c); Ranked sets: starts */
    {0x1833020, 0x1832fe0},     /* a fighter select's end (hle_set_bottom.c); Ranked sets: starts */
    {0x1846880, 0x1846880},     /* a fighter select's start (hle_set_keep.c); Ranked sets: starts */
    {0x184d720, 0x184d720},     /* return address in the stage select's set-up (hle_set_select.c); Ranked sets: its function starts and ends alike */
    {0x184f6f0, 0x184f6f0},     /* the stage select's update (hle_set_select.c); Ranked sets: starts */
    {0x197c2f0, 0x197c2f0}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x197d5f0, 0x197d5f0}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x1a028b0, 0x1a028b0}, /* player type set (nnapplet.c, the amiibo panel); 13.0.5 dump 2026-12-29: the whole function the same but moved distances, one place */
    {0x1a19c48, 0x1a19c48}, /* select panel, row 1 call site (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1a19cf4, 0x1a19cf4}, /* select panel icon call site (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1a1b4a0, 0x1a1b4a0}, /* select panel number setter (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1a1ba90, 0x1a1ba90}, /* select panel number setter (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1a1bc20, 0x1a1bc20}, /* select panel icon (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1a1be30, 0x1a1be30}, /* select panel number setter (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1a1c070, 0x1a1c070}, /* select panel number setter (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1a1c140, 0x1a1c140}, /* select panel number setter (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1a1dbf0, 0x1a1dbf0}, /* player type change (nnapplet.c, the amiibo panel); 13.0.5 dump 2026-12-29: the whole function the same but moved distances, one place */
    {0x1a1fa30, 0x1a1fa30}, /* player type request (nnapplet.c, the amiibo panel); 13.0.5 dump 2026-12-29: the whole function the same but moved distances, one place */
    {0x1a292d8, 0x1a292d8}, /* select panel build, row 2 call site (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1a292ec, 0x1a292ec}, /* select panel build icon call site (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1a29334, 0x1a29334}, /* select panel build, row 3 call site (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1a29350, 0x1a29350}, /* select panel build call site (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1af97f0, 0x1af97f0},     /* PalletMenu layout controller (competitive.c comp_pallet_ready, and a function pointer comp_pallet checks), starts */
    {0x1af9ee0, 0x1af9ee0},     /* the other function pointer comp_pallet checks (competitive.c), starts */
    {0x1b2a1f0, 0x1b2a1f0},     /* the stage select's own set-up (hle_set_layout.c); Ranked sets: starts */
    {0x1b32fe0, 0x1b32fe0},     /* stage select: the tile under the hand (hle_set_select.c); Ranked sets: starts */
    {0x1b33350, 0x1b33350},     /* stage select: the hand goes to a tile (hle_set_select.c); Ranked sets: starts */
    {0x1b33650, 0x1b33650},     /* stage select: the hand's x (hle_set_select.c); Ranked sets: starts */
    {0x1b344f0, 0x1b344f0},     /* stage select: a tile's stage in the big picture (hle_set_select.c); Ranked sets: starts */
    {0x1bc83a0, 0x1bc83a0},     /* a choice in the waiting stage's menu (hle_set_room.c); Ranked sets: starts */
    {0x1bccfc0, 0x1bccfc0}, /* waiting room's plate layout (debug_mode.c, Online); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1bef020, 0x1bef020},     /* the Lua C function behind prg_func.open_pallet (competitive.c comp_open_local), starts */
    {0x1bfaf70, 0x1bfaf70},     /* the title waits for a button (competitive.c comp_title_wait), starts; 13.0.5 dump 2026-12-29: the same code, one place */
    {0x1d5ae14, 0x1d5ae14}, /* results panel call site (online_elo.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1d5b130, 0x1d5b130}, /* results panel number call site (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1d5b1dc, 0x1d5b1dc}, /* results panel number call site (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1d5f0c4, 0x1d5f0c4}, /* results panel number call site (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1d5f120, 0x1d5f120}, /* results panel number call site (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1d5f1c4, 0x1d5f1c4}, /* results panel number call site (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1d5f220, 0x1d5f220}, /* results panel number call site (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x1ea04d0, 0x1ea04d0},     /* formatter (newmodule_host.c) */
    {0x22b67d4, 0x22b67d4},     /* worker return address (newmodule_host.c) */
    {0x22b6f60, 0x22b6f60}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x22dc3d0, 0x22dc3d0},     /* skipped function 3, 10,328 bytes in both (rb_rollback.c g_rbg_skipf_def, skipped in re-run passes); found on the 13.0.5 dump, same code */
    {0x22dec30, 0x22dec30},     /* skipped function 2, 4 bytes (rb_rollback.c g_rbg_skipf_def, skipped in re-run passes until 0.2.58; kept for SSBU_RB_SKIPF); found on the 13.0.5 dump, same code */
    {0x22df110, 0x22df110},     /* skipped function 1, 84 bytes in both (rb_rollback.c g_rbg_skipf_def, skipped in re-run passes); found on the 13.0.5 dump, same code */
    {0x2309fc0, 0x2309fc0}, /* a row of the Records (online_elo.c, no Elite Smash); found on the 13.0.5 dump by its masked code (48 / 48 words, one place) */
    {0x23108b0, 0x23108b0},     /* a step before the online match's set-up (hle_set_select.c); Ranked sets: starts */
    {0x2311f00, 0x2311f6c}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09); 2026-11-10: +0x6c checked by hand, the whole range 0x2311f00..0x2312620 is the same code there (456 instructions, its 5 calls of the record builder at +0x6c) */
    {0x2312620, 0x231268c}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09); 2026-11-10: +0x6c checked by hand, the whole range 0x2311f00..0x2312620 is the same code there (456 instructions, its 5 calls of the record builder at +0x6c) */
    {0x2316c00, 0x2317050},     /* a match's room is left (hle_set_keep.c); Ranked sets: starts */
    {0x2318d30, 0x2319180},     /* the match's sequence, each frame (hle_set_skip.c); Ranked sets: starts */
    {0x232ce40, 0x232d290},     /* menu hook of the Arena UI (competitive.c comp_menu), starts */
    {0x232f690, 0x232fae0}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x23343e0, 0x2334830},     /* Smash versus: Rulesets state (competitive.c), starts */
    {0x2334f50, 0x23353a0}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x23353d0, 0x2335820},     /* Smash versus: stage state (competitive.c), starts */
    {0x233cfd0, 0x233d420}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x233de20, 0x233e270}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x2349480, 0x23498d0}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x235cbf0, 0x235d040},     /* scene dispatcher (competitive.c), starts; 25,696 bytes in 13.0.5 */
    {0x2363970, 0x2363dc0}, /* sequence step (competitive.c, SSBU_QUICK_NATIVE_WATCH=2); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x23675c0, 0x2367a10}, /* Online scene's state 0 (competitive.c, native Online MM); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x2367780, 0x2367bd0}, /* Online scene's state 1 (competitive.c, SSBU_ONLINE_SEQ_TRACE); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x2367d00, 0x2368150}, /* Online scene's state 2 (competitive.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x2367d90, 0x23681e0}, /* Online scene's state 3, Quickplay's first screen (competitive.c SSBU_ONLINE_SOLO); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x2368280, 0x23686d0}, /* Online scene's state 4 (competitive.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x2368e60, 0x23692b0}, /* Online scene's state 5 (competitive.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x2368f10, 0x2369360}, /* Online scene's state 6 (competitive.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x2368fe0, 0x2369430}, /* Online scene's state 7 (competitive.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x2369620, 0x2369a70}, /* Online scene's state 8 (competitive.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x236a200, 0x236a650}, /* Online scene's state 9 (competitive.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x236a460, 0x236a8b0}, /* Online scene's state 10 (competitive.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x236a4d0, 0x236a920}, /* Online scene's state 11 (competitive.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x236a590, 0x236a9e0}, /* Online scene's state 12 (competitive.c, trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x2407280, 0x24076d0},     /* a sound is played (hle_set_select.c); Ranked sets: starts */
    {0x26aee28, 0x26af2b8}, /* Smashville's wall clock read (nntime.c, SSBU_RB_FIXCLOCK); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x26b3980, 0x26b3e10}, /* Smashville's villager fill (rb_rollback.c, SSBU_RB_LIGHTVILL); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x32384c0, 0x3238a70}, /* fighter picture path (newmodule_host.c) */
    {0x323eef0, 0x323f4a0},     /* a stage's picture (hle_set_layout.c); Ranked sets: starts */
    {0x3261d60, 0x3262310}, /* name_id getter (newmodule_host.c) */
    {0x3270ee0, 0x3271490},     /* the stages a stage select shows (hle_set_select.c); Ranked sets: starts */
    {0x3278e40, 0x32793f0}, /* the list of all milestones (online_elo.c, no Elite Smash); found on the 13.0.5 dump by its masked code (48 / 48 words, one place) */
    {0x3290ba0, 0x3291150},     /* the popups' table (hle_set_between.c); Ranked sets: starts */
    {0x32e5e10, 0x32e63c0},     /* the versus card is made (hle_set_between.c); Ranked sets: starts */
    {0x32eb8d0, 0x32ebe80},     /* the two games' notice ends (hle_set_select.c, set_leave_room); Ranked sets: starts */
    {0x33136a0, 0x3313c50},     /* the menus' song (hle_set_select.c); Ranked sets: starts */
    {0x33137f0, 0x3313da0},     /* a song fades out (hle_set_select.c); Ranked sets: starts */
    {0x3313970, 0x3313f20},     /* may a menu sound be played (hle_set_select.c); Ranked sets: starts */
    {0x3314020, 0x33145d0},     /* a song plays (hle_set_select.c); Ranked sets: starts */
    {0x33750a0, 0x3375650},     /* a global of a script set (hle_set_select.c); Ranked sets: starts */
    {0x353e330, 0x353e8e0},     /* path -> file index (newmodule_host.c) */
    {0x354314c, 0x35436fc},     /* resource loader's idle wait, a return address (r1_ring.c rg_loader_wake); checked on the 13.0.5 dump (2026-11-10) */
    {0x35444c0, 0x3544a70},     /* resource service inflate thread: start (loose_files.c) */
    {0x3544504, 0x3544ab4},     /* resource inflater's idle wait, a return address (r1_ring.c rg_loader_wake); checked on the 13.0.5 dump */
    {0x3544d88, 0x3545338}, /* inflate thread call site (loose_files.c) */
    {0x3544e18, 0x35453c8}, /* inflate thread call site 2 (loose_files.c) */
    {0x3545198, 0x3545748}, /* inflate thread call site 3 (loose_files.c) */
    {0x35456d8, 0x3545c88},     /* and the end of its range (loose_files.c) */
    {0x3548240, 0x35487f0}, /* job runner (r1_ring.c, profile 2) */
    {0x3549170, 0x3549720}, /* worker kick 2 (r1_state.c) */
    {0x3549620, 0x3549bd0}, /* job worker pool init (os_threads.c, SSBU_JOB_WORKERS); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x354a5ac, 0x354ab5c},     /* task workers' idle wait, a return address (r1_ring.c); the 17 lifted starts around it at +0x5b0 */
    {0x354c720, 0x354ccd0}, /* worker kick (r1_state.c) */
    {0x3559e08, 0x355a3b8},     /* allocation site of an 8 MB block (rb_learned.c) */
    {0x355b540, 0x355baf0}, /* EffectManager update (r1_ring.c, profile 2) */
    {0x3569c70, 0x356a220}, /* pad sentinel reset (r1_ring.c, profile 2) */
    {0x356d7a0, 0x356dd50}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3575c60, 0x3576210}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3575fa0, 0x3576550}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x35763c0, 0x3576970}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3593c40, 0x35941f0}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x35b5c50, 0x35b6200},     /* ostringstream code (cxxrt_selftest.h) */
    {0x35c13d0, 0x35c1980}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x36186d0, 0x3618c80}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3618b80, 0x3619130}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3618ef0, 0x36194a0}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3619080, 0x3619630}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x361d040, 0x361d5f0}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x361e7e0, 0x361ed90}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3632850, 0x3632e00}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x36676e0, 0x3667c90}, /* input poll (r1_ring.c, profile 2) */
    {0x366d1f0, 0x366d7a0},     /* clock read return address (nnsdk.c, fixed seed) */
    {0x366d388, 0x366d938},     /* clock read return address (nnsdk.c, fixed seed) */
    {0x36e37d0, 0x36e3d80},     /* movie manager's step (nnmovie_mf.c) */
    {0x36e6e00, 0x36e73b0}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x36e7620, 0x36e7bd0},     /* movie player's Seek (nnmovie_mf.c) */
    {0x36f2140, 0x36f26f0},     /* movie player's Start (nnmovie_mf.c), test only */
    {0x36f2814, 0x36f2dc4},     /* call site (os_threads.c) */
    {0x36f28f0, 0x36f2ea0},     /* movie player's Stop (nnmovie_mf.c) */
    {0x36f2c00, 0x36f31b0}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x36f2d40, 0x36f32f0}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x36f5e50, 0x36f6400},     /* movie audio output Close (nnmovie_mf.c) */
    {0x36f6070, 0x36f6620},     /* movie audio output Flush (nnmovie_mf.c), 0x114 bytes, the same in both */
    {0x36f7410, 0x36f79c0}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x37234e0, 0x3723a90},     /* a scene's node gets its name list (hle_set_select.c); Ranked sets: starts */
    {0x3724a80, 0x3725030}, /* task tree walker (r1_ring.c, profile 2) */
    {0x3725c90, 0x3726240}, /* scene change a (competitive.c, SSBU_QUICK_NATIVE_WATCH); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x3726120, 0x37266d0}, /* Battle Arena squad (debug_mode.c), found by its fingerprint on a 13.0.5 dump (2026-11-09) */
    {0x3726540, 0x3726af0}, /* scene end (competitive.c, SSBU_QUICK_NATIVE_WATCH=4); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x3747270, 0x3747820}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3747b10, 0x37480c0},     /* main loop: return address of the Lua collector step (rb_rollback.c); found on the 13.0.5 dump */
    {0x3747b7c, 0x374812c}, /* render loop call site (r1_state.c) */
    {0x37494fc, 0x3749aac}, /* render loop call site, workers hold (r1_state.c) */
    {0x3749598, 0x3749b48}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3749b24, 0x374a0d4}, /* render loop: run-ahead save point (r1_state.c) */
    {0x374b4f8, 0x374baa8}, /* render loop: preparation call (r1_state.c) */
    {0x374b528, 0x374bad8}, /* render loop: preparation call 2 (r1_state.c) */
    {0x374b558, 0x374bb08}, /* render loop: preparation call 3 (r1_state.c) */
    {0x374c0d8, 0x374c688}, /* render loop: render call (r1_state.c) */
    {0x374c398, 0x374c948}, /* render loop: logic call (r1_state.c) */
    {0x374c5b8, 0x374cb68}, /* render loop: logic call 2 (r1_state.c) */
    {0x374e000, 0x374e5b0}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x375ea70, 0x375f020}, /* input dispatch (r1_ring.c, profile 2; also skipped in re-run passes: rb_rollback.c g_rbg_skipf_def) */
    {0x3760cf8, 0x37612a8},     /* allocation site of the 1.4 MB blocks (rb_learned.c) */
    {0x3776090, 0x3776640}, /* layout helper, parts by name (online_mastery.c, debug_mode.c trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x3776360, 0x3776910}, /* layout helper, pane by name (online_mastery.c, debug_mode.c trace); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x3777b30, 0x37780e0}, /* layout helper (debug_mode.c, SSBU_ONLINE_LYT_TRACE); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x3777d50, 0x3778300}, /* layout helper (debug_mode.c, SSBU_ONLINE_LYT_TRACE); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x3778080, 0x3778630},     /* an animation of a layout's part put to a frame (hle_set_select.c); Ranked sets: starts */
    {0x37781b0, 0x3778760}, /* layout helper (debug_mode.c, SSBU_ONLINE_LYT_TRACE); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x37785d0, 0x3778b80},     /* a picture pane gets a texture (hle_set_layout.c); Ranked sets: starts */
    {0x3779b70, 0x377a120}, /* layout helper (debug_mode.c, SSBU_ONLINE_LYT_TRACE); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x3779cd0, 0x377a280}, /* number formatter (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x37857f0, 0x3785da0}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x37a1cc0, 0x37a2270}, /* text pane set (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x37a2f60, 0x37a3510},     /* a texture is made from its file (hle_set_layout.c); Ranked sets: starts */
    {0x37a3ea0, 0x37a4450}, /* message text (newmodule_host.c, hle_set_room.c) */
    {0x37a3fc0, 0x37a4570}, /* message label exists (newmodule_host.c) */
    {0x37ad390, 0x37ad940}, /* panels' number (online_mastery.c); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x37cc810, 0x37ccdc0}, /* job worker make (os_threads.c, SSBU_JOB_WORKERS); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x37df7e0, 0x37dfd90},     /* SRV destructor (r1_ring.c SRVDIAG); found on the 13.0.5 dump */
    {0x37df8b0, 0x37dfe60},     /* SRV destructor 2 (r1_ring.c SRVDIAG); found on the 13.0.5 dump */
    {0x37f0590, 0x37f0b40}, /* submission step (r1_state.c) */
    {0x37f5160, 0x37f5710}, /* command buffer begin (rb_rollback.c SSBU_RB_CBGUARD, r1_ring.c JOBLOG); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x38156f0, 0x3815ca0},     /* binding retainer clear (r1_ring.c SSBU_RB_RETAINFIX); found on the 13.0.5 dump */
    {0x3815cb0, 0x3816260}, /* render dispatch push (r1_ring.c, SSBU_RB_JOBLOG=2); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x3815da0, 0x3816350}, /* render dispatch pop (r1_ring.c, SSBU_RB_JOBLOG=2); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x38161f0, 0x38167a0}, /* render dispatch thread's idle wait site (r1_ring.c, JOBLOG); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x3816944, 0x3816ef4},     /* allocation site of the graphics 16 MB buffer (rb_learned.c) */
    {0x3817170, 0x3817720},     /* binding retainer fill (r1_ring.c SSBU_RB_RETAINGEN); found on the 13.0.5 dump */
    {0x3817f90, 0x3818540},     /* binding retainer fill 2 (r1_ring.c SSBU_RB_RETAINGEN); found on the 13.0.5 dump */
    {0x3828300, 0x38288b0},     /* function with catch (...) (cxxrt_selftest.h) */
    {0x382b690, 0x382bc40},     /* call site in it */
    {0x382cb34, 0x382d0e4},     /* its landing pad */
    {0x3839a10, 0x3839fc0},     /* function with catch (std::ios_base::failure &) (cxxrt_selftest.h) */
    {0x3839b94, 0x383a144},     /* call site in it */
    {0x3839de8, 0x383a398},     /* its landing pad */
    {0x384f460, 0x384fa10}, /* render submission (r1_ring.c, JOBLOG); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x384f4c8, 0x384fa78}, /* render submission loop yield site (os_threads.c, r1_ring.c unstick log); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x384f560, 0x384fb10}, /* render submission (r1_ring.c, JOBLOG); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x384f820, 0x384fdd0}, /* render submission (r1_ring.c, JOBLOG); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x38514f0, 0x3851aa0}, /* command buffer pool (rb_rollback.c, SSBU_RB_CBGUARD); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x3864700, 0x3864cb0}, /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x38697e0, 0x3869d90},     /* EH main test function (nnsdk2.c) */
    {0x386ab10, 0x386b0c0}, /* frame index (display.c, SSBU_FRAME_INDEX); 13.0.5 dump: fingerprint, own function same size (issue #10) */
    {0x386fc30, 0x38701e0},     /* graphics frame end (fighter_host.c, SSBU_DETERMINISTIC) */
    {0x38fae10, 0x38fb3c0},     /* luaD_throw */
    {0x38faf00, 0x38fb4b0},     /* luaD_rawrunprotected */
    {0x38fe690, 0x38fec40},     /* Lua collector step (rb_rollback.c rbg_gc_hook); found on the 13.0.5 dump */
    {0x392dc40, 0x392e1f0},     /* jemalloc posix_memalign (rb_learned.c) */
    {0x392dce0, 0x392e290},     /* je_aligned_alloc (the game's memalign) */
    {0x392dd80, 0x392e330},     /* jemalloc realloc (rb_learned.c) */
    {0x392e590, 0x392eb40},     /* free_default (the game's free) */
    {0x392e8a0, 0x392ee50},     /* jemalloc malloc_size (rb_learned.c) */
    {0x3931cb0, 0x3932260},     /* jemalloc, the alloc check's arena hook (debug_mode.c ac_fill_hook), starts; 412 bytes in both */
    {0x3931e50, 0x3932400},     /* jemalloc extent_nfree_get (debug_mode.c, alloc check), starts; 36 bytes in both */
    {0x39a3e70, 0x39a4420},     /* zstd: free stream (nvn_vk_store.c) */
    {0x39a4040, 0x39a45f0},     /* zstd: decompress stream (nvn_vk_store.c) */
    {0x39bfb30, 0x39c00e0}, /* raw copy of uncompressed files (loose_files.c) */
};
/* 13.0.2 (2026-11-09, on a real 13.0.2 dump): every code address the sources name. Each was found by its fingerprint
 * (ga_sig_13_0_4.inc: one place within +-0x1000) and the same-size functions of the decompilation on both sides of it
 * line up in 13.0.2's unwind table at the same delta (tools/port/verify_build.py --build 13.0.2: all checks passed).
 * Code moved little: 0 up to 0x17f4ac0, then -0x20, +0x250 from 0x33049d0, -0x400 from 0x35a3e80 to the end. */
static const uint64_t g_code_13_0_2[][2] = {         /* 13.0.4 -> 13.0.2 offsets from GUEST_BASE, sorted by the first */
    {0x0382a0, 0x0382a0},     /* FUN_71000382a0 (nvn_gl.c) */
    {0x047d20, 0x047d20},     /* clock read return address (nnsdk.c, fixed seed) */
    {0x07f870, 0x07f870},     /* the HUD font job (r1_state.c SSBU_RB_FONTWAIT) */
    {0x081980, 0x081980},     /* allocation site, caller of a 1.4 MB block (rb_learned.c, the presentation pool) */
    {0x0a3fd8, 0x0a3fd8},     /* allocation site, caller of an 8 MB block (rb_learned.c) */
    {0xba850, 0xba850},     /* Pia name resolve (nnonline.c, SSBU_ONLINE_NEX); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x138534, 0x138534},     /* clock read return address (nnsdk.c, fixed seed) */
    {0x1becd0, 0x1becd0},   /* NEX inet from name (nnonline.c, SSBU_ONLINE_NEX); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x249190, 0x249190},   /* NEX login job (nnonline.c, SSBU_ONLINE_NEX); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x2c55e0, 0x2c55e0},     /* nninitStartup */
    {0x2c5620, 0x2c5620},     /* nnMain */
    {0x45b940, 0x45b940},     /* replay clear-all (fighter_host.c) */
    {0x45b980, 0x45b980},     /* replay clear (fighter_host.c) */
    {0x653240, 0x653240},     /* entry set-up (debug_mode.c) */
    {0x6556b0, 0x6556b0},     /* squad element load (debug_mode.c) */
    {0x134c690, 0x134c690},     /* fight scene clean-up (debug_mode.c, room rollback) */
    {0x1357e20, 0x1357e20},     /* skipped in re-run passes until 0.2.58 (rb_rollback.c g_rbg_skipf_def, rb-ms 2026-11-11; kept for SSBU_RB_SKIPF); found on the dump by its masked code (128 / 128 / 32 words) */
    {0x1358ef0, 0x1358ef0},     /* skipped in re-run passes (rb_rollback.c g_rbg_skipf_def, rb-ms 2026-11-11); found on the dump by its masked code (128 / 128 / 32 words) */
    {0x13c5f80, 0x13c5f80},     /* the pause screen opens (debug_mode.c padscr_hook); NOT checked on a 13.0.2 dump (none at hand): the delta of its neighbours; ga_code_check at run time */
    {0x147f330, 0x147f330},     /* path formatter (newmodule_host.c) */
    {0x14d8620, 0x14d8620},     /* Battle Arena squad (debug_mode.c) */
    {0x14d8964, 0x14d8964}, /* fight set-up: station check call site (debug_mode.c, Online A3); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x14e58f0, 0x14e58f0},     /* battle builder (competitive.c) */
    {0x1518820, 0x1518820}, /* result handler's reward (debug_mode.c, Online); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1519430, 0x1519430},     /* hook self-test function (hook_host.c) */
    {0x1565570, 0x1565570},   /* ... its step that waits for the error window and ends the stage; 13.0.5: read there */
    {0x1566f30, 0x1566f30},   /* the waiting stage's "Get Ready" state (debug_mode.c getready_hook) */
    {0x157c100, 0x157c100},     /* squad init (debug_mode.c) */
    {0x1589830, 0x1589830},     /* squad step (debug_mode.c) */
    {0x158a360, 0x158a360},     /* squad hook 4 (debug_mode.c) */
    {0x167ebf0, 0x167ebf0}, /* network error queue (debug_mode.c errq_hook); NOT checked on a 13.0.2 dump (none at hand 2026-12-29): the delta of its neighbours; ga_code_check at run time */
    {0x1685520, 0x1685520}, /* step counter call (competitive.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1685cb0, 0x1685cb0},     /* Battle Arena squad (debug_mode.c) */
    {0x1686850, 0x1686850},     /* the online session's step (debug_mode.c seek_again_hook); NOT checked on a 13.0.2 dump (none at hand): the delta of its neighbours; ga_code_check at run time */
    {0x1698160, 0x1698160},     /* Battle Arena squad (debug_mode.c) */
    {0x16acd80, 0x16acd80}, /* result phase 0 (online_elo.c, SSBU_ONLINE_ELO_TRACE=2); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x16acff0, 0x16acff0}, /* result phase 1 (online_elo.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x16ad190, 0x16ad190}, /* result phase 2 (online_elo.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x16adb80, 0x16adb80}, /* result phase 3 (online_elo.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x16adf70, 0x16adf70}, /* result phase 4 (online_elo.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x16b4ab0, 0x16b4ab0},   /* (tests) the online session closes its network; 13.0.5: read there */
    {0x16cbe3c, 0x16cbe3c}, /* fight netcode, the peer-loss error queued, return address (errq_hook); NOT checked on a 13.0.2 dump (none at hand 2026-12-29): the delta of its neighbours; ga_code_check at run time */
    {0x16ccae0, 0x16ccae0},     /* input delay of a local-wireless match (ldn_online.inc) */
    {0x16cd000, 0x16cd000}, /* fight netcode's clock reads, start of the range (debug_mode.c, SSBU_ONLINE_RB_CLOCK); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x16cd070, 0x16cd070}, /* fight netcode, session stop, start of the range (errq_hook); NOT checked on a 13.0.2 dump (none at hand 2026-12-29): the delta of its neighbours; ga_code_check at run time */
    {0x16cd774, 0x16cd774}, /* fight netcode, session stop, end of the range (errq_hook); NOT checked on a 13.0.2 dump (none at hand 2026-12-29): the delta of its neighbours; ga_code_check at run time */
    {0x16ce960, 0x16ce960}, /* fight netcode's end (debug_mode.c, Online A3); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x16cfdac, 0x16cfdac}, /* fight netcode, error queued, return address (errq_hook); NOT checked on a 13.0.2 dump (none at hand 2026-12-29): the delta of its neighbours; ga_code_check at run time */
    {0x16cfde4, 0x16cfde4}, /* fight netcode, error queued, return address (errq_hook); NOT checked on a 13.0.2 dump (none at hand 2026-12-29): the delta of its neighbours; ga_code_check at run time */
    {0x16d5ff0, 0x16d5ff0}, /* fight netcode (debug_mode.c, Online A3); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x16d78d0, 0x16d78d0}, /* fight netcode (debug_mode.c, Online A3); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x16e0000, 0x16e0000}, /* fight netcode's clock reads, end of the range (debug_mode.c), inside a function; 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x16ea430, 0x16ea430},     /* Battle Arena squad (debug_mode.c) */
    {0x1705310, 0x1705310}, /* penalty record writer (online_penalty.c): NOT checked on a 13.0.2 dump (none at hand 2026-12-04): delta 0 as all code below 0x17f4ac0; online_penalty.c checks the fingerprint at run time (ga_code_check) and hooks nothing if it differs */
    {0x1705d80, 0x1705d80}, /* online ban check (online_penalty.c): the same, not checked on a 13.0.2 dump; ga_code_check at run time */
    {0x1705f00, 0x1705f00}, /* online ban's end (online_penalty.c): the same, not checked on a 13.0.2 dump; ga_code_check at run time */
    {0x17392c0, 0x17392c0}, /* the game's online settings by key (online_elo.c, no Elite Smash): not checked on a 13.0.2 dump, delta 0 as all code around it */
    {0x17547f0, 0x17547f0}, /* controls object's queue (debug_mode.c, Online A3); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1754990, 0x1754990}, /* controls object's queue pop (debug_mode.c, Online A3); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1754d80, 0x1754d80}, /* controller slot set (debug_mode.c, Online A3); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1755300, 0x1755300}, /* controls object (debug_mode.c, Online A3); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x177aac8, 0x177aac8}, /* stage set-up's wall clock read (nntime.c, SSBU_RB_FIXCLOCK); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1780440, 0x1780440},     /* match controls set-up (debug_mode.c, room rollback: each player's own controls) */
    {0x1788260, 0x1788260},     /* player record builder (debug_mode.c) */
    {0x17911dc, 0x17911dc},     /* return address of the room's waiting-stage record build (debug_mode.c) */
    {0x179d0a0, 0x179d0a0},     /* the game's clear of the squad table (debug_mode.c) */
    {0x179e440, 0x179e440},     /* select screen table entry copy (debug_mode.c, R3 online: player 2's panel) */
    {0x179eb70, 0x179eb70}, /* station check (debug_mode.c, Online A3); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x17a55e0, 0x17a55e0}, /* rating update (online_elo.c, SSBU_ONLINE_ELO_UI); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x17d14c0, 0x17d14c0}, /* rating shown (online_elo.c, SSBU_ONLINE_ELO_UI); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x17df5f0, 0x17df5f0},     /* path sub-builder (newmodule_host.c) */
    {0x17dfe50, 0x17dfe50},     /* path sub-builder 2 (newmodule_host.c) */
    {0x17e4790, 0x17e4790},     /* Battle Arena squad (debug_mode.c) */
    {0x17e4940, 0x17e4940},     /* Battle Arena squad (debug_mode.c) */
    {0x197c2f0, 0x197c2d0},     /* Battle Arena squad (debug_mode.c) */
    {0x197d5f0, 0x197d5d0},     /* Battle Arena squad (debug_mode.c) */
    {0x1a028b0, 0x1a02890}, /* player type set (nnapplet.c, the amiibo panel); NOT checked on a 13.0.2 dump (none at hand 2026-12-29): the delta of its neighbours; ga_code_check at run time */
    {0x1a19c48, 0x1a19c28}, /* select panel, row 1 call site (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1a19cf4, 0x1a19cd4}, /* select panel icon call site (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1a1b4a0, 0x1a1b480}, /* select panel number setter (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1a1ba90, 0x1a1ba70}, /* select panel number setter (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1a1bc20, 0x1a1bc00}, /* select panel icon (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1a1be30, 0x1a1be10}, /* select panel number setter (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1a1c070, 0x1a1c050}, /* select panel number setter (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1a1c140, 0x1a1c120}, /* select panel number setter (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1a1dbf0, 0x1a1dbd0}, /* player type change (nnapplet.c, the amiibo panel); NOT checked on a 13.0.2 dump (none at hand 2026-12-29): the delta of its neighbours; ga_code_check at run time */
    {0x1a1fa30, 0x1a1fa10}, /* player type request (nnapplet.c, the amiibo panel); NOT checked on a 13.0.2 dump (none at hand 2026-12-29): the delta of its neighbours; ga_code_check at run time */
    {0x1a292d8, 0x1a292b8}, /* select panel build, row 2 call site (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1a292ec, 0x1a292cc}, /* select panel build icon call site (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1a29334, 0x1a29314}, /* select panel build, row 3 call site (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1a29350, 0x1a29330}, /* select panel build call site (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1af97f0, 0x1af97d0},     /* PalletMenu layout controller (competitive.c comp_pallet_ready, and a function pointer comp_pallet checks) */
    {0x1af9ee0, 0x1af9ec0},     /* the other function pointer comp_pallet checks (competitive.c) */
    {0x1bccfc0, 0x1bccfa0}, /* waiting room's plate layout (debug_mode.c, Online); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1bef020, 0x1bef000},     /* the Lua C function behind prg_func.open_pallet (competitive.c comp_open_local) */
    {0x1d5ae14, 0x1d5adf4}, /* results panel call site (online_elo.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1d5b130, 0x1d5b110}, /* results panel number call site (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1d5b1dc, 0x1d5b1bc}, /* results panel number call site (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1d5f0c4, 0x1d5f0a4}, /* results panel number call site (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1d5f120, 0x1d5f100}, /* results panel number call site (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1d5f1c4, 0x1d5f1a4}, /* results panel number call site (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1d5f220, 0x1d5f200}, /* results panel number call site (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x1ea04d0, 0x1ea04b0},     /* formatter (newmodule_host.c) */
    {0x22b67d4, 0x22b67b4},     /* worker return address (newmodule_host.c) */
    {0x22b6f60, 0x22b6f40},     /* Battle Arena squad (debug_mode.c) */
    {0x22dc3d0, 0x22dc3b0},     /* skipped function 3 */
    {0x22dec30, 0x22dec10},     /* skipped function 2 (until 0.2.58; kept for SSBU_RB_SKIPF) */
    {0x22df110, 0x22df0f0},     /* skipped function 1 */
    {0x2309fc0, 0x2309fa0},     /* a row of the Records (online_elo.c, no Elite Smash): not checked on a 13.0.2 dump, the delta of its neighbours; ga_code_check at run time */
    {0x2311f00, 0x2311ee0},     /* Battle Arena squad (debug_mode.c) */
    {0x2312620, 0x2312600},     /* Battle Arena squad (debug_mode.c) */
    {0x232ce40, 0x232ce20},     /* menu hook of the Arena UI (competitive.c comp_menu) */
    {0x232f690, 0x232f670},     /* Battle Arena squad (debug_mode.c) */
    {0x23343e0, 0x23343c0},     /* Smash versus: Rulesets state (competitive.c) */
    {0x2334f50, 0x2334f30},     /* Battle Arena squad (debug_mode.c) */
    {0x23353d0, 0x23353b0},     /* Smash versus: stage state (competitive.c) */
    {0x233cfd0, 0x233cfb0},     /* Battle Arena squad (debug_mode.c) */
    {0x233de20, 0x233de00},     /* Battle Arena squad (debug_mode.c) */
    {0x2349480, 0x2349460},     /* Battle Arena squad (debug_mode.c) */
    {0x235cbf0, 0x235cbd0},     /* scene dispatcher (competitive.c) */
    {0x2363970, 0x2363950}, /* sequence step (competitive.c, SSBU_QUICK_NATIVE_WATCH=2); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x23675c0, 0x23675a0}, /* Online scene's state 0 (competitive.c, native Online MM); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x2367780, 0x2367760}, /* Online scene's state 1 (competitive.c, SSBU_ONLINE_SEQ_TRACE); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x2367d00, 0x2367ce0}, /* Online scene's state 2 (competitive.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x2367d90, 0x2367d70}, /* Online scene's state 3, Quickplay's first screen (competitive.c SSBU_ONLINE_SOLO); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x2368280, 0x2368260}, /* Online scene's state 4 (competitive.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x2368e60, 0x2368e40}, /* Online scene's state 5 (competitive.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x2368f10, 0x2368ef0}, /* Online scene's state 6 (competitive.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x2368fe0, 0x2368fc0}, /* Online scene's state 7 (competitive.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x2369620, 0x2369600}, /* Online scene's state 8 (competitive.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x236a200, 0x236a1e0}, /* Online scene's state 9 (competitive.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x236a460, 0x236a440}, /* Online scene's state 10 (competitive.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x236a4d0, 0x236a4b0}, /* Online scene's state 11 (competitive.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x236a590, 0x236a570}, /* Online scene's state 12 (competitive.c, trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x26aee28, 0x26aee08}, /* Smashville's wall clock read (nntime.c, SSBU_RB_FIXCLOCK); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x26b3980, 0x26b3960}, /* Smashville's villager fill (rb_rollback.c, SSBU_RB_LIGHTVILL); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x32384c0, 0x32384a0},     /* fighter picture path (newmodule_host.c) */
    {0x3261d60, 0x3261d40},     /* name_id getter (newmodule_host.c) */
    {0x3278e40, 0x3278e20},     /* the list of all milestones (online_elo.c, no Elite Smash): not checked on a 13.0.2 dump, the delta of its neighbours; ga_code_check at run time */
    {0x353e330, 0x353e580},     /* path -> file index (newmodule_host.c) */
    {0x354314c, 0x354339c},     /* resource loader's idle wait, a return address (r1_ring.c rg_loader_wake); checked on the 13.0.2 dump (2026-11-10) */
    {0x35444c0, 0x3544710},     /* resource service inflate thread: start (loose_files.c) */
    {0x3544504, 0x3544754},     /* resource inflater's idle wait, a return address (r1_ring.c rg_loader_wake); checked on the 13.0.2 dump */
    {0x3544d88, 0x3544fd8},     /* inflate thread call site (loose_files.c) */
    {0x3544e18, 0x3545068},     /* inflate thread call site 2 (loose_files.c) */
    {0x3545198, 0x35453e8},     /* inflate thread call site 3 (loose_files.c) */
    {0x35456d8, 0x3545928},     /* and the end of its range (loose_files.c) */
    {0x3548240, 0x3548490},     /* job runner (r1_ring.c, profile 2) */
    {0x3549170, 0x35493c0},     /* worker kick 2 (r1_state.c) */
    {0x3549620, 0x3549870}, /* job worker pool init (os_threads.c, SSBU_JOB_WORKERS); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x354a5ac, 0x354a7fc},     /* task workers' idle wait, a return address (r1_ring.c); the 17 lifted starts around it at +0x5b0 */
    {0x354c720, 0x354c970},     /* worker kick (r1_state.c) */
    {0x3559e08, 0x355a058},     /* allocation site of an 8 MB block (rb_learned.c) */
    {0x355b540, 0x355b790},     /* EffectManager update (r1_ring.c, profile 2) */
    {0x3569c70, 0x3569ec0},     /* pad sentinel reset (r1_ring.c, profile 2) */
    {0x356d7a0, 0x356d9f0},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3575c60, 0x3575eb0},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3575fa0, 0x35761f0},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x35763c0, 0x3576610},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3593c40, 0x3593e90},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x35b5c50, 0x35b5850},     /* ostringstream code (cxxrt_selftest.h) */
    {0x35c13d0, 0x35c0fd0},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x36186d0, 0x36182d0},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3618b80, 0x3618780},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3618ef0, 0x3618af0},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3619080, 0x3618c80},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x361d040, 0x361cc40},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x361e7e0, 0x361e3e0},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3632850, 0x3632450},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x36676e0, 0x36672e0},     /* input poll (r1_ring.c, profile 2) */
    {0x366d1f0, 0x366cdf0},     /* clock read return address (nnsdk.c, fixed seed) */
    {0x366d388, 0x366cf88},     /* clock read return address (nnsdk.c, fixed seed) */
    {0x36e6e00, 0x36e6a00},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x36f2814, 0x36f2414},     /* call site (os_threads.c) */
    {0x36f2c00, 0x36f2800},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x36f2d40, 0x36f2940},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x36f6070, 0x36f5c70},     /* movie audio output Flush (nnmovie_mf.c) */
    {0x36f7410, 0x36f7010},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3724a80, 0x3724680},     /* task tree walker (r1_ring.c, profile 2) */
    {0x3725c90, 0x3725890}, /* scene change a (competitive.c, SSBU_QUICK_NATIVE_WATCH); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x3726120, 0x3725d20},     /* Battle Arena squad (debug_mode.c) */
    {0x3726540, 0x3726140}, /* scene end (competitive.c, SSBU_QUICK_NATIVE_WATCH=4); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x3747270, 0x3746e70},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3747b10, 0x3747710},     /* main loop: return address of the Lua collector step (rb_rollback.c) */
    {0x3747b7c, 0x374777c},     /* render loop call site (r1_state.c) */
    {0x37494fc, 0x37490fc},     /* render loop call site, workers hold (r1_state.c) */
    {0x3749598, 0x3749198},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x3749b24, 0x3749724},     /* render loop: run-ahead save point (r1_state.c) */
    {0x374b4f8, 0x374b0f8},     /* render loop: preparation call (r1_state.c) */
    {0x374b528, 0x374b128},     /* render loop: preparation call 2 (r1_state.c) */
    {0x374b558, 0x374b158},     /* render loop: preparation call 3 (r1_state.c) */
    {0x374c0d8, 0x374bcd8},     /* render loop: render call (r1_state.c) */
    {0x374c398, 0x374bf98},     /* render loop: logic call (r1_state.c) */
    {0x374c5b8, 0x374c1b8},     /* render loop: logic call 2 (r1_state.c) */
    {0x374e000, 0x374dc00},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x375ea70, 0x375e670},     /* input dispatch (r1_ring.c, profile 2; also skipped in re-run passes: rb_rollback.c g_rbg_skipf_def) */
    {0x3760cf8, 0x37608f8},     /* allocation site of the 1.4 MB blocks (rb_learned.c) */
    {0x3776090, 0x3775c90}, /* layout helper, parts by name (online_mastery.c, debug_mode.c trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x3776360, 0x3775f60}, /* layout helper, pane by name (online_mastery.c, debug_mode.c trace); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x3777b30, 0x3777730}, /* layout helper (debug_mode.c, SSBU_ONLINE_LYT_TRACE); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x3777d50, 0x3777950}, /* layout helper (debug_mode.c, SSBU_ONLINE_LYT_TRACE); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x37781b0, 0x3777db0}, /* layout helper (debug_mode.c, SSBU_ONLINE_LYT_TRACE); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x3779b70, 0x3779770}, /* layout helper (debug_mode.c, SSBU_ONLINE_LYT_TRACE); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x3779cd0, 0x37798d0}, /* number formatter (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x37857f0, 0x37853f0},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x37a1cc0, 0x37a18c0}, /* text pane set (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x37a3ea0, 0x37a3aa0},     /* message text (newmodule_host.c) */
    {0x37a3fc0, 0x37a3bc0},     /* message label exists (newmodule_host.c) */
    {0x37ad390, 0x37acf90}, /* panels' number (online_mastery.c); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x37cc810, 0x37cc410}, /* job worker make (os_threads.c, SSBU_JOB_WORKERS); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x37df7e0, 0x37df3e0},     /* SRV destructor (r1_ring.c SRVDIAG) */
    {0x37df8b0, 0x37df4b0},     /* SRV destructor 2 (r1_ring.c SRVDIAG) */
    {0x37f0590, 0x37f0190},     /* submission step (r1_state.c) */
    {0x37f5160, 0x37f4d60}, /* command buffer begin (rb_rollback.c SSBU_RB_CBGUARD, r1_ring.c JOBLOG); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x38156f0, 0x38152f0},     /* binding retainer clear (r1_ring.c SSBU_RB_RETAINFIX) */
    {0x3815cb0, 0x38158b0}, /* render dispatch push (r1_ring.c, SSBU_RB_JOBLOG=2); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x3815da0, 0x38159a0}, /* render dispatch pop (r1_ring.c, SSBU_RB_JOBLOG=2); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x38161f0, 0x3815df0}, /* render dispatch thread's idle wait site (r1_ring.c, JOBLOG); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x3816944, 0x3816544},     /* allocation site of the graphics 16 MB buffer (rb_learned.c) */
    {0x3817170, 0x3816d70},     /* binding retainer fill (r1_ring.c SSBU_RB_RETAINGEN) */
    {0x3817f90, 0x3817b90},     /* binding retainer fill 2 (r1_ring.c SSBU_RB_RETAINGEN) */
    {0x3828300, 0x3827f00},     /* function with catch (...) (cxxrt_selftest.h) */
    {0x382b690, 0x382b290},     /* call site in it */
    {0x382cb34, 0x382c734},     /* its landing pad */
    {0x3839a10, 0x3839610},     /* function with catch (std::ios_base::failure &) (cxxrt_selftest.h) */
    {0x3839b94, 0x3839794},     /* call site in it */
    {0x3839de8, 0x38399e8},     /* its landing pad */
    {0x384f460, 0x384f060}, /* render submission (r1_ring.c, JOBLOG); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x384f4c8, 0x384f0c8}, /* render submission loop yield site (os_threads.c, r1_ring.c unstick log); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x384f560, 0x384f160}, /* render submission (r1_ring.c, JOBLOG); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x384f820, 0x384f420}, /* render submission (r1_ring.c, JOBLOG); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x38514f0, 0x38510f0}, /* command buffer pool (rb_rollback.c, SSBU_RB_CBGUARD); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x3864700, 0x3864300},     /* rollback re-run / snapshot ring (r1_ring.c, r1_state.c), test switches only */
    {0x38697e0, 0x38693e0},     /* EH main test function (nnsdk2.c) */
    {0x386ab10, 0x386a710}, /* frame index (display.c, SSBU_FRAME_INDEX); 13.0.2 dump: fingerprint, own function same size (issue #10) */
    {0x386fc30, 0x386f830},     /* graphics frame end (fighter_host.c, SSBU_DETERMINISTIC) */
    {0x38fae10, 0x38faa10},     /* luaD_throw */
    {0x38faf00, 0x38fab00},     /* luaD_rawrunprotected */
    {0x38fe690, 0x38fe290},     /* Lua collector step (rb_rollback.c rbg_gc_hook) */
    {0x392dc40, 0x392d840},     /* jemalloc posix_memalign (rb_learned.c) */
    {0x392dce0, 0x392d8e0},     /* je_aligned_alloc (the game's memalign) */
    {0x392dd80, 0x392d980},     /* jemalloc realloc (rb_learned.c) */
    {0x392e590, 0x392e190},     /* free_default (the game's free) */
    {0x392e8a0, 0x392e4a0},     /* jemalloc malloc_size (rb_learned.c) */
    {0x3931cb0, 0x39318b0},     /* jemalloc, the alloc check's arena hook (debug_mode.c ac_fill_hook) */
    {0x3931e50, 0x3931a50},     /* jemalloc extent_nfree_get (debug_mode.c, alloc check) */
    {0x39a3e70, 0x39a3a70},     /* zstd: free stream (nvn_vk_store.c) */
    {0x39a4040, 0x39a3c40},     /* zstd: decompress stream (nvn_vk_store.c) */
    {0x39bfb30, 0x39bf730},     /* raw copy of uncompressed files (loose_files.c): the PLT stub of memcpy, no fingerprint: its GOT slot is memcpy's in both */
};
/* 13.0.2's read-only data starts where 13.0.4's does but parts of it moved by different amounts (0 before 0x452ac40,
 * then +0x190..+0x1c0, +0x140 at the end): each address is listed, found by its bytes and by the code that forms it */
static const uint64_t g_ro_13_0_2[][2] = {
    {0x42b2d67, 0x42b2d67},     /* "set_parts_score_0" (online_mastery.c SSBU_MASTERY_PROBE): the same bytes, formed by 13.0.2's code (issue #10) */
    {0x4328a08, 0x4328a08},     /* "set_parts_score_2" (the same) */
    {0x436acbd, 0x436acbd},     /* "set_parts_score_1" (the same) */
    {0x43ac282, 0x43ac282},     /* "mnu_replay_detail_anyone_vip" (online_elo.c): not checked on a 13.0.2 dump, 0 as all before 0x452ac40; its letters are compared at run time */
    {0x4470aa8, 0x4470aa8},     /* shader stage offsets table (nvn_vk_m4.c) */
    {0x4862158, 0x4862318},     /* jemalloc bin infos (debug_mode.c, alloc check) */
};
/* What GA() does on each build (indexed by GAME_13_0_*): the code table, and the read-only data table or the one delta
 * of that segment; data and bss move by data_delta. 13.0.4 is the reference (no table: identity). */
typedef struct { const char *name; uint64_t text_size; const uint64_t (*code)[2]; size_t ncode; const uint64_t (*ro)[2]; size_t nro;
                 int64_t ro_delta, data_delta; } GameBuild;
#define N_(t) (sizeof t / sizeof t[0])
static const GameBuild g_builds[] = {
    [GAME_13_0_4] = {"13.0.4", 0x39c7e90, NULL, 0, NULL, 0, 0, 0},
    [GAME_13_0_5] = {"13.0.5", 0x39c8440, g_code_13_0_5, N_(g_code_13_0_5), NULL, 0, 0x1000, 0x1000},
    [GAME_13_0_2] = {"13.0.2", 0x39c7a90, g_code_13_0_2, N_(g_code_13_0_2), g_ro_13_0_2, N_(g_ro_13_0_2), 0, 0x1000},
};
const char *game_build_name(void) { return g_game_build >= 0 && g_game_build < (int)N_(g_builds) ? g_builds[g_game_build].name : "?"; }
static int64_t ga_lookup(const uint64_t (*t)[2], size_t n, uint64_t o) {      /* the table's offset for o, or -1 */
    int lo = 0, hi = (int)n - 1;
    while (lo <= hi) { int mid = (lo + hi) / 2; if (t[mid][0] == o) return (int64_t)t[mid][1]; if (t[mid][0] < o) lo = mid + 1; else hi = mid - 1; }
    return -1;
}
/* A code address missing from the build's table: the same code near it in the image that runs (tools/port/ga_sigs.py). Each
 * fingerprint is FNV-1a 64 over n masked instruction words from the address (back words before it); the place within
 * +-0x1000 whose hash is the 13.0.4 one, if there is exactly one, is the address in this build (code moved by at most
 * +0x5b0 on 13.0.5, -0x400..+0x250 on 13.0.2). The masking must stay the same as ga_sigs.py's. SSBU_GA_CHECK=1 checks every table entry against the search. */
static const struct { uint32_t a; uint8_t back, n; uint64_t h; } g_ga_sig[] = {
#include "ga_sig_13_0_4.inc"
};
static volatile LONG g_image_ready;                 /* main.elf's bytes are in the image (ga_find reads its code) */
static uint32_t ga_mask(uint32_t w, uint32_t *adrp) {
    if ((w & 0x9f000000u) == 0x90000000u) { *adrp |= 1u << (w & 31); return w & 0x9f00001fu; }     /* ADRP */
    if ((w & 0x9f000000u) == 0x10000000u) return w & 0x9f00001fu;                                 /* ADR */
    if ((w & 0x7c000000u) == 0x14000000u) return w & 0xfc000000u;                                 /* B, BL */
    if ((w & 0xff000010u) == 0x54000000u) return w & 0xff00001fu;                                 /* B.cond */
    if ((w & 0x7e000000u) == 0x34000000u) return w & 0xff00001fu;                                 /* CBZ, CBNZ */
    if ((w & 0x7e000000u) == 0x36000000u) return w & 0xfff8001fu;                                 /* TBZ, TBNZ */
    if ((w & 0x3b000000u) == 0x18000000u) return w & 0xff00001fu;                                 /* LDR (literal) */
    if ((*adrp >> ((w >> 5) & 31)) & 1u) {
        if ((w & 0x7f800000u) == 0x11000000u) return w & ~0x003ffc00u;                            /* ADD (immediate) on an ADRP register */
        if ((w & 0x3b000000u) == 0x39000000u) return w & ~0x003ffc00u;                            /* LDR / STR (unsigned offset) on one */
    }
    return w;
}
static uint64_t ga_hash(uint64_t at, int n) {
    uint64_t h = 0xcbf29ce484222325ull; uint32_t adrp = 0;
    for (int i = 0; i < n; i++) {
        uint32_t m = ga_mask(*(volatile uint32_t *)(uintptr_t)(GUEST_BASE + at + 4ull * (unsigned)i), &adrp);
        for (int k = 0; k < 4; k++) h = (h ^ ((m >> (8 * k)) & 0xffu)) * 0x100000001b3ull;
    }
    return h;
}
/* the offset in this build of 13.0.4 code offset o found by its code, or -1 (no fingerprint, or no place or more than one) */
static int64_t ga_find(uint64_t o) {
    int lo = 0, hi = (int)(sizeof g_ga_sig / sizeof g_ga_sig[0]) - 1, k = -1;
    while (lo <= hi) { int mid = (lo + hi) / 2; if (g_ga_sig[mid].a == o) { k = mid; break; } if (g_ga_sig[mid].a < o) lo = mid + 1; else hi = mid - 1; }
    if (k < 0) return -1;
    while (!g_image_ready) Sleep(1);                /* (a constructor's thread between load_layout and the image read) */
    int64_t s0 = (int64_t)o - 4 * (int64_t)g_ga_sig[k].back, found = -1; int hits = 0;
    for (int64_t d = -0x1000; d <= 0x1000; d += 4) {
        int64_t at = s0 + d;
        if (at < 0 || (uint64_t)at + 4ull * g_ga_sig[k].n > g_main.text_size) continue;
        if (ga_hash((uint64_t)at, g_ga_sig[k].n) == g_ga_sig[k].h) { hits++; found = (int64_t)o + d; }
    }
    return hits == 1 ? found : -1;
}
static struct { uint64_t o, r; } g_ga_found[256]; static volatile LONG g_ga_nfound, g_ga_lock;

uint64_t ga(uint64_t a) {
    if (g_game_build < 0) { printf("\nGA: game address %llx asked for before main.elf was read: stopping\n", (unsigned long long)a); report_and_exit(8); }
    if (g_game_build == GAME_13_0_4 || a < GUEST_BASE || a >= GUEST_BASE + IMAGE_SIZE) return a;
    const GameBuild *b = &g_builds[g_game_build];
    uint64_t o = a - GUEST_BASE;
    if (o >= 0x4f16000) return a + (uint64_t)b->data_delta;       /* 13.0.4's data and bss */
    if (o >= 0x39c8000) {                                           /* 13.0.4's read-only data */
        if (!b->ro) return a + (uint64_t)b->ro_delta;
        int64_t r = ga_lookup(b->ro, b->nro, o);
        if (r >= 0) return GUEST_BASE + (uint64_t)r;
        printf("\nGA: the 13.0.4 read-only data address %llx has no %s counterpart in hostrt.c (g_ro_%s): stopping\n", (unsigned long long)a, b->name, b->name);
        report_and_exit(8);
    }
    int64_t t = ga_lookup(b->code, b->ncode, o);
    if (t >= 0) return GUEST_BASE + (uint64_t)t;
    for (LONG i = 0; i < g_ga_nfound; i++) if (g_ga_found[i].o == o) return GUEST_BASE + g_ga_found[i].r;
    int64_t r = ga_find(o);
    if (r >= 0) {
        while (InterlockedExchange(&g_ga_lock, 1)) Sleep(0);
        LONG n = g_ga_nfound;
        if (n < (LONG)(sizeof g_ga_found / sizeof g_ga_found[0])) { g_ga_found[n].o = o; g_ga_found[n].r = (uint64_t)r; InterlockedExchange(&g_ga_nfound, n + 1); }
        InterlockedExchange(&g_ga_lock, 0);
        printf("GA: 13.0.4 code address %llx is not in the %s table: found on %s by its code at %llx (%+lld)\n", (unsigned long long)a, b->name, b->name,
               (unsigned long long)(GUEST_BASE + (uint64_t)r), (long long)r - (long long)o);
        return GUEST_BASE + (uint64_t)r;
    }
    printf("\nGA: the 13.0.4 code address %llx has no %s counterpart in hostrt.c (its g_code_ table) and its code was not found: stopping\n", (unsigned long long)a, b->name);
    report_and_exit(8);
    return a;
}
/* (online_penalty.c) ga_code_check(GA(a)): 1 = the code at that address of the build that runs has the 13.0.4 fingerprint of a
 * (ga_sig_13_0_4.inc), 0 = it has not, -1 = no fingerprint (or not an address GA() gave). For a hook that replaces a game
 * function: checked once before it is installed, so an entry of a build's table that was not checked on that build's dump
 * (13.0.2) leaves the game as it is instead of hooking the wrong code. */
int ga_code_check(uint64_t r) {
    if (g_game_build < 0 || r < GUEST_BASE) return -1;
    uint64_t ro = r - GUEST_BASE, o = ro;
    if (g_game_build != GAME_13_0_4) {               /* (the 13.0.4 address GA() turned into r: its table entry or the search) */
        const GameBuild *b = &g_builds[g_game_build]; int got = 0;
        for (size_t i = 0; i < b->ncode && !got; i++) if (b->code[i][1] == ro) { o = b->code[i][0]; got = 1; }
        for (LONG i = 0; i < g_ga_nfound && !got; i++) if (g_ga_found[i].r == ro) { o = g_ga_found[i].o; got = 1; }
        if (!got) return -1;
    }
    int lo = 0, hi = (int)(sizeof g_ga_sig / sizeof g_ga_sig[0]) - 1, k = -1;
    while (lo <= hi) { int mid = (lo + hi) / 2; if (g_ga_sig[mid].a == o) { k = mid; break; } if (g_ga_sig[mid].a < o) lo = mid + 1; else hi = mid - 1; }
    if (k < 0) return -1;
    while (!g_image_ready) Sleep(1);
    int64_t at = (int64_t)ro - 4 * (int64_t)g_ga_sig[k].back;
    if (at < 0 || (uint64_t)at + 4ull * g_ga_sig[k].n > g_main.text_size) return 0;
    return ga_hash((uint64_t)at, g_ga_sig[k].n) == g_ga_sig[k].h;
}
/* (issue #6, 2026-11-09) Run-ahead (r1_state.c) and the online rollback (rb_net.c) save and restore the whole game state at
 * places of the main loop found and tested on 13.0.4. On 13.0.5 a player's run-ahead crashed a few seconds into every fight
 * (render thread, nu::GraphicsDevice::Update: the game's own free on a broken cache, the same place 13.0.4 crashed at
 * when re-run passes skipped job groups they need), and 13.0.5 has never been tested here (no 13.0.5 dump). So on 13.0.5
 * both stay off and the player is told (menu.cpp, competitive.c, the launcher); offline play is the same as before.
 * SSBU_R1_1305=1: run-ahead and rollback on 13.0.5 as before (tests). On 13.0.4 this answers 0 and nothing changes. */
#ifdef __APPLE__
/* macOS: rollback and run-ahead are new here and stay off unless SSBU_RB=1 asks for them */
const char *const g_rb_1305_text = "Rollback is still off on macOS (SSBU_RB=1 turns it on).";
#elif !defined(_WIN32)
/* Linux: the same, until its tests with rollback are done */
const char *const g_rb_1305_text = "Rollback is still off on Linux (SSBU_RB=1 turns it on).";
#else
const char *const g_rb_1305_text = "Online matches with rollback are not supported on game update 13.0.5 yet.";
#endif
int game_rb_blocked(void) {
#ifndef _WIN32
    static int on = -1;
    if (on < 0) { const char *m = getenv("SSBU_RB"); on = m && m[0] == '1'; }
    if (!on) return 1;
#endif
    static volatile LONG b = -1;
    if (b >= 0) return b;
    if (g_game_build < 0) return 0;                     /* (not known yet: asked again later) */
    const char *e = getenv("SSBU_R1_1305"), *t = getenv("SSBU_R1_1305_TEST");      /* (TEST ONLY: on 13.0.4, as if it were 13.0.5 here) */
    int is5 = g_game_build == GAME_13_0_5 || (t && t[0] == '1');
    /* (2026-11-09, with a 13.0.5 dump) default ON again: the main loop is the same code at +0x5b0 (call sites, save point,
     * H1, the skipped kicks checked), run-ahead ran 2985 speculative passes clean on 13.0.5 and a 13.0.5 room pair with
     * rollback was IDENTICAL; the online rollback had stopped at start on a missing table entry (937476a). The player's
     * crash was not reproduced; plain run-ahead now has the retainer fixes of the rollback too (r1_state.c ra_init).
     * SSBU_R1_1305=0: off on 13.0.5 as in ea22712 (popup, menu notes, launcher text). */
    int v = is5 && e && e[0] == '0';
    if (InterlockedCompareExchange(&b, v, -1) == -1 && is5) {
        printf("r1: game update 13.0.5: run-ahead and online rollback %s (SSBU_R1_1305=%s)\n", v ? "OFF (SSBU_R1_1305=0)" : "ON as on 13.0.4", e ? e : "not set");
        fflush(stdout);
    }
    return b;
}
/* (cross-version, docs/VERSIONS.md) the game builds that play online together as if they were one version: their data.arc
 * (every fighter, stage and rule file), read-only data and data are the same apart from addresses that moved; only
 * main's code differs (13.0.5: the handling of invalid data received online). The lobby sees them as one build
 * (net_relay.c: build id "...-13.0.x") and the rollback handshake accepts the other one (rb_net.c hs_check).
 * SSBU_XVER=0: each build plays only with itself, as before (build id "...-13.0.2" / "...-13.0.4" / "...-13.0.5"). */
const char *game_build_label(int b) { return b >= 0 && b < (int)N_(g_builds) ? g_builds[b].name : "unknown"; }
/* 13.0.2 too (its data.arc differs from 13.0.4's in 19 files: 18 item / Poke Ball Pokemon animations whose only change is
 * the encoding of one-frame material / visibility tracks, and one colour value; main's code in version constants and the
 * network library). SSBU_XVER_1302=0: 13.0.2 plays only with itself. */
static int xver_member(int b) {
    static int no1302 = -1;
    if (no1302 < 0) { const char *e = getenv("SSBU_XVER_1302"); no1302 = e && e[0] == '0'; }
    return b == GAME_13_0_4 || b == GAME_13_0_5 || (b == GAME_13_0_2 && !no1302);
}
int game_xver(void) {                                   /* 1 = this game plays with the other builds of its family */
    static volatile LONG x = -1;
    if (x >= 0) return x;
    if (g_game_build < 0) return 0;                     /* (not known yet: asked again later) */
    const char *e = getenv("SSBU_XVER");
    int v = xver_member(g_game_build) && !(e && e[0] == '0');
    if (InterlockedCompareExchange(&x, v, -1) == -1) {
        printf("xver: game update %s: online play with %s (SSBU_XVER=%s)\n", game_build_label(g_game_build),
               v ? (xver_member(GAME_13_0_2) ? "13.0.2, 13.0.4 and 13.0.5 as one version" : "13.0.4 and 13.0.5 as one version") : "the same game update only", e ? e : "not set");
        fflush(stdout);
    }
    return x;
}
int game_xver_with(int other) {                         /* 1 = a game of build other can play an online match with this one */
    return other == g_game_build || (game_xver() && xver_member(other));
}
/* SSBU_GA_CHECK=1 on 13.0.5 / 13.0.2: every entry of the build's code table against the search by code (does the search
 * find the places the table was checked for? a tester's game.log answers it before trusting it for the addresses not in
 * the table) */
static void ga_check_table(void) {
    const GameBuild *b = &g_builds[g_game_build];
    int same = 0, other = 0, none = 0;
    for (size_t i = 0; i < b->ncode; i++) {
        int64_t r = ga_find(b->code[i][0]);
        if (r < 0) none++;
        else if ((uint64_t)r == b->code[i][1]) same++;
        else { other++; printf("GA check: %llx: table %llx, by its code %llx\n", (unsigned long long)b->code[i][0], (unsigned long long)b->code[i][1], (unsigned long long)r); }
    }
    printf("GA check (%s): %d table entries found at the same place by their code, %d at another, %d not found\n", b->name, same, other, none);
}
/* main.elf's program headers (before the image is read) and the build */
static void load_layout(FILE *f, const char *elf) {
    uint8_t eh[64], ph[56];
    uint64_t load[3][3] = {{0}};                        /* vaddr, filesz, memsz of the PT_LOADs in order */
    int n = 0;
    if (fread(eh, 1, sizeof eh, f) != sizeof eh || memcmp(eh, "\x7f" "ELF", 4)) { fprintf(stderr, "%s is not an ELF file\n", elf); exit(1); }
    uint64_t phoff; uint16_t phnum;
    memcpy(&phoff, eh + 0x20, 8); memcpy(&phnum, eh + 0x38, 2);
    for (int i = 0; i < phnum; i++) {
        uint32_t type;
        fseek(f, (long)(phoff + (uint64_t)i * 56), SEEK_SET);
        if (fread(ph, 1, sizeof ph, f) != sizeof ph) break;
        memcpy(&type, ph, 4);
        if (type == 1 && n < 3) { memcpy(&load[n][0], ph + 16, 8); memcpy(&load[n][1], ph + 32, 8); memcpy(&load[n][2], ph + 40, 8); n++; }
    }
    if (n != 3) { fprintf(stderr, "%s: %d PT_LOAD segments, 3 expected (convert the dump with tools/extract/nso2elf.py)\n", elf, n); exit(1); }
    g_main.text_size = load[0][1]; g_main.ro_start = load[1][0]; g_main.data_start = load[2][0]; g_main.file_image = load[2][0] + load[2][1];
    for (int i = 0; i < (int)N_(g_builds); i++) if (g_main.text_size == g_builds[i].text_size) g_game_build = i;
    if (g_game_build < 0) { fprintf(stderr, "%s: code size %#llx is not a build this runtime knows (13.0.2: 0x39c7a90, 13.0.4: 0x39c7e90, 13.0.5: 0x39c8440)\n", elf, (unsigned long long)g_main.text_size); exit(1); }
    if (load[2][0] + load[2][2] > IMAGE_SIZE) { fprintf(stderr, "%s: the image (%#llx bytes with bss) does not fit IMAGE_SIZE\n", elf, (unsigned long long)(load[2][0] + load[2][2])); exit(1); }
}
/* the dynamic section, from the image in memory: MOD0 at text + 4 gives its offset */
static void load_dynamic(void) {
    uint64_t mod0 = rd32(GUEST_BASE + 4), d = mod0 + (uint64_t)(int64_t)(int32_t)rd32(GUEST_BASE + mod0 + 4);
    for (int i = 0; i < 4096; i++, d += 16) {
        int64_t tag = (int64_t)rd64(GUEST_BASE + d); uint64_t v = rd64(GUEST_BASE + d + 8);
        if (tag == 0) break;
        if (tag == 7) g_main.rela = v; else if (tag == 8) g_main.relasz = v; else if (tag == 23) g_main.jmprel = v; else if (tag == 2) g_main.pltrelsz = v;
        else if (tag == 6) g_main.symtab = v; else if (tag == 5) g_main.strtab = v; else if (tag == 25) g_main.init_array = v; else if (tag == 27) g_main.init_arraysz = v;
    }
    printf("main: build %s, text %#llx, data at %#llx, RELA %#llx / %#llx, JMPREL %#llx / %#llx, SYMTAB %#llx, INIT_ARRAY %#llx / %#llx\n",
           game_build_name(), (unsigned long long)g_main.text_size, (unsigned long long)g_main.data_start,
           (unsigned long long)g_main.rela, (unsigned long long)g_main.relasz, (unsigned long long)g_main.jmprel, (unsigned long long)g_main.pltrelsz,
           (unsigned long long)g_main.symtab, (unsigned long long)g_main.init_array, (unsigned long long)g_main.init_arraysz);
}

static ImportFn *g_handlers;
static unsigned long long *g_import_calls;
static int *g_import_order, g_import_order_count;
static FILE *g_trace;
static unsigned long long g_trace_seq;
static FnEntry *g_by_host;                 /* fn_table sorted by host code address */
void sdk_dispatch(Ctx *c, uint64_t addr);          /* sdklift_rt.c: code lifted from sdk.elf at 0x75xxxxxxxx */
int nro_call_indirect(Ctx *c, uint64_t addr);      /* nnro.c: run-time modules at 0x72xxxxxxxx */
uint64_t nro_guest_function_of(uint64_t rip);

void trace_printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (g_trace) { vfprintf(g_trace, fmt, ap); fflush(g_trace); }
    va_end(ap);
}

/* ---------------------------------------------------------------- lookup */
/* P3: guest address -> lifted function through a hash table built in runtime_init (open addressing, load below 1/2);
 * before that, and as the reference, the binary search over fn_table (sorted by address). Same answer either way. */
static struct { uint64_t addr; void (*fn)(Ctx *); } *g_fn_hash;
static unsigned g_fn_mask;
static uintptr_t g_fn_l1_base;
static inline unsigned fn_hash(uint64_t addr) { return (unsigned)(((addr >> 2) * 0x9E3779B97F4A7C15ULL) >> 40); }
static void fn_hash_build(void) {
    unsigned size = 1024;
    while (size < (unsigned)fn_table_count * 2u) size <<= 1;
    g_fn_hash = calloc(size, sizeof *g_fn_hash);
    for (int i = 0; i < fn_table_count; i++) {
        unsigned h = fn_hash(fn_table[i].addr) & (size - 1);
        while (g_fn_hash[h].addr) h = (h + 1) & (size - 1);
        g_fn_hash[h].addr = fn_table[i].addr; g_fn_hash[h].fn = fn_table[i].fn;
    }
    g_fn_l1_base = (uintptr_t)-1;
    for (int i = 0; i < fn_table_count; i++) if ((uintptr_t)fn_table[i].fn < g_fn_l1_base) g_fn_l1_base = (uintptr_t)fn_table[i].fn;
    g_fn_mask = size - 1;
}
/* (rollback 8 ms) a small cache in front of the big table: one word per entry, read and written whole, so threads need no lock: (addr >> 2)
 * low 30 bits above, the function's offset in the game DLL + 1 below (the function address itself: the table's slot is a cache miss too) */
#define FN_L1 8192u
static volatile uint64_t g_fn_l1[FN_L1];
static void (*lookup_guest(uint64_t addr))(Ctx *) {
    if (g_fn_mask) {
        uint64_t tag = (addr >> 2) & 0x3fffffffu;
        unsigned l1 = (unsigned)((addr >> 2) ^ (addr >> 15)) & (FN_L1 - 1); uint64_t e = g_fn_l1[l1];
        if ((e >> 32) == tag && (uint32_t)e) return (void (*)(Ctx *))(g_fn_l1_base + (uint32_t)e - 1);
        for (unsigned h = fn_hash(addr) & g_fn_mask;; h = (h + 1) & g_fn_mask) {
            if (g_fn_hash[h].addr == addr) {
                uintptr_t off = (uintptr_t)g_fn_hash[h].fn - g_fn_l1_base;
                if (addr >= 0x7100000000ULL && addr < 0x7100000000ULL + (1ULL << 32) && off < 0xfffffff0u) g_fn_l1[l1] = (tag << 32) | (uint64_t)(off + 1);
                return g_fn_hash[h].fn;
            }
            if (!g_fn_hash[h].addr) return NULL;
        }
    }
    int lo = 0, hi = fn_table_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (fn_table[mid].addr == addr) return fn_table[mid].fn;
        if (fn_table[mid].addr < addr) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

static int cmp_host(const void *a, const void *b) {
    uintptr_t x = (uintptr_t)((const FnEntry *)a)->fn, y = (uintptr_t)((const FnEntry *)b)->fn;
    return x < y ? -1 : x > y;
}

/* Guest function whose host code contains `rip`, or 0. */
uint64_t guest_function_of(uint64_t rip) {
    int lo = 0, hi = fn_table_count - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if ((uintptr_t)g_by_host[mid].fn <= rip) { best = mid; lo = mid + 1; } else hi = mid - 1;
    }
    if (best < 0 || rip - (uintptr_t)g_by_host[best].fn > 0x400000) return nro_guest_function_of(rip);
    return g_by_host[best].addr;
}
/* (rb-8ms round 8, TEST: SSBU_PMCMARK, r1_ring.c) the lifted functions by host address, "F <host address> <guest address>" */
void fn_table_dump(FILE *f) {
    for (int i = 0; i < fn_table_count; i++) fprintf(f, "F %llx %llx\n", (unsigned long long)(uintptr_t)g_by_host[i].fn, (unsigned long long)g_by_host[i].addr);
    if (g_handlers) for (int i = 0; i < dyn_sym_count; i++)          /* the import handlers ("H <host address> <name>": lifted SDK code has no table entry) */
        if (g_handlers[i]) fprintf(f, "H %llx %s\n", (unsigned long long)(uintptr_t)g_handlers[i], dyn_syms[i].name);
    { void sdk_fn_dump(FILE *f); sdk_fn_dump(f); }      /* (round 5) "S <host> <sdk guest> <name>": the lifted SDK, which has no table entry */
}

/* ---------------------------------------------------------------- host functions handed to the guest
 * Function pointers the guest obtains at run time (for example through nvnBootstrapLoader) are
 * placeholder addresses in their own range; calling one runs the registered host handler. */
typedef struct { char name[72]; ImportFn fn; volatile LONG64 calls; LONG64 first; void (*fnu)(Ctx *, void *); void *user; } HostFn;
#define MAX_HOSTFN 16384
static HostFn g_hostfn[MAX_HOSTFN];
static volatile LONG g_hostfn_count;
static volatile LONG64 g_hostfn_seq;
static SRWLOCK g_hostfn_lock = SRWLOCK_INIT;
static __declspec(thread) int t_hostfn;

/* (round 14 of the game optimisation) NAME INDEXES. The lookups by name of the start-up (import_lookup, import_data,
 * import_set_address, register_imports, main_export: main's ~7100 dynamic symbols; sdk_symbol: the SDK's ~22500 symbols;
 * hostfn_address: the run-time host functions) scanned their whole list with strcmp on every call: ~0.25 s of the main thread
 * at boot (round 13: strcmp 125 ms, the scans' own loops). Each list now has a hash table built once, which gives the same
 * answer by construction: the FIRST entry of a name, and for the calls that set every entry of a name, all of them in the same
 * order. SSBU_SYMIDX=0: the old scans. SSBU_SYMIDX_CHECK=1 (test): each table is compared with the old scan for every name it
 * holds (and for a near name: the name less its last character) when it is built, and every lookup of the run is made both ways;
 * a mismatch prints a line, and audit_startup prints the totals ("symidx: ..."). */
unsigned symidx_hash(const char *s) { unsigned h = 2166136261u; while (*s) h = (h ^ (unsigned char)*s++) * 16777619u; return h; }
int symidx_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_SYMIDX"); v = !(e && e[0] == '0'); } return v; }
int symidx_check_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_SYMIDX_CHECK"); v = e && e[0] && e[0] != '0'; } return v; }
static volatile LONG64 g_symidx_compared, g_symidx_bad;
void symidx_compare(const char *what, const char *name, long long got, long long want) {
    InterlockedIncrement64(&g_symidx_compared);
    if (got == want) return;
    if (InterlockedIncrement64(&g_symidx_bad) <= 50) printf("symidx: MISMATCH (%s) \"%s\": index %lld, scan %lld\n", what, name, got, want);
}
#define HFX_SLOTS (2 * MAX_HOSTFN)
static int g_hfx[HFX_SLOTS];                       /* 1 + index of the first host function of a name, 0 = free slot */
static int hfx_find(const char *name, unsigned *slot) {    /* under g_hostfn_lock */
    for (unsigned h = symidx_hash(name) & (HFX_SLOTS - 1);; h = (h + 1) & (HFX_SLOTS - 1)) {
        int k = g_hfx[h];
        if (!k) { if (slot) *slot = h; return -1; }
        if (strcmp(g_hostfn[k - 1].name, name) == 0) return k - 1;
    }
}
static void hfx_add(int i) {                       /* entry i was just appended: it is the first of its (stored) name unless one is already there */
    unsigned slot;
    if (symidx_on() && hfx_find(g_hostfn[i].name, &slot) < 0) g_hfx[slot] = i + 1;
}

static void audit_hostfn(const char *name, ImportFn fn);
static int audit_path_hostfn(const char *name);
static void audit_path_hit(const char *list, const char *name, uint64_t from);
static void audit_exit_counts(void);
uint64_t hostfn_address(const char *name, ImportFn fn) {
    AcquireSRWLockExclusive(&g_hostfn_lock);
    int i, fresh = 0;
    if (symidx_on()) {
        i = hfx_find(name, NULL);
        if (symidx_check_on()) {
            int l;
            for (l = 0; l < g_hostfn_count; l++) if (strcmp(g_hostfn[l].name, name) == 0) break;
            symidx_compare("host function", name, i, l < g_hostfn_count ? l : -1);
        }
        if (i < 0) i = g_hostfn_count;
    } else for (i = 0; i < g_hostfn_count; i++) if (strcmp(g_hostfn[i].name, name) == 0) break;
    if (i == g_hostfn_count && i < MAX_HOSTFN) {
        strncpy(g_hostfn[i].name, name, sizeof g_hostfn[i].name - 1);
        g_hostfn[i].fn = fn;
        g_hostfn_count = i + 1;
        hfx_add(i);
        fresh = 1;
    }
    ReleaseSRWLockExclusive(&g_hostfn_lock);
    if (fresh) audit_hostfn(name, fn);
    return HOSTFN_BASE + (uint64_t)i * 16;
}
/* A host function with a user word (skyline.c: the `orig` trampolines and inline-hook callbacks handed to plugins): every call
 * makes a new entry, names need not be unique. */
uint64_t hostfn_closure(const char *name, void (*fn)(Ctx *, void *), void *user) {
    AcquireSRWLockExclusive(&g_hostfn_lock);
    int i = g_hostfn_count;
    if (i < MAX_HOSTFN) {
        strncpy(g_hostfn[i].name, name, sizeof g_hostfn[i].name - 1);
        g_hostfn[i].fnu = fn; g_hostfn[i].user = user;
        g_hostfn_count = i + 1;
        hfx_add(i);
    }
    ReleaseSRWLockExclusive(&g_hostfn_lock);
    if (i >= MAX_HOSTFN) guest_trap("hostfn_closure: table full", 0);
    return HOSTFN_BASE + (uint64_t)i * 16;
}
/* skyline.c, with plugins: the placeholder addresses of the run-time host functions become readable (zeros), as code is on
 * the console. HDR reads one of them as data: lib::L2CValue::as_integer (13.0.4: 0x7103734b80) on a Skyline "orig"
 * address, which here is such a placeholder (0x7400004220, run-time host function 1058 in that install). On the console
 * the address is code: the read gives instruction words, which are no L2CValue type (2, 3, 7), and the result is 0; here
 * the range was unmapped and the game died with an access violation every few minutes of play (nine crashes in one
 * afternoon, any fighters, always that read). Zeros read as type 0: also 0. Writes still fault, as on the console's code
 * pages. */
void hostfn_placeholders_readable(void) {
    if (!VirtualAlloc((void *)HOSTFN_BASE, (SIZE_T)MAX_HOSTFN * 16, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY))
        printf("hostrt: the host function placeholders could not be mapped readable (error %lu)\n", GetLastError());
}
const char *hostfn_current_name(void) { return g_hostfn[t_hostfn].name; }
unsigned long long hostfn_current_calls(void) { return (unsigned long long)g_hostfn[t_hostfn].calls; }

void print_hostfn_summary(FILE *out) {
    int n = g_hostfn_count, used = 0;
    int *order = malloc(sizeof(int) * (size_t)(n + 1));
    for (int i = 0; i < n; i++) if (g_hostfn[i].calls) order[used++] = i;
    for (int i = 1; i < used; i++)
        for (int j = i; j > 0 && g_hostfn[order[j]].first < g_hostfn[order[j - 1]].first; j--) { int t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
    fprintf(out, "\nrun-time host functions: %d handed out, %d called, in order of first call:\n", n, used);
    for (int i = 0; i < used; i++) fprintf(out, "  %8lld  %s\n", (long long)g_hostfn[order[i]].calls, g_hostfn[order[i]].name);
    free(order);
}

/* Called on every failed exclusive store; reports a loop that never succeeds. */
void stx_diag(Ctx *c, uint64_t a, uint64_t expected, uint64_t seen, uint64_t v, int bits) {
    if (++c->ex_fail == 1000 || c->ex_fail == 100000) {
        printf("STXR failing %llu times in f_%llx: addr=%llx expected=%llx seen=%llx new=%llx (%s%d)\n",
               (unsigned long long)c->ex_fail, (unsigned long long)c->fn, (unsigned long long)a, (unsigned long long)expected,
               (unsigned long long)seen, (unsigned long long)v, bits < 0 ? "monitor lost, " : "", bits < 0 ? -bits : bits);
        trace_printf("STXR failing %llu times in f_%llx: addr=%llx expected=%llx seen=%llx new=%llx\n",
                     (unsigned long long)c->ex_fail, (unsigned long long)c->fn, (unsigned long long)a, (unsigned long long)expected,
                     (unsigned long long)seen, (unsigned long long)v);
    }
}

/* Debug aid: SSBU_ICALLS=<start s>,<dur s> records every distinct (indirect call target, return address, context)
 * seen in that window with a count and the first x0..x2; icall_dump() prints them (boot.c, at the time limit). */
#define ICALL_MAX 16384
static struct { uint64_t target, lr, ctx, x0, x1, x2; long long n; } g_icall[ICALL_MAX];
static volatile LONG g_icall_lock;
static int g_icall_mode = -1;
static ULONGLONG g_icall_start, g_icall_end;
static unsigned long long g_poke_fn, g_poke_off;
static unsigned g_poke_val;
static void icall_record(Ctx *c, uint64_t addr) {
    if (g_icall_mode < 0) {
        int s = 0, d = 0;
        const char *e = getenv("SSBU_ICALLS");
        g_icall_mode = e && sscanf(e, "%d,%d", &s, &d) == 2 && d > 0;
        g_icall_start = GetTickCount64() + (ULONGLONG)s * 1000;
        g_icall_end = g_icall_start + (ULONGLONG)d * 1000;
        /* Experiment only (changes game DATA, never use for normal runs): SSBU_EXPERIMENT_POKE=<fn hex>:<off hex>=<byte hex>
         * writes that byte at x0+off each time fn is called indirectly. */
        e = getenv("SSBU_EXPERIMENT_POKE");
        if (e && sscanf(e, "%llx:%llx=%x", &g_poke_fn, &g_poke_off, &g_poke_val) == 3) { if (!g_icall_mode) g_icall_mode = 2; }
        else g_poke_fn = 0;
    }
    if (g_poke_fn && addr == g_poke_fn && rd8(c->x[0] + g_poke_off) != (uint8_t)g_poke_val) {
        printf("[poke] f_%llx: byte at x0+0x%llx (%llx) %02x -> %02x\n", g_poke_fn, g_poke_off, (unsigned long long)(c->x[0] + g_poke_off),
               rd8(c->x[0] + g_poke_off), g_poke_val);
        wr8(c->x[0] + g_poke_off, (uint8_t)g_poke_val);
    }
    if (g_icall_mode != 1) return;
    ULONGLONG now = GetTickCount64();
    if (now < g_icall_start || now > g_icall_end) return;
    uint64_t lr = c->x[30], key = addr * 31 + lr * 7 + (uint64_t)(uintptr_t)c;
    unsigned h = (unsigned)((key >> 2) * 2654435761u) % ICALL_MAX;
    while (InterlockedCompareExchange(&g_icall_lock, 1, 0)) YieldProcessor();
    for (int probe = 0; probe < ICALL_MAX; probe++, h = (h + 1) % ICALL_MAX) {
        if (g_icall[h].target == addr && g_icall[h].lr == lr && g_icall[h].ctx == (uint64_t)(uintptr_t)c) { g_icall[h].n++; break; }
        if (!g_icall[h].target) {
            g_icall[h].target = addr; g_icall[h].lr = lr; g_icall[h].ctx = (uint64_t)(uintptr_t)c;
            g_icall[h].x0 = c->x[0]; g_icall[h].x1 = c->x[1]; g_icall[h].x2 = c->x[2]; g_icall[h].n = 1;
            break;
        }
    }
    g_icall_lock = 0;
}
/* SSBU_ICALLS_STEP=<step>,<dur s> (nnhid.c): the window opens when the input sequence reaches that step instead */
void icall_arm(int seconds) {
    if (g_icall_mode < 0) { Ctx dummy; memset(&dummy, 0, sizeof dummy); icall_record(&dummy, 0); }
    g_icall_start = GetTickCount64(); g_icall_end = g_icall_start + (ULONGLONG)seconds * 1000; g_icall_mode = 1;
    printf("[icall] window armed for %d s\n", seconds); fflush(stdout);
}
uint64_t icall_first_x0(uint64_t target) {
    for (int i = 0; i < ICALL_MAX; i++) if (g_icall[i].target == target) return g_icall[i].x0;
    return 0;
}
void icall_dump(FILE *out, uint64_t main_ctx) {
    if (g_icall_mode <= 0) return;
    fprintf(out, "\n[icall] indirect calls seen in the window (M = main thread)\n");
    for (int i = 0; i < ICALL_MAX; i++)
        if (g_icall[i].target)
            fprintf(out, "[icall] %c f_%llx lr=%llx n=%lld x0=%llx x1=%llx x2=%llx\n", g_icall[i].ctx == main_ctx ? 'M' : '-',
                    (unsigned long long)g_icall[i].target, (unsigned long long)g_icall[i].lr, g_icall[i].n,
                    (unsigned long long)g_icall[i].x0, (unsigned long long)g_icall[i].x1, (unsigned long long)g_icall[i].x2);
}

void call_indirect(Ctx *c, uint64_t addr) {
    if (g_icall_mode) icall_record(c, addr);
    if (addr - GUEST_BASE < IMAGE_SIZE) {            /* P3: the common case first (a function of main); the ranges tested below do not overlap it */
        void (*fn)(Ctx *) = lookup_guest(addr);
        if (!fn) guest_trap("indirect call to an address that is not a known function", addr);
        fn(c);
        return;
    }
    if (addr >= HOSTFN_BASE && addr < HOSTFN_BASE + (uint64_t)g_hostfn_count * 16) {
        int i = (int)((addr - HOSTFN_BASE) / 16);
        if (InterlockedIncrement64(&g_hostfn[i].calls) == 1) {
            g_hostfn[i].first = InterlockedIncrement64(&g_hostfn_seq);
            if (audit_path_hostfn(g_hostfn[i].name)) audit_path_hit("run-time host function", g_hostfn[i].name, c->x[30] - 4);
        }
        t_hostfn = i;
        const char *saved_name = c->in_import;
        uint64_t saved_from = c->import_from;
        c->in_import = g_hostfn[i].name;             /* so thread dumps can name the host function */
        c->import_from = c->x[30] - 4;
        if (g_hostfn[i].fnu) g_hostfn[i].fnu(c, g_hostfn[i].user); else g_hostfn[i].fn(c);
        c->in_import = saved_name;
        c->import_from = saved_from;
        return;
    }
    if (addr >= IMPORT_BASE && addr < IMPORT_BASE + (uint64_t)dyn_sym_count * IMPORT_SLOT) {
        host_import(c, (int)((addr - IMPORT_BASE) / IMPORT_SLOT));
        return;
    }
    if (nro_call_indirect(c, addr)) return;          /* a function of a run-time module (nnro.c) */
    if (addr >= 0x7500000000ULL && addr < 0x7500cfb000ULL) { sdk_dispatch(c, addr); return; }   /* lifted SDK code (sdklift_rt.c), e.g. a vtable entry of an SDK object */
    void (*fn)(Ctx *) = lookup_guest(addr);
    if (!fn) guest_trap("indirect call to an address that is not a known function", addr);
    fn(c);
}

/* Register context of the guest code running on this host thread, for crash reports. */
static __declspec(thread) Ctx *t_cur_ctx;
/* not inlined: the guest call can switch fibers and resume on another host thread, and a thread variable's address
 * kept across it would be the old thread's (os_threads.c, fiber_cur) */
static __attribute__((noinline)) void set_cur_ctx(Ctx *c) { __asm__ volatile("" ::: "memory"); t_cur_ctx = c; }
Ctx *hostrt_cur_ctx(void) { return t_cur_ctx; }      /* TEST ONLY readers: nvn_vk_wd.c SSBU_HWWATCH */

void call_guest(Ctx *c, uint64_t addr) {
    Ctx *saved = t_cur_ctx;
    set_cur_ctx(c);
    call_indirect(c, addr);
    set_cur_ctx(saved);
}

static void dump_guest_registers(void) {
    Ctx *c = t_cur_ctx;
    if (!c) return;
    printf("last guest function entered: f_%llx\n", (unsigned long long)c->fn);
    printf("guest registers:\n");
    for (int i = 0; i < 31; i++)
        printf("  x%-2d %016llx%s", i, (unsigned long long)c->x[i], i % 3 == 2 ? "\n" : "");
    printf("  sp  %016llx\n", (unsigned long long)c->x[31]);
}

/* ---------------------------------------------------------------- imports */
/* Handlers for names main does not import: kept for the plugins (nnro.c resolve), which import SDK functions the game
 * itself never calls (pthread_*, nn::web, nn::ro::LookupSymbol ...). Later registrations replace earlier ones, as for main. */
#define EXTRA_CAP 4096u
static struct { const char *name; ImportFn fn; } g_extra[EXTRA_CAP];
static unsigned extra_hash(const char *s) { unsigned h = 2166136261u; while (*s) h = (h ^ (unsigned char)*s++) * 16777619u; return h; }
static unsigned g_extra_n;
static void extra_add(const char *name, ImportFn fn) {
    unsigned i = extra_hash(name) & (EXTRA_CAP - 1);
    while (g_extra[i].name && strcmp(g_extra[i].name, name) != 0) i = (i + 1) & (EXTRA_CAP - 1);
    if (!g_extra[i].name) {
        if (g_extra_n + 1 >= EXTRA_CAP) { printf("hostrt: no room for the handler of %s (EXTRA_CAP)\n", name); return; }
        g_extra_n++;
    }
    g_extra[i].name = name; g_extra[i].fn = fn;
}
ImportFn extra_import_lookup(const char *name) {
    for (unsigned i = extra_hash(name) & (EXTRA_CAP - 1); g_extra[i].name; i = (i + 1) & (EXTRA_CAP - 1))
        if (strcmp(g_extra[i].name, name) == 0) return g_extra[i].fn;
    return NULL;
}
/* (round 14) the index of main's dynamic symbols (see NAME INDEXES above): per name its first undefined symbol, then the next
 * undefined ones of the same name in increasing order (g_dsx_next), and its first defined symbol. Built at the first lookup
 * (main's table is fixed by then: it is the game DLL's). */
typedef struct { const char *name; int undef, tail, def; } DsxSlot;
static DsxSlot *g_dsx;
static int *g_dsx_next, g_dsx_on;
static unsigned g_dsx_mask;
static INIT_ONCE g_dsx_once = INIT_ONCE_STATIC_INIT;
static int lin_undef(const char *name) {
    for (int i = 0; i < dyn_sym_count; i++) if (!dyn_syms[i].defined && strcmp(dyn_syms[i].name, name) == 0) return i;
    return -1;
}
static int lin_def(const char *name) {
    for (int i = 0; i < dyn_sym_count; i++) if (dyn_syms[i].defined && strcmp(dyn_syms[i].name, name) == 0) return i;
    return -1;
}
static const DsxSlot *dsx_find(const char *name) {
    for (unsigned h = symidx_hash(name) & g_dsx_mask; g_dsx[h].name; h = (h + 1) & g_dsx_mask)
        if (strcmp(g_dsx[h].name, name) == 0) return &g_dsx[h];
    return NULL;
}
static void dsx_selfcheck(void) {
    LARGE_INTEGER q0, q1, fq; QueryPerformanceCounter(&q0);
    long long bad0 = g_symidx_bad, cmp0 = g_symidx_compared;
    char nm1[512];
    for (int i = 0; i < dyn_sym_count; i++) {
        const char *name = dyn_syms[i].name;
        const DsxSlot *s = dsx_find(name);
        symidx_compare("main, first undefined", name, s ? s->undef : -2, lin_undef(name));
        symidx_compare("main, first defined", name, s ? s->def : -2, lin_def(name));
        int k = s ? s->undef : -1;                  /* every undefined symbol of the name, in order */
        for (int j = 0; j < dyn_sym_count; j++)
            if (!dyn_syms[j].defined && strcmp(dyn_syms[j].name, name) == 0) { symidx_compare("main, same-name list", name, k, j); if (k >= 0) k = g_dsx_next[k]; }
        symidx_compare("main, end of the same-name list", name, k, -1);
        size_t n = strlen(name);
        if (n && n < sizeof nm1) {
            memcpy(nm1, name, n - 1); nm1[n - 1] = 0;
            s = dsx_find(nm1);
            symidx_compare("main, near name undefined", nm1, s ? s->undef : -1, lin_undef(nm1));
            symidx_compare("main, near name defined", nm1, s ? s->def : -1, lin_def(nm1));
        }
    }
    QueryPerformanceCounter(&q1); QueryPerformanceFrequency(&fq);
    printf("symidx: self-check of main's %d dynamic symbols: %lld comparisons, %lld mismatches (%.0f ms)\n", dyn_sym_count,
           (long long)(g_symidx_compared - cmp0), (long long)(g_symidx_bad - bad0), (double)(q1.QuadPart - q0.QuadPart) * 1000.0 / (double)fq.QuadPart);
}
static BOOL CALLBACK dsx_build(PINIT_ONCE once, PVOID p, PVOID *ctx) {
    (void)once; (void)p; (void)ctx;
    int n = dyn_sym_count;
    if (!symidx_on() || n <= 0) return TRUE;
    unsigned cap = 64;
    while (cap < (unsigned)n * 2u) cap <<= 1;
    DsxSlot *t = calloc(cap, sizeof *t);
    int *next = malloc(sizeof(int) * (size_t)n);
    if (!t || !next) { free(t); free(next); return TRUE; }
    for (int i = 0; i < n; i++) {
        const char *name = dyn_syms[i].name;
        unsigned h = symidx_hash(name) & (cap - 1);
        while (t[h].name && strcmp(t[h].name, name) != 0) h = (h + 1) & (cap - 1);
        if (!t[h].name) { t[h].name = name; t[h].undef = t[h].tail = t[h].def = -1; }
        next[i] = -1;
        if (dyn_syms[i].defined) { if (t[h].def < 0) t[h].def = i; }
        else { if (t[h].undef < 0) t[h].undef = i; else next[t[h].tail] = i; t[h].tail = i; }
    }
    g_dsx = t; g_dsx_next = next; g_dsx_mask = cap - 1; g_dsx_on = 1;
    if (symidx_check_on()) dsx_selfcheck();
    return TRUE;
}
static int dsx_ready(void) { InitOnceExecuteOnce(&g_dsx_once, dsx_build, NULL, NULL); return g_dsx_on; }
static int sym_undef(const char *name) {           /* first undefined (imported) symbol of main with that name, -1 if none */
    if (!dsx_ready()) return lin_undef(name);
    const DsxSlot *s = dsx_find(name);
    int i = s ? s->undef : -1;
    if (symidx_check_on()) symidx_compare("main, undefined", name, i, lin_undef(name));
    return i;
}
static int sym_def(const char *name) {             /* first symbol main defines with that name, -1 if none */
    if (!dsx_ready()) return lin_def(name);
    const DsxSlot *s = dsx_find(name);
    int i = s ? s->def : -1;
    if (symidx_check_on()) symidx_compare("main, defined", name, i, lin_def(name));
    return i;
}
void symidx_report(void) {
    if (symidx_on() && !symidx_check_on()) return;
    printf("symidx: name indexes %s; self-check %s: %lld lookups compared with the old scans, %lld mismatches\n",
           symidx_on() ? "on (SSBU_SYMIDX=0: the old scans)" : "OFF (SSBU_SYMIDX=0)", symidx_check_on() ? "on" : "off",
           (long long)g_symidx_compared, (long long)g_symidx_bad);
}

void register_imports(const ImportDef *defs, int count) {
    if (dsx_ready()) {
        for (int d = 0; d < count; d++) {
            int i = sym_undef(defs[d].name);
            if (i < 0) { extra_add(defs[d].name, defs[d].fn); continue; }
            for (; i >= 0; i = g_dsx_next[i]) g_handlers[i] = defs[d].fn;      /* every undefined symbol of the name, as the scan */
        }
        return;
    }
    for (int d = 0; d < count; d++) {
        int found = 0;
        for (int i = 0; i < dyn_sym_count; i++) {
            if (!dyn_syms[i].defined && strcmp(dyn_syms[i].name, defs[d].name) == 0) { g_handlers[i] = defs[d].fn; found = 1; }
        }
        if (!found) extra_add(defs[d].name, defs[d].fn);
    }
}

/* Function hooks on host entries (skyline.c A64HookFunction on an address that is not lifted code): an import placeholder of
 * main (0x73..., e.g. nn::ro::LoadModule, which the game and the plugins both call) or a host function handed out at run time
 * (0x74..., e.g. nn::ro::LoadModuleInternal, which only plugins import). The new handler is fn(c, user); *orig receives a
 * guest-callable address that runs what the entry ran before. Returns 0 if `addr` is neither. */
#define IMPHK_N 64
static struct { void (*fn)(Ctx *, void *); void *user; } g_imphk[IMPHK_N];
static volatile LONG g_imphk_n;
#define IMPHK(k) static void imphk_##k(Ctx *c) { g_imphk[k].fn(c, g_imphk[k].user); }
IMPHK(0) IMPHK(1) IMPHK(2) IMPHK(3) IMPHK(4) IMPHK(5) IMPHK(6) IMPHK(7)
IMPHK(8) IMPHK(9) IMPHK(10) IMPHK(11) IMPHK(12) IMPHK(13) IMPHK(14) IMPHK(15)
IMPHK(16) IMPHK(17) IMPHK(18) IMPHK(19) IMPHK(20) IMPHK(21) IMPHK(22) IMPHK(23)
IMPHK(24) IMPHK(25) IMPHK(26) IMPHK(27) IMPHK(28) IMPHK(29) IMPHK(30) IMPHK(31)
IMPHK(32) IMPHK(33) IMPHK(34) IMPHK(35) IMPHK(36) IMPHK(37) IMPHK(38) IMPHK(39)
IMPHK(40) IMPHK(41) IMPHK(42) IMPHK(43) IMPHK(44) IMPHK(45) IMPHK(46) IMPHK(47)
IMPHK(48) IMPHK(49) IMPHK(50) IMPHK(51) IMPHK(52) IMPHK(53) IMPHK(54) IMPHK(55)
IMPHK(56) IMPHK(57) IMPHK(58) IMPHK(59) IMPHK(60) IMPHK(61) IMPHK(62) IMPHK(63)
static const ImportFn g_imphk_fn[IMPHK_N] = {
imphk_0, imphk_1, imphk_2, imphk_3, imphk_4, imphk_5, imphk_6, imphk_7,
imphk_8, imphk_9, imphk_10, imphk_11, imphk_12, imphk_13, imphk_14, imphk_15,
imphk_16, imphk_17, imphk_18, imphk_19, imphk_20, imphk_21, imphk_22, imphk_23,
imphk_24, imphk_25, imphk_26, imphk_27, imphk_28, imphk_29, imphk_30, imphk_31,
imphk_32, imphk_33, imphk_34, imphk_35, imphk_36, imphk_37, imphk_38, imphk_39,
imphk_40, imphk_41, imphk_42, imphk_43, imphk_44, imphk_45, imphk_46, imphk_47,
imphk_48, imphk_49, imphk_50, imphk_51, imphk_52, imphk_53, imphk_54, imphk_55,
imphk_56, imphk_57, imphk_58, imphk_59, imphk_60, imphk_61, imphk_62, imphk_63,
};
static void call_import_fn(Ctx *c, void *fn) { ((ImportFn)fn)(c); }
typedef struct { void (*fn)(Ctx *, void *); void *user; } HostPrev;
static void call_host_prev(Ctx *c, void *p) { HostPrev *h = p; h->fn(c, h->user); }
int hostentry_hook(uint64_t addr, void (*fn)(Ctx *, void *), void *user, uint64_t *orig) {
    if (addr >= IMPORT_BASE && addr < IMPORT_BASE + (uint64_t)dyn_sym_count * IMPORT_SLOT && (addr - IMPORT_BASE) % IMPORT_SLOT == 0) {
        int sym = (int)((addr - IMPORT_BASE) / IMPORT_SLOT);
        LONG k = InterlockedIncrement(&g_imphk_n) - 1;
        if (k >= IMPHK_N) guest_trap("hostentry_hook: too many hooks on imports", addr);
        ImportFn prev = g_handlers[sym];
        char name[80]; snprintf(name, sizeof name, "orig:%.70s", dyn_syms[sym].name);
        if (orig) *orig = prev ? hostfn_closure(name, call_import_fn, (void *)prev) : 0;
        g_imphk[k].fn = fn; g_imphk[k].user = user;
        g_import_calls[sym] = 3;                    /* the fast path in host_import_real (no first-call trace for a hooked import) */
        InterlockedExchangePointer((void *volatile *)&g_handlers[sym], (void *)g_imphk_fn[k]);
        return 1;
    }
    if (addr >= HOSTFN_BASE && addr < HOSTFN_BASE + (uint64_t)g_hostfn_count * 16 && (addr - HOSTFN_BASE) % 16 == 0) {
        int i = (int)((addr - HOSTFN_BASE) / 16);
        HostPrev *h = malloc(sizeof *h);
        AcquireSRWLockExclusive(&g_hostfn_lock);
        if (g_hostfn[i].fnu) { h->fn = g_hostfn[i].fnu; h->user = g_hostfn[i].user; }
        else { h->fn = call_import_fn; h->user = (void *)g_hostfn[i].fn; }
        g_hostfn[i].user = user; g_hostfn[i].fnu = fn;
        ReleaseSRWLockExclusive(&g_hostfn_lock);
        char name[80]; snprintf(name, sizeof name, "orig:%.70s", g_hostfn[i].name);
        if (orig) *orig = hostfn_closure(name, call_host_prev, h);
        return 1;
    }
    return 0;
}

/* Handler currently registered for an imported function, or NULL (not imported / still a stub). */
ImportFn import_lookup(const char *name) {
    int i = sym_undef(name);
    return i >= 0 ? g_handlers[i] : NULL;
}

static uint64_t *g_import_addr;                    /* per-symbol address override, 0 = use the placeholder */
void import_set_address(const char *name, void *addr) {
    if (!g_import_addr) g_import_addr = calloc((size_t)dyn_sym_count, sizeof *g_import_addr);
    if (dsx_ready()) { for (int i = sym_undef(name); i >= 0; i = g_dsx_next[i]) g_import_addr[i] = (uint64_t)(uintptr_t)addr; return; }
    for (int i = 0; i < dyn_sym_count; i++)
        if (!dyn_syms[i].defined && strcmp(dyn_syms[i].name, name) == 0) g_import_addr[i] = (uint64_t)(uintptr_t)addr;
}

/* Address of the placeholder that stands for a data symbol of another module (IMPORT_SLOT bytes,
 * zero-filled), so the host can give it its real value. NULL if the game does not import it. */
void *import_data(const char *name) {
    int i = sym_undef(name);
    return i >= 0 ? (void *)(uintptr_t)(IMPORT_BASE + (uint64_t)i * IMPORT_SLOT) : NULL;
}

/* Guest address of a function or object that main itself defines and exports (malloc, free, aligned_alloc ...), 0 if
 * there is none. Read from main's symbol table, so it holds for every game build without a GA() table entry. */
uint64_t main_export(const char *name) {
    int i = sym_def(name);
    return i >= 0 ? GUEST_BASE + dyn_syms[i].value : 0;
}

/* What the relocations of main use for imported symbol `sym`: its redirected address or its placeholder
 * (nnro.c gives the run-time modules the same view). */
uint64_t import_address(int sym) {
    return g_import_addr && g_import_addr[sym] ? g_import_addr[sym] : IMPORT_BASE + (uint64_t)sym * IMPORT_SLOT;
}

static int audit_strict_on(void);
static unsigned char *g_import_open;        /* per import: 1 = an OPEN row of the fake audit (SSBU_STRICT=path) */
static void audit_path_hit(const char *list, const char *name, uint64_t from);
/* P3: exact call counts cost two interlocked increments on shared cache lines per import call (290 million calls in a
 * 240 s battle run, from every thread). They are kept only when SSBU_IMPORT_COUNTS=1 or SSBU_AUDIT_COUNTS is set;
 * otherwise an import is counted (and traced) for its first three calls, as before, and then called directly. */
static int g_import_count_all = 1;
/* close4: suspension of the application by the applet manager (nnmisc.c oe_watch; suyu am/applet.cpp UpdateSuspensionStateLocked ->
 * process->Suspend). While g_guest_frozen is set every guest thread stops at its next call of, or return from, an SDK function and
 * waits here (the console's kernel stops the threads wherever they are; a thread inside a kernel call finishes it there too). */
volatile LONG g_guest_frozen;
void guest_freeze_wait(void) { while (g_guest_frozen) Sleep(5); }
/* Session 8 (track V), SSBU_IMPORT_WATCH=<part of an import's name>: the calls of that one import are timed, and for every
 * frame in which they took more than 2 ms a line says how many there were, what they cost, the slowest one (with the text
 * its third argument points at when it is a printable string: the format of a formatting function) and how many different
 * return addresses called it. Off: one compare per import call. */
static void host_import_real(Ctx *c, int sym);
/* (rb-8ms 14/11, SSBU_RB_MEMO) gamedll.c: the handler an import call of the lifted code runs (lifted SDK code in the game DLL or host code) */
void *hostrt_import_handler(int sym) { return g_handlers && sym >= 0 && sym < dyn_sym_count ? (void *)g_handlers[sym] : NULL; }
const char *hostrt_import_name(int sym) { return sym >= 0 && sym < dyn_sym_count ? dyn_syms[sym].name : "?"; }
static int g_watch_sym = -2;
void host_import(Ctx *c, int sym) {
    if (g_watch_sym == -2) {
        const char *e = getenv("SSBU_IMPORT_WATCH");
        int w = -1;
        if (e && e[0]) for (int i = 0; i < (int)dyn_sym_count; i++) if (strstr(dyn_syms[i].name, e)) { w = i; break; }
        if (w >= 0) printf("import_watch: watching \"%s\"\n", dyn_syms[w].name);
        g_watch_sym = w;
    }
    if (sym != g_watch_sym) { host_import_real(c, sym); return; }
    extern long long nvn_front_frame_next(void);
    static long long cur_frame, n, tks, max_tk, n_all; static char max_txt[72]; static uint64_t max_ra, ras[64]; static int nras; static uint64_t max_x1;
    static volatile LONG lock;
    LARGE_INTEGER q0, q1, fq;
    uint64_t ra = c->x[30], x1 = c->x[1], x2 = c->x[2];
    char txt[72]; txt[0] = 0;
    {   MEMORY_BASIC_INFORMATION mi;               /* the third argument as text, when it is one (read BEFORE the call: the registers change) */
        if (x2 > 0x10000 && VirtualQuery((const void *)(uintptr_t)x2, &mi, sizeof mi) && mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize > x2 + 80) {
            const unsigned char *s = (const unsigned char *)(uintptr_t)x2; int k = 0;
            for (; k < 70 && s[k] >= 32 && s[k] < 127; k++) txt[k] = (char)s[k];
            txt[k] = 0;
        }
    }
    QueryPerformanceCounter(&q0);
    host_import_real(c, sym);
    QueryPerformanceCounter(&q1); QueryPerformanceFrequency(&fq);
    long long d = q1.QuadPart - q0.QuadPart, fr = nvn_front_frame_next();
    while (InterlockedExchange(&lock, 1)) YieldProcessor();
    if (fr != cur_frame) {
        if (tks * 500 > fq.QuadPart) printf("import_watch: frame %lld: %lld calls, %.2f ms; slowest %.3f ms (argument 1 = %llu, argument 2 as text \"%s\", called from %llx); %d%s different return addresses, the first: %llx %llx %llx %llx; %lld calls since the start\n", cur_frame, n, (double)tks * 1000.0 / (double)fq.QuadPart,
                                             (double)max_tk * 1000.0 / (double)fq.QuadPart, (unsigned long long)max_x1, max_txt, (unsigned long long)max_ra, nras, nras == 64 ? "+" : "", (unsigned long long)ras[0], (unsigned long long)ras[1], (unsigned long long)ras[2], (unsigned long long)ras[3], n_all);
        cur_frame = fr; n = tks = max_tk = 0; nras = 0; memset(ras, 0, sizeof ras);
    }
    n++; n_all++; tks += d;
    if (d > max_tk) { max_tk = d; max_ra = ra; max_x1 = x1; memcpy(max_txt, txt, sizeof max_txt); }
    { int k = 0; for (; k < nras; k++) if (ras[k] == ra) break; if (k == nras && nras < 64) ras[nras++] = ra; }
    InterlockedExchange(&lock, 0);
}
/* The floating point mode of the threads that run the game's code (fp_mode.h says what it must be and why; from OpenSmash). Looked at when
 * a guest thread or fiber starts and after every import call: a driver, an overlay or a capture tool runs inside those, the game must
 * not compute with what it left there. A thread that waited, and a fiber going on, come out of an import too. Another mode is put back,
 * counted, and the first ones are said with where they were met. SSBU_FP_GUARD=0: only counted, nothing put back.
 * (TEST) SSBU_TEST_FPMODE=<hex mode bits>[,<n>]: that mode is left on the thread by every nth import call (default 1000). */
static volatile LONG g_fp_odd; static uint32_t g_fp_first; static char g_fp_where[96];
static int g_fp_repair = 1; static uint32_t g_fp_test; static unsigned g_fp_test_every;
static __declspec(noinline) void fp_odd_met(uint32_t v, const char *where) {
    LONG k = InterlockedIncrement(&g_fp_odd);
    if (k == 1) { g_fp_first = v & ~FP_MODE_ODD; snprintf(g_fp_where, sizeof g_fp_where, "%s", where); }
    if (k <= 8 || !(k & (k - 1))) {
        printf("floating point mode %08x, not %08x, on thread %lu after %s: something else in this process left it; %s (%ld times so far)\n",
               (unsigned)(v & ~FP_MODE_ODD), (unsigned)FP_MODE_USUAL, (unsigned long)GetCurrentThreadId(), where, g_fp_repair ? "put back" : "left as it is (SSBU_FP_GUARD=0)", (long)k);
        fflush(stdout);
    }
}
void fp_look(const char *where) { uint32_t v = fp_mode_check(g_fp_repair); if (__builtin_expect(v != 0, 0)) fp_odd_met(v, where); }
static __declspec(noinline) void fp_test_leave(void) {
    static __declspec(thread) unsigned n;
    if (++n % g_fp_test_every == 0) fp_mode_set((fp_mode_get() & ~FP_MODE_MASK) | (g_fp_test & FP_MODE_MASK));
}
static void fp_guard_init(void) {
    const char *e = getenv("SSBU_FP_GUARD"); g_fp_repair = !(e && e[0] == '0');
    if ((e = getenv("SSBU_TEST_FPMODE")) && *e) { char *end; g_fp_test = (uint32_t)strtoul(e, &end, 16); unsigned n = *end == ',' ? (unsigned)atoi(end + 1) : 1000; g_fp_test_every = n ? n : 1000; }
}
/* (rb_net.c, a DESYNC's lines and the match's report) how many times another mode was met, and the first */
void fp_odd_text(char *out, size_t cap) {
    LONG n = g_fp_odd;
    if (!n) snprintf(out, cap, "the usual one (%08x) every time it was looked at", (unsigned)FP_MODE_USUAL);
    else snprintf(out, cap, "NOT THE USUAL ONE (%08x) %ld times, %s; the first: %08x after %s", (unsigned)FP_MODE_USUAL, (long)n,
                  g_fp_repair ? "put back each time (what was computed just before may have been computed with it)" : "left as it was", (unsigned)g_fp_first, g_fp_where);
}
static inline void fp_after_import(const char *name) {
    if (__builtin_expect(g_fp_test_every != 0, 0)) fp_test_leave();
    fp_look(name);
}
static void host_import_real(Ctx *c, int sym) {
    static volatile LONG order_count;
    if (g_guest_frozen) guest_freeze_wait();
    if (!g_import_count_all && g_import_calls[sym] >= 3 && g_handlers[sym]) {
        const char *saved_name = c->in_import;
        uint64_t saved_from = c->import_from;
        c->in_import = dyn_syms[sym].name;
        c->import_from = c->x[30] - 4;
        g_handlers[sym](c);
        fp_after_import(dyn_syms[sym].name);
        c->in_import = saved_name;
        c->import_from = saved_from;
        if (g_guest_frozen) guest_freeze_wait();
        return;
    }
    unsigned long long n = (unsigned long long)InterlockedIncrement64((volatile LONG64 *)&g_import_calls[sym]);
    if (n == 1) { g_import_order[InterlockedIncrement(&order_count) - 1] = sym; g_import_order_count = order_count; }
    ImportFn fn = g_handlers[sym];
    InterlockedIncrement64((volatile LONG64 *)&g_trace_seq);
    if (n == 1 && g_import_open && g_import_open[sym]) audit_path_hit("import", dyn_syms[sym].name, c->x[30] - 4);
    if (n <= 3) {
        trace_printf("%8llu %s %s  x0=%llx x1=%llx x2=%llx x3=%llx  from=%llx\n", g_trace_seq,
                     fn ? "call " : "STUB ", dyn_syms[sym].name,
                     (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2],
                     (unsigned long long)c->x[3], (unsigned long long)c->x[30] - 4);
    }
    const char *saved_name = c->in_import;
    uint64_t saved_from = c->import_from;
    c->in_import = dyn_syms[sym].name;
    c->import_from = c->x[30] - 4;
    if (fn) fn(c);
    else {
        /* No handler: the symbol belongs to a module that is not loaded (the script modules bind theirs at nn::ro::LoadModule)
         * or was never implemented. The console would fault on the unresolved address; a silent 0 is a fake answer. */
        if (n == 1) {
            printf("import \"%s\" was called without a handler (caller 0x%llx)\n", dyn_syms[sym].name, (unsigned long long)c->x[30] - 4);
            trace_printf("import \"%s\" called without a handler\n", dyn_syms[sym].name);
        }
        if (audit_strict_on()) guest_trap("call to an import that has no handler (SSBU_STRICT)", c->x[30] - 4);
        c->x[0] = 0;
    }
    fp_after_import(dyn_syms[sym].name);
    c->in_import = saved_name;
    c->import_from = saved_from;
    if (g_guest_frozen) guest_freeze_wait();
}

void print_import_summary(FILE *out) {
    int stubs = 0, impl = 0;
    for (int i = 0; i < g_import_order_count; i++) { if (g_handlers[g_import_order[i]]) impl++; else stubs++; }
    fprintf(out, "\nimports reached: %d  (implemented: %d, still stubs: %d), %llu calls in total\n",
            g_import_order_count, impl, stubs, g_trace_seq);
    if (!g_import_count_all) fprintf(out, "(call counts are off: each import is counted up to its third call only; SSBU_IMPORT_COUNTS=1 counts every call)\n");
    fprintf(out, "most called imports:\n");
    for (int k = 0; k < 14; k++) {                       /* small selection sort over the reached imports */
        int best = -1;
        for (int i = k; i < g_import_order_count; i++)
            if (best < 0 || g_import_calls[g_import_order[i]] > g_import_calls[g_import_order[best]]) best = i;
        if (best < 0) break;
        int t = g_import_order[k]; g_import_order[k] = g_import_order[best]; g_import_order[best] = t;
        fprintf(out, "  %10llu  %s%s\n", g_import_calls[g_import_order[k]], dyn_syms[g_import_order[k]].name,
                g_handlers[g_import_order[k]] ? "" : "   (stub)");
    }
    if (getenv("SSBU_IMPORT_COUNTS") && atoi(getenv("SSBU_IMPORT_COUNTS")) >= 2) {      /* D2 debug aid: every reached import with its count */
        fprintf(out, "all import counts:\n");
        for (int i = 0; i < g_import_order_count; i++) fprintf(out, "  count %10llu  %s\n", g_import_calls[g_import_order[i]], dyn_syms[g_import_order[i]].name);
    }
    fprintf(out, "unimplemented imports reached:\n");
    for (int i = 0; i < g_import_order_count; i++) {
        int s = g_import_order[i];
        if (!g_handlers[s]) fprintf(out, "  %8llu  %s\n", g_import_calls[s], dyn_syms[s].name);
    }
}

/* ---------------------------------------------------------------- traps */
void print_devinfo_summary(FILE *out);       /* nvn_stub.c */
void display_report(FILE *out);              /* display.c */

void audio_report(FILE *out);                /* nnaudio.c: underruns of the run */
void hid_report(FILE *out);                  /* nnhid.c: synthetic XInput pad (SSBU_XINPUT_SYNTH) */
void os_thread_report(FILE *out);            /* os_threads.c: every thread the game created, with its nn::os arguments */
void module_coverage_report(FILE *out);      /* nnro.c: script module functions that ran (SSBU_MODCOV=1) */

void (*g_exit_report_hook)(FILE *);          /* a test's own last line (nnsdk2.c eh_main_test) */
void (*g_plugin_report_hook)(void);          /* skyline.c: how often the plugins' hooks ran */

void report_and_exit(int code) {
    { void net_closing(void); net_closing(); }              /* (Ranked sets) ExitProcess runs no exit handler of ours: the lobby is told here */
    if (g_exit_report_hook) g_exit_report_hook(stdout);
    if (g_plugin_report_hook) g_plugin_report_hook();
    audit_exit_counts();
    print_import_summary(stdout);
    print_hostfn_summary(stdout);
    print_devinfo_summary(stdout);
    display_report(stdout);
    audio_report(stdout);
    { void zstd_native_report(FILE *out); zstd_native_report(stdout); }      /* (round 21) SSBU_ZSTD_NATIVE */
    hid_report(stdout);
    os_thread_report(stdout);
    module_coverage_report(stdout);
    if (g_trace) { print_import_summary(g_trace); print_hostfn_summary(g_trace); fclose(g_trace); }
    log_drain();
    ExitProcess((UINT)code);
}

#ifndef _WIN32
/* Linux build: the guest functions on the host stack of this thread (plat_backtrace), innermost first. */
static void print_host_guest_stack(void) {
    uintptr_t pcs[400];
    int n = plat_backtrace(pcs, 400);
    uint64_t last = 0;
    printf("guest call stack (innermost first):\n");
    for (int i = 0, shown = 0; i < n && shown < 40; i++) {
        uint64_t g = guest_function_of(pcs[i]);
        if (g && g != last) { printf("  f_%llx\n", (unsigned long long)g); shown++; last = g; }
    }
}
#endif
void guest_trap(const char *what, uint64_t addr) {
    printf("\nGUEST TRAP: %s (0x%llx)\n", what, (unsigned long long)addr);
    trace_printf("GUEST TRAP: %s (0x%llx)\n", what, (unsigned long long)addr);
#ifdef _WIN32
    RaiseException(0xE0000001, 0, 0, NULL);
#else
    print_host_guest_stack();
#endif
    report_and_exit(2);
}
void guest_unimpl(uint64_t pc, uint32_t insn, const char *what) {
    printf("\nUNTRANSLATED INSTRUCTION at 0x%llx: %08x (%s)\n", (unsigned long long)pc, insn, what);
    trace_printf("UNTRANSLATED INSTRUCTION at 0x%llx: %08x (%s)\n", (unsigned long long)pc, insn, what);
#ifdef _WIN32
    RaiseException(0xE0000002, 0, 0, NULL);
#else
    print_host_guest_stack();
#endif
    report_and_exit(3);
}
int (*g_svc_handler)(Ctx *, uint32_t);          /* skyline.c: the kernel calls plugin code makes (svcQueryMemory ...) */
void guest_svc(Ctx *c, uint32_t number) {
    if (g_svc_handler && g_svc_handler(c, number)) return;
    guest_trap("svc (direct kernel call)", number);
}

const char *guest_thread_name_of(DWORD tid);       /* os_threads.c */

/* Where the reports of this process go: "<exe name><suffix>" next to the exe, or in SSBU_REPORT_DIR when that is set (the
 * launcher can give every run its own folder, so that a report from another PC arrives with the log of the same run). */
int diag_report_path(char *out, size_t size, const char *suffix) {
    char exe[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, exe, MAX_PATH);
    if (n <= 4 || n >= MAX_PATH) return 0;
#ifdef _WIN32
    exe[n - 4] = 0;                                 /* without ".exe" */
#else
    if (!_stricmp(exe + n - 4, ".exe")) exe[n - 4] = 0;      /* Linux build: the exe has no ".exe" */
#endif
    const char *dir = getenv("SSBU_REPORT_DIR"), *base = strrchr(exe, '\\');
    int k = dir && dir[0] ? snprintf(out, size, "%s\\%s%s", dir, base ? base + 1 : exe, suffix) : snprintf(out, size, "%s%s", exe, suffix);
    return k > 0 && (size_t)k < size;
}
#ifdef _WIN32
static const char *base_name(const char *path) { const char *s = strrchr(path, '\\'); return s ? s + 1 : path; }     /* the reports name files, not folders: logs get posted */
#else
static const char *base_name(const char *path) { const char *s = strrchr(path, '/'); return s ? s + 1 : path; }      /* Linux build: '/' separates folders */
#endif

#ifdef _WIN32
/* SSBU_MINIDUMP: not set = a minidump when the game crashes; 0 = none at all; "freeze" = also when the freeze watchdog
 * reports a stall of 5 s or more (never for the 1 s reports: the start-up white screen and the opening movie trip those on a
 * normal start); "full" = the whole memory instead of the stacks and what they point to (several GB). Joined: freeze,full. */
enum { MD_OFF = 1, MD_FREEZE = 2, MD_FULL = 4 };
#define DUMP_WAIT_MS 30000                          /* the helper gets this long (a dump of the stacks takes about a second) ... */
#define DUMP_WAIT_FULL_MS 600000                    /* ... and this long for a full one */
static int minidump_mode(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *v = getenv("SSBU_MINIDUMP");
        char w[64];
        mode = 0;
        if (v && v[0] == '0') mode = MD_OFF;
        else if (v) {
            snprintf(w, sizeof w, "%s", v);
            _strlwr(w);
            if (strstr(w, "freeze")) mode |= MD_FREEZE;
            if (strstr(w, "full")) mode |= MD_FULL;
        }
    }
    return mode;
}
/* The helper's environment: this process's without the SSBU_* variables, so that the constructors of the exe (fighter
 * registry, loose files) have nothing to start in it. A static buffer: the heap of a crashed process may be damaged. */
static char *helper_env(void) {
    static char block[32768];
    size_t n = 0;
    for (char **e = _environ; e && *e; e++) {
        size_t len = strlen(*e) + 1;
        if (!_strnicmp(*e, "SSBU_", 5)) continue;
        if (n + len + 2 > sizeof block) return NULL;                 /* does not fit: the helper inherits the whole environment */
        memcpy(block + n, *e, len);
        n += len;
    }
    block[n] = block[n + 1] = 0;
    return block;
}
/* A minidump of the process, "<exe name>_<why>_last.dmp" beside the text report (the same name every time: one file, not
 * a pile): every thread's stack and registers, the loaded modules with their versions, and the memory the stacks point to,
 * so that the state can be opened on the development PC (WinDbg / Visual Studio, with the build's exe, .pdb and DLLs).
 * why = "crash" (crash_filter) or "freeze" (nvn_vk_wd.c, only with SSBU_MINIDUMP=freeze). Returns 1 when a dump was tried.
 * A minidump holds process memory: the environment, user paths, pieces of game data (=full: all of it). Never post one.
 * Written by ANOTHER process: this exe started again as "--write-dump" (diag_dump_helper), while the calling thread waits.
 * MiniDumpWriteDump on the own process suspends every other thread first, and when one of them held a lock dbghelp then
 * needs (the process heap), the dump never ended: 0 bytes and a hung game. */
int diag_minidump(EXCEPTION_POINTERS *ep, const char *why) {
    int mode = minidump_mode(), full = (mode & MD_FULL) != 0;
    char suffix[48], path[2 * MAX_PATH], exe[MAX_PATH], cmd[4 * MAX_PATH];
    if ((mode & MD_OFF) || (!strcmp(why, "freeze") && !(mode & MD_FREEZE))) return 0;
    snprintf(suffix, sizeof suffix, "_%s_last.dmp", why);
    if (!diag_report_path(path, sizeof path, suffix) || !GetModuleFileNameA(NULL, exe, MAX_PATH)) return 0;
    snprintf(cmd, sizeof cmd, "\"%s\" --write-dump %lu %lu %llx %d \"%s\"", exe, GetCurrentProcessId(), GetCurrentThreadId(),
             (unsigned long long)(uintptr_t)ep, full, path);
    STARTUPINFOA si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, helper_env(), NULL, &si, &pi)) { printf("minidump: the helper process did not start (%lu)\n", GetLastError()); return 1; }
    DWORD wr = WaitForSingleObject(pi.hProcess, full ? DUMP_WAIT_FULL_MS : DUMP_WAIT_MS), code = 1;
    if (wr != WAIT_OBJECT_0) {                      /* stopped, with the half-written file */
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 2000);
        DeleteFileA(path);
    }
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (wr == WAIT_OBJECT_0 && code == 0 && GetFileAttributesExA(path, GetFileExInfoStandard, &fa))
        printf("minidump: %s (%.1f MB)\n", base_name(path), (double)(((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow) / 1048576.0);
    else printf("minidump: not written (%s, helper exit code 0x%lx)\n", wr == WAIT_OBJECT_0 ? "the helper failed" : "the helper took too long and was stopped", code);
    fflush(stdout);
    return 1;
}
/* ssbu_native.exe --write-dump <pid> <thread id> <EXCEPTION_POINTERS address in that process, hex, 0 = none> <full> <path>:
 * the other side of diag_minidump. Exit code 0 = written, 6 = the process is not this exe (the switch is no general dumper). */
int diag_dump_helper(int argc, char **argv) {
    typedef BOOL (WINAPI *WriteFn)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
    if (argc < 7) return 2;
    DWORD pid = strtoul(argv[2], NULL, 10), tid = strtoul(argv[3], NULL, 10), tn = MAX_PATH;
    EXCEPTION_POINTERS *ep = (EXCEPTION_POINTERS *)(uintptr_t)strtoull(argv[4], NULL, 16);
    int full = atoi(argv[5]);
    HMODULE dbg = LoadLibraryExA("dbghelp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);      /* the system's, not one beside the exe */
    WriteFn write = dbg ? (WriteFn)GetProcAddress(dbg, "MiniDumpWriteDump") : NULL;
    HANDLE proc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_DUP_HANDLE, FALSE, pid);
    if (!write || !proc) return 3;
    char mine[MAX_PATH], theirs[MAX_PATH];
    if (!GetModuleFileNameA(NULL, mine, MAX_PATH) || !QueryFullProcessImageNameA(proc, 0, theirs, &tn) || _stricmp(mine, theirs)) return 6;
    HANDLE h = CreateFileA(argv[6], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 4;
    MINIDUMP_EXCEPTION_INFORMATION info = {tid, ep, TRUE};      /* dbghelp.h's type (packed to 4 bytes); the pointer is the target's */
    MINIDUMP_TYPE type = (MINIDUMP_TYPE)(MiniDumpWithHandleData | MiniDumpWithUnloadedModules | MiniDumpWithThreadInfo |
        (full ? MiniDumpWithFullMemory | MiniDumpWithFullMemoryInfo : MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithProcessThreadData));
    BOOL ok = write(proc, pid, h, type, ep ? &info : NULL, NULL, NULL);
    CloseHandle(h);
    if (!ok) DeleteFileA(argv[6]);
    return ok ? 0 : 5;
}
/* The modules of the process with their address ranges (names only, no folders): the host addresses of a report (registers,
 * stack words) can be placed in a module without the minidump. */
static void diag_modules(FILE *f) {
    HMODULE mods[512];
    DWORD need = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return;
    fprintf(f, "modules:\n");
    for (DWORD i = 0; i < need / sizeof mods[0] && i < 512; i++) {
        MODULEINFO mi;
        char name[MAX_PATH] = "?";
        if (!K32GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof mi)) continue;
        GetModuleFileNameA(mods[i], name, MAX_PATH);
        const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)((const char *)mi.lpBaseOfDll + ((const IMAGE_DOS_HEADER *)mi.lpBaseOfDll)->e_lfanew);
        fprintf(f, "  %016llx-%016llx  linked %08lx  %s\n", (unsigned long long)(uintptr_t)mi.lpBaseOfDll,
                (unsigned long long)(uintptr_t)mi.lpBaseOfDll + mi.SizeOfImage, (unsigned long)nt->FileHeader.TimeDateStamp, base_name(name));
    }
}

/* The crash report also goes to <exe name>_crash.txt next to the exe (appended; SSBU_REPORT_DIR: there), as the freeze
 * watchdog does with _freeze.txt: a game started without --log loses its console output when it exits. */
void nvn_vk_crash_note(const char *module);         /* nvn_vk_skip.inc: the pipeline the graphics driver's compiler crashed on is left out from the next start */
void nvn_vk_report_compiles(void (*line)(const char *text));
static FILE *g_crash_f;
static void crash_line(const char *text) { fputs(text, g_crash_f); }
static void crash_file_report(EXCEPTION_POINTERS *ep) {
    char path[2 * MAX_PATH];
    if (!diag_report_path(path, sizeof path, "_crash.txt")) return;
    FILE *f = fopen(path, "ab");
    if (!f) return;
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    CONTEXT *cx = ep->ContextRecord;
    SYSTEMTIME st; GetLocalTime(&st);
    DWORD tid = GetCurrentThreadId();
    const char *tn = guest_thread_name_of(tid);
    HMODULE mod = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)er->ExceptionAddress, &mod);
    char mname[MAX_PATH] = "?";
    if (mod) GetModuleFileNameA(mod, mname, MAX_PATH);
    fprintf(f, "=== %04d-%02d-%02d %02d:%02d:%02d  HOST EXCEPTION 0x%08lx at %p (%s + 0x%llx)\n", st.wYear, st.wMonth, st.wDay, st.wHour,
            st.wMinute, st.wSecond, er->ExceptionCode, er->ExceptionAddress, base_name(mname),
            mod ? (unsigned long long)((uintptr_t)er->ExceptionAddress - (uintptr_t)mod) : 0ull);
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
        fprintf(f, "  %s address 0x%llx\n", er->ExceptionInformation[0] == 1 ? "writing" : "reading", (unsigned long long)er->ExceptionInformation[1]);
    fprintf(f, "thread %lu (%s), on logical processor %lu\n", tid, tn ? tn : "not a guest thread, or the main thread", GetCurrentProcessorNumber());
    fprintf(f, "host registers: rax %016llx rbx %016llx rcx %016llx rdx %016llx\n                rsi %016llx rdi %016llx rbp %016llx rsp %016llx\n"
               "                r8  %016llx r9  %016llx r10 %016llx r11 %016llx\n                r12 %016llx r13 %016llx r14 %016llx r15 %016llx\n",
            cx->Rax, cx->Rbx, cx->Rcx, cx->Rdx, cx->Rsi, cx->Rdi, cx->Rbp, cx->Rsp, cx->R8, cx->R9, cx->R10, cx->R11, cx->R12, cx->R13, cx->R14, cx->R15);
    g_crash_f = f; nvn_vk_report_compiles(crash_line);
    MEMORY_BASIC_INFORMATION mbi;       /* a stack overflow leaves rsp on a guard page: reading it would fault again */
    if (VirtualQuery((void *)(uintptr_t)(cx->Rsp - 0x40), &mbi, sizeof mbi) && mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
        fprintf(f, "host stack from rsp-0x40:\n");
        const uint64_t *s = (const uint64_t *)(uintptr_t)(cx->Rsp - 0x40);
        uintptr_t end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        for (int i = 0; i < 48 && (uintptr_t)(s + i + 1) <= end; i++)
            fprintf(f, "  rsp%+4d  %016llx%s", (i - 8) * 8, (unsigned long long)s[i], i % 2 ? "\n" : "");
        fprintf(f, "\n");
    }
    Ctx *c = t_cur_ctx;
    if (c) {
        fprintf(f, "last guest function entered: f_%llx\nguest registers:\n", (unsigned long long)c->fn);
        for (int i = 0; i < 31; i++) fprintf(f, "  x%-2d %016llx%s", i, (unsigned long long)c->x[i], i % 3 == 2 ? "\n" : "");
        fprintf(f, "  sp  %016llx\n", (unsigned long long)c->x[31]);
    }
    fprintf(f, "guest call stack (innermost first):\n");
    CONTEXT ctx = *cx;
    uint64_t last = 0;
    for (int depth = 0, shown = 0; depth < 400 && shown < 40; depth++) {
        uint64_t g = guest_function_of(ctx.Rip);
        if (g && g != last) { fprintf(f, "  f_%llx\n", (unsigned long long)g); shown++; last = g; }
        DWORD64 image_base;
        RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry(ctx.Rip, &image_base, NULL);
        if (!rf) break;
        void *handler_data;
        DWORD64 establisher;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, ctx.Rip, rf, &ctx, &handler_data, &establisher, NULL);
        if (!ctx.Rip) break;
    }
    diag_modules(f);
    fprintf(f, "\n");
    fclose(f);
}

/* set when the player asked to exit or restart (menu.cpp): exit(0) runs the exit handlers and frees the C runtime's heap
 * while the render and audio threads still run, and one of them may fault on freed memory (crash report of 2026-11-06,
 * render thread in ntdll reading 0xfffffffffffffff8 after "menu: exit game"). Such a fault is not reported: the thread
 * waits and the exit goes on (the menu's hard end comes within 4-5 s). SSBU_EXIT_QUIET=0 reports it as before. */
volatile LONG g_host_exiting;
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    if (g_host_exiting) {
        static int quiet = -1;
        if (quiet < 0) { const char *e = getenv("SSBU_EXIT_QUIET"); quiet = !(e && *e == '0'); }
        if (quiet) {
            static volatile LONG said;
            if (!InterlockedExchange(&said, 1)) { printf("exit: a thread faulted while the game was exiting (0x%08lx at %p): not reported\n", er->ExceptionCode, er->ExceptionAddress); fflush(stdout); }
            Sleep(8000);
            TerminateProcess(GetCurrentProcess(), 0);
        }
    }
    static volatile LONG owner;                     /* one report and one dump: a second thread that faults meanwhile waits for the exit */
    LONG me = (LONG)GetCurrentThreadId(), was = InterlockedCompareExchange(&owner, me, 0);
    if (was == me) {                                /* a fault inside the report itself ends the process */
        static volatile LONG flushed;               /* (0.2.85, stdout buffered) what the report printed so far, once (a fault inside this flush ends it at once) */
        if (!InterlockedExchange(&flushed, 1)) log_drain();
        TerminateProcess(GetCurrentProcess(), 4);
    }
    if (was) {                                      /* not for ever: this thread may hold a lock that the report needs */
        Sleep((minidump_mode() & MD_FULL ? DUMP_WAIT_FULL_MS : DUMP_WAIT_MS) + 15000);
        TerminateProcess(GetCurrentProcess(), 4);
    }
    {   /* module + offset as in the report file: stable across runs (ASLR moves the base), to look up in <module>.map (PR #49) */
        HMODULE mod = NULL;
        char mname[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)er->ExceptionAddress, &mod) && mod)
            GetModuleFileNameA(mod, mname, MAX_PATH);
        nvn_vk_crash_note(base_name(mname));
        printf("\nHOST EXCEPTION 0x%08lx at host address %p (%s + 0x%llx)\n", er->ExceptionCode, er->ExceptionAddress, base_name(mname),
               mod ? (unsigned long long)((uintptr_t)er->ExceptionAddress - (uintptr_t)mod) : 0ull);
    }
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
        printf("  %s address 0x%llx\n", er->ExceptionInformation[0] == 1 ? "writing" : "reading",
               (unsigned long long)er->ExceptionInformation[1]);
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->ExceptionInformation[1] >= HOSTFN_BASE && er->ExceptionInformation[1] < HOSTFN_BASE + (uint64_t)g_hostfn_count * 16)
        printf("  (the placeholder address of the run-time host function %d, %s, +%llu, used as data)\n", (int)((er->ExceptionInformation[1] - HOSTFN_BASE) / 16),
               g_hostfn[(er->ExceptionInformation[1] - HOSTFN_BASE) / 16].name, (unsigned long long)((er->ExceptionInformation[1] - HOSTFN_BASE) % 16));
    dump_guest_registers();
    printf("guest call stack (innermost first):\n");
    CONTEXT ctx = *ep->ContextRecord;
    uint64_t last = 0;
    for (int depth = 0, shown = 0; depth < 400 && shown < 40; depth++) {
        uint64_t g = guest_function_of(ctx.Rip);
        if (g && g != last) { printf("  f_%llx\n", (unsigned long long)g); shown++; last = g; }
        DWORD64 image_base;
        RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry(ctx.Rip, &image_base, NULL);
        if (!rf) break;
        void *handler_data;
        DWORD64 establisher;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, ctx.Rip, rf, &ctx, &handler_data, &establisher, NULL);
        if (!ctx.Rip) break;
    }
    fflush(stdout);
    crash_file_report(ep);                          /* the console report is out: a fault in what follows (stack, heap) cannot take it away */
    diag_minidump(ep, "crash");
    report_and_exit(4);
    return EXCEPTION_EXECUTE_HANDLER;
}
#else
#include <signal.h>
#ifndef __APPLE__                                   /* macOS: the context types come with <signal.h> */
#include <ucontext.h>
#endif
void plat_symbolize(uintptr_t pc, char *out, size_t n);
int plat_current_fiber_stack(uintptr_t *lo, uintptr_t *hi);     /* plat_posix.c: host stack of the running fiber, 0 = thread stack */
/* Linux build: no minidump (a Windows format; dbghelp does not exist here). The text report (_crash.txt, _freeze.txt) is
 * written as on Windows; for a debugger, run the game under gdb or let the system keep a core dump (coredumpctl). */
int diag_minidump(EXCEPTION_POINTERS *ep, const char *why) {
    (void)ep;
    const char *v = getenv("SSBU_MINIDUMP");
    if ((v && v[0] == '0') || (!strcmp(why, "freeze") && !(v && strstr(v, "freeze")))) return 0;
    static int said;
    if (!said++) { printf("minidump: not written: minidumps are Windows-only; the text report has the state (for a debugger: gdb, or coredumpctl)\n"); fflush(stdout); }
    return 0;
}
int diag_dump_helper(int argc, char **argv) { (void)argc; (void)argv; return 2; }
/* The modules of the process with their address ranges, from /proc/self/maps (file names only, no folders). */
static void diag_modules(FILE *f) {
    FILE *m = fopen("/proc/self/maps", "r");
    if (!m) return;
    char line[600], last[300] = "";
    unsigned long lo = 0, hi = 0;
    fprintf(f, "modules:\n");
    while (fgets(line, sizeof line, m)) {
        unsigned long a, b, off; char perm[8], path[512] = "";
        if (sscanf(line, "%lx-%lx %7s %lx %*s %*s %511s", &a, &b, perm, &off, path) < 4 || path[0] != '/' || perm[2] != 'x') continue;
        const char *bn = base_name(path);
        if (!strcmp(bn, last)) { hi = b; continue; }    /* (one library in pieces: hooks change the rights of a page, SSBU_HUGE_CODE puts copies between) */
        if (last[0]) fprintf(f, "  %016lx-%016lx  %s\n", lo, hi, last);
        snprintf(last, sizeof last, "%s", bn);
        lo = a - off; hi = b;
    }
    if (last[0]) fprintf(f, "  %016lx-%016lx  %s\n", lo, hi, last);
    fclose(m);
}
/* The crash report also goes to <exe name>_crash.txt next to the exe (appended; SSBU_REPORT_DIR: there), as on Windows.
 * Register numbers of mcontext_t.gregs on x86-64 (sys/ucontext.h names them only with _GNU_SOURCE). */
enum { G_R8, G_R9, G_R10, G_R11, G_R12, G_R13, G_R14, G_R15, G_RDI, G_RSI, G_RBP, G_RBX, G_RDX, G_RAX, G_RCX, G_RSP, G_RIP, G_EFL, G_CSGSFS, G_ERR };
#if defined(__APPLE__) && defined(__aarch64__)
/* macOS on Apple Silicon: the thread state in the signal context; a data abort's ESR has the write bit (WnR, bit 6) */
#define UC_PC(u) ((uintptr_t)(u)->uc_mcontext->__ss.__pc)
#define UC_SP(u) ((uintptr_t)(u)->uc_mcontext->__ss.__sp)
#define UC_WRITE(u) (((u)->uc_mcontext->__es.__esr >> 6) & 1)
static void uc_print_registers(FILE *f, const ucontext_t *u) {
    const uint64_t *x = (const uint64_t *)u->uc_mcontext->__ss.__x;
    fprintf(f, "host registers:");
    for (int i = 0; i < 29; i++) fprintf(f, "%s x%-2d %016llx", i % 4 ? "" : "\n ", i, (unsigned long long)x[i]);
    fprintf(f, "\n  fp  %016llx lr  %016llx sp  %016llx pc  %016llx\n", (unsigned long long)u->uc_mcontext->__ss.__fp,
            (unsigned long long)u->uc_mcontext->__ss.__lr, (unsigned long long)UC_SP(u), (unsigned long long)UC_PC(u));
}
#else
#define UC_PC(u) ((uintptr_t)(u)->uc_mcontext.gregs[G_RIP])
#define UC_SP(u) ((uintptr_t)(u)->uc_mcontext.gregs[G_RSP])
#define UC_WRITE(u) (((u)->uc_mcontext.gregs[G_ERR] & 2) != 0)
static void uc_print_registers(FILE *f, const ucontext_t *u) {
    const greg_t *g = u->uc_mcontext.gregs;
    fprintf(f, "host registers: rax %016llx rbx %016llx rcx %016llx rdx %016llx\n                rsi %016llx rdi %016llx rbp %016llx rsp %016llx\n"
               "                r8  %016llx r9  %016llx r10 %016llx r11 %016llx\n                r12 %016llx r13 %016llx r14 %016llx r15 %016llx\n",
            g[G_RAX], g[G_RBX], g[G_RCX], g[G_RDX], g[G_RSI], g[G_RDI], g[G_RBP], g[G_RSP],
            g[G_R8], g[G_R9], g[G_R10], g[G_R11], g[G_R12], g[G_R13], g[G_R14], g[G_R15]);
}
#endif
static void crash_file_report(int sig, siginfo_t *si, ucontext_t *u) {
    char path[2 * MAX_PATH];
    if (!diag_report_path(path, sizeof path, "_crash.txt")) return;
    FILE *f = fopen(path, "ab");
    if (!f) return;
    SYSTEMTIME st; GetLocalTime(&st);
    DWORD tid = GetCurrentThreadId();
    const char *tn = guest_thread_name_of(tid);
    char sym[400];
    plat_symbolize(UC_PC(u), sym, sizeof sym);
    fprintf(f, "=== %04d-%02d-%02d %02d:%02d:%02d  HOST SIGNAL %d (%s) at %p (%s)\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
            sig, strsignal(sig), (void *)UC_PC(u), sym);
    if (sig == SIGSEGV || sig == SIGBUS) fprintf(f, "  %s address %p\n", UC_WRITE(u) ? "writing" : "reading", si->si_addr);
    fprintf(f, "thread %lu (%s), on logical processor %lu\n", (unsigned long)tid, tn ? tn : "not a guest thread, or the main thread", (unsigned long)GetCurrentProcessorNumber());
    uc_print_registers(f, u);
    MEMORY_BASIC_INFORMATION mbi;       /* a stack overflow leaves rsp on a guard page: reading it would fault again */
    uintptr_t rsp = UC_SP(u);
    if (VirtualQuery((void *)(rsp - 0x40), &mbi, sizeof mbi) && mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
        fprintf(f, "host stack from rsp-0x40:\n");
        const uint64_t *s = (const uint64_t *)(rsp - 0x40);
        uintptr_t end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        for (int i = 0; i < 48 && (uintptr_t)(s + i + 1) <= end; i++)
            fprintf(f, "  rsp%+4d  %016llx%s", (i - 8) * 8, (unsigned long long)s[i], i % 2 ? "\n" : "");
        fprintf(f, "\n");
    }
    Ctx *c = t_cur_ctx;
    if (c) {
        fprintf(f, "last guest function entered: f_%llx\nguest registers:\n", (unsigned long long)c->fn);
        for (int i = 0; i < 31; i++) fprintf(f, "  x%-2d %016llx%s", i, (unsigned long long)c->x[i], i % 3 == 2 ? "\n" : "");
        fprintf(f, "  sp  %016llx\n", (unsigned long long)c->x[31]);
    }
    fprintf(f, "guest call stack (innermost first):\n");
    uintptr_t pcs[400];
    int n = plat_backtrace(pcs, 400);
    uint64_t last = 0;
    for (int i = 0, shown = 0; i < n && shown < 40; i++) {
        uint64_t gf = guest_function_of(pcs[i]);
        if (gf && gf != last) { fprintf(f, "  f_%llx\n", (unsigned long long)gf); shown++; last = gf; }
    }
    diag_modules(f);
    fprintf(f, "\n");
    fclose(f);
}
static void install_crash_handler(void);
static void crash_signal(int sig, siginfo_t *si, void *uc) {
    int plat_fault(int, siginfo_t *, void *);
    if (plat_fault(sig, si, uc)) return;            /* the write watch, the mark table, or a page the rollback engine holds */
    signal(sig, SIG_DFL);                           /* a real crash: no SA_RESETHAND, so keep a fault in the report from looping */
    ucontext_t *u = uc;
    uintptr_t rip = UC_PC(u), rsp = UC_SP(u), bad = (uintptr_t)si->si_addr;
    printf("\nHOST SIGNAL %d (%s) at address %p\n", sig, sig == SIGSEGV ? "segmentation fault" : sig == SIGBUS ? "bus error" : sig == SIGILL ? "illegal instruction" : sig == SIGFPE ? "arithmetic" : "?", si->si_addr);
    {   char sym[400];
        plat_symbolize(rip, sym, sizeof sym);
        printf("  host instruction %p in %s; host stack pointer %p, thread %lu\n", (void *)rip, sym, (void *)rsp, (unsigned long)GetCurrentThreadId());
        uintptr_t lo = 0, hi = 0;
        if (plat_current_fiber_stack(&lo, &hi)) printf("  running on a host FIBER stack %p..%p (fault %s it, stack pointer %s it)\n", (void *)lo, (void *)hi,
                                                        bad >= lo && bad < hi ? "inside" : "outside", rsp >= lo && rsp < hi ? "inside" : "OUTSIDE");
        else printf("  running on the thread's own stack\n");
        FILE *m = fopen("/proc/self/maps", "r");          /* the mappings around the fault address */
        char line[512], prev[512] = "";
        int shown = 0;
        while (m && fgets(line, sizeof line, m)) {
            unsigned long a, b;
            if (sscanf(line, "%lx-%lx", &a, &b) != 2) continue;
            if (b > bad && !shown) {
                printf("  mapping before the fault: %s", prev[0] ? prev : "(none)\n");
                printf("  %s %s", a <= bad ? "fault INSIDE:" : "next mapping: ", line);
                if (sig == SIGBUS && a <= bad) printf("  %s\n", strstr(line, "/dev/dri/") || strstr(line, "/dev/nvidia") ? "this is the graphics card's memory: the graphics driver had no room for it when it was used" :
                                                      strchr(line, '/') ? "this is a file in memory: it was cut short, or its disk is full" : "the system could not give this memory");
                shown = 1;
            }
            snprintf(prev, sizeof prev, "%s", line);
        }
        if (m) fclose(m);
        if (!shown) printf("  the fault address is above every mapping\n");
    }
    dump_guest_registers();
    print_host_guest_stack();
    fflush(stdout);
    crash_file_report(sig, si, u);                  /* the console report is out: a fault in what follows cannot take it away */
    diag_minidump(NULL, "crash");
    report_and_exit(4);
}
static void install_crash_handler(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash_signal;
    /* no SA_RESETHAND: faults to resolve (write watch, mark table) arrive on many threads at once, and the second one found no handler */
#ifdef __APPLE__
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
#else
    sa.sa_flags = SA_SIGINFO;
#endif
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGFPE, &sa, NULL);
}
#endif

/* ---------------------------------------------------------------- loader */
void runtime_init(const char *elf, const char *trace_path) {
    g_handlers = calloc((size_t)dyn_sym_count, sizeof *g_handlers);
    g_import_calls = calloc((size_t)dyn_sym_count, sizeof *g_import_calls);
    g_import_order = calloc((size_t)dyn_sym_count, sizeof *g_import_order);
    g_by_host = malloc((size_t)fn_table_count * sizeof *g_by_host);
    memcpy(g_by_host, fn_table, (size_t)fn_table_count * sizeof *g_by_host);
    qsort(g_by_host, (size_t)fn_table_count, sizeof *g_by_host, cmp_host);
    fn_hash_build();
    fp_guard_init();
    {   const char *e = getenv("SSBU_IMPORT_COUNTS"), *a = getenv("SSBU_AUDIT_COUNTS");
        g_import_count_all = (e && e[0] && e[0] != '0') || (a && a[0]); }
    {   /* sanity: host code addresses must be strictly increasing after the sort */
        int bad = 0;
        for (int i = 1; i < fn_table_count; i++) if ((uintptr_t)g_by_host[i].fn <= (uintptr_t)g_by_host[i - 1].fn) bad++;
        printf("host address table: %d entries, %d out of order, span %p..%p\n", fn_table_count, bad,
               (void *)g_by_host[0].fn, (void *)g_by_host[fn_table_count - 1].fn);
    }
    g_trace = fopen(trace_path, "w");
#ifdef _WIN32
    SetUnhandledExceptionFilter(crash_filter);
    (void)minidump_mode();                          /* read SSBU_MINIDUMP now: the crash path should not have to */
#else
    install_crash_handler();
#endif

#ifdef _WIN32
    void *mem = VirtualAlloc((void *)GUEST_BASE, IMAGE_SIZE, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);      /* (Arena perf) write watch: stacks in .bss (r1_ring.c rg_stack_ww) */
    if (mem != (void *)GUEST_BASE) mem = VirtualAlloc((void *)GUEST_BASE, IMAGE_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void *mem = VirtualAlloc((void *)GUEST_BASE, IMAGE_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#endif
    if (mem != (void *)GUEST_BASE) { fprintf(stderr, "cannot map guest image at 0x%llx\n", GUEST_BASE); exit(1); }
    /* data symbols provided by other modules: zero-filled placeholders, IMPORT_SLOT bytes each */
    void *imp = VirtualAlloc((void *)IMPORT_BASE, (SIZE_T)dyn_sym_count * IMPORT_SLOT, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (imp != (void *)IMPORT_BASE) { fprintf(stderr, "cannot map import area\n"); exit(1); }
    FILE *f = fopen(elf, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", elf); exit(1); }
    load_layout(f, elf);
    fseek(f, (long)FILE_OFF, SEEK_SET);
    if (fread(mem, 1, g_main.file_image, f) != g_main.file_image) { fprintf(stderr, "short read on image\n"); exit(1); }
    fclose(f);
    InterlockedExchange(&g_image_ready, 1);
    if (g_game_build != GAME_13_0_4) { const char *e = getenv("SSBU_GA_CHECK"); if (e && *e == '1') ga_check_table(); }
    load_dynamic();

    unsigned long long rel = 0, sym_int = 0, sym_ext = 0, sym_weak = 0, other = 0;
    const uint64_t tables[2][2] = {{g_main.rela, g_main.relasz}, {g_main.jmprel, g_main.pltrelsz}};
    for (int t = 0; t < 2; t++) {
        for (uint64_t i = 0; i < tables[t][1] / 24; i++) {
            uint64_t e = GUEST_BASE + tables[t][0] + i * 24;
            uint64_t off = rd64(e), info = rd64(e + 8);
            int64_t addend = (int64_t)rd64(e + 16);
            uint32_t type = (uint32_t)info, sym = (uint32_t)(info >> 32);
            if (type == 0x403) { wr64(GUEST_BASE + off, GUEST_BASE + (uint64_t)addend); rel++; }
            else if (type == 0x101 || type == 0x401 || type == 0x402) {
                uint64_t s;
                if (dyn_syms[sym].defined) { s = GUEST_BASE + dyn_syms[sym].value; sym_int++; }
                /* An undefined WEAK symbol is null unless a module defines it. main has 14 (__rel_dyn/plt_start/end, nu::VirtualAllocHook,
                 * nu::VirtualFreeHook, 8 glslc*; .dynsym of main at 0x4197610, recomp.py) and neither sdk nor subsdk0 exports any of them
                 * (dynsym of both read 2026-10-08): the game's `if (hook)` tests are false, as on the console. */
                else if ((rd8(GUEST_BASE + g_main.symtab + (uint64_t)sym * 24 + 4) >> 4) == 2 && !(g_import_addr && g_import_addr[sym])) { s = 0; sym_weak++; }
                else { s = g_import_addr && g_import_addr[sym] ? g_import_addr[sym] : IMPORT_BASE + (uint64_t)sym * IMPORT_SLOT; sym_ext++; }
                wr64(GUEST_BASE + off, s + (type == 0x101 ? (uint64_t)addend : 0));
            } else other++;
        }
    }
    printf("image mapped at 0x%llx: %llu relative relocations, %llu to own symbols, %llu to imported symbols, %llu to undefined weak symbols (null), %llu unhandled\n",
           GUEST_BASE, rel, sym_int, sym_ext, sym_weak, other);
    printf("lifted functions: %d   dynamic symbols: %d\n", fn_table_count, dyn_sym_count);
    /* close5: page protection as the loader sets it on the console: the text and read-only data segments (program headers of
     * main.elf: R-X 0x0..0x39c7e90, R-- 0x39c8000..0x4f15f60; the data segment starts at 0x4f16000) become read-only once the
     * relocations are applied (all of them land in the data segment: the image would not load on the console otherwise), so a
     * wild write into code or constants faults instead of corrupting silently. SSBU_NO_PROTECT=1 leaves the old mapping. */
    { void elite_label_off(void); elite_label_off(); }      /* online_elo.c: a replay's label */
    if (!getenv("SSBU_NO_PROTECT")) {
        DWORD oldp;
        if (!VirtualProtect((void *)GUEST_BASE, g_main.data_start, PAGE_READONLY, &oldp)) { fprintf(stderr, "cannot protect the image's text and read-only data\n"); exit(1); }
        printf("image protection: 0x%llx..0x%llx read-only (text, read-only data), data and bss read-write\n", GUEST_BASE, GUEST_BASE + g_main.data_start);
    }
}

/* ---------------------------------------------------------------- fake audit (plan\FAKE_AUDIT.md)
 * A handler is "trivial" when its machine code does nothing but store constants into the guest context and
 * return: the generic ret0 / nothing / ret1 handlers, and every handler with a name of its own whose body is
 * the same thing. The test looks at the compiled code, so it does not depend on what a handler is called or
 * on which source file it lives in.
 *   SSBU_STRICT=1        any import or run-time host function (vtable slot, NVN entry) bound to a trivial
 *                        handler that the audit does not white-list as CORRECT-BY-SEMANTICS, and any function
 *                        import without a handler, stops the program with a list (exit code 5).
 *   SSBU_STRICT=report   same list, without stopping.
 *   SSBU_STRICT=path     the check of the PATH that is played: nothing stops at start-up; the program stops (exit code 5)
 *                        at the first CALL of an import or run-time host function whose audit row is open (FAKE, WRONG or
 *                        unclassified in plan\fake_audit.csv -- every open row, not only the do-nothing bodies; list
 *                        generated into fake_openlist.h by tools_audit\fake_census.py). SSBU_STRICT=pathreport lists the
 *                        calls without stopping. A run to the battle that ends by its time limit under SSBU_STRICT=path
 *                        called no fake function.
 *   SSBU_AUDIT_DUMP=<f>  write every import and its binding (handler RVA, trivial kind) to <f> after the
 *                        registrations and exit: input of tools_audit\fake_census.py.
 *   SSBU_AUDIT_COUNTS=<f> at exit, write the call count of every import and run-time host function. */
#include "fake_whitelist.h"
#include "fake_openlist.h"

/* 0 = real code; 1 = empty body; 2 = only stores constants (x0 := *x0 when *sets_x0) */
int audit_trivial(ImportFn fn, long long *x0, int *sets_x0) {
    const unsigned char *p = (const unsigned char *)fn;
    int stores = 0;
    long long rax = 0;
    *x0 = 0; *sets_x0 = 0;
    if (!p) return 0;
#ifdef __aarch64__
    return 0;                                         /* (it reads x86 code: a developer's check, no part of the game) */
#endif
    for (int hop = 0; hop < 4 && p[0] == 0xE9; hop++) p = p + 5 + *(const int *)(p + 1);      /* linker thunk / tail jump */
    for (int step = 0; step < 12; step++) {
        const unsigned char *q = p;
        int w = 0;
        if (q[0] == 0xC3) return stores ? 2 : 1;
        if (q[0] == 0x48) { w = 1; q++; }
        if (q[0] == 0xC7 && (q[1] == 0x01 || q[1] == 0x41 || q[1] == 0x81)) {                   /* mov [rcx+d], imm32 */
            long long disp = 0;
            int modrm = q[1];
            q += 2;
            if (modrm == 0x41) { disp = (signed char)q[0]; q += 1; } else if (modrm == 0x81) { disp = *(const int *)q; q += 4; }
            if (disp == 0) { *x0 = w ? (long long)*(const int *)q : (long long)*(const unsigned *)q; *sets_x0 = 1; }
            q += 4; stores++; p = q; continue;
        }
        if (w && q[0] == 0x83 && q[1] == 0x21 && q[2] == 0x00) { *x0 = 0; *sets_x0 = 1; stores++; p = q + 3; continue; }   /* and qword [rcx], 0 */
        if (w && q[0] == 0xB8) { rax = *(const long long *)(q + 1); p = q + 9; continue; }      /* movabs rax, imm64 */
        if (!w && q[0] == 0xB8) { rax = *(const unsigned *)(q + 1); p = q + 5; continue; }      /* mov eax, imm32 */
        if (!w && q[0] == 0x31 && q[1] == 0xC0) { rax = 0; p = q + 2; continue; }               /* xor eax, eax */
        if (w && q[0] == 0x89 && q[1] == 0x01) { *x0 = rax; *sets_x0 = 1; stores++; p = q + 2; continue; }   /* mov [rcx], rax */
        if (!w && q[0] == 0x0F && q[1] == 0x57 && q[2] == 0xC0) { p = q + 3; continue; }        /* xorps xmm0, xmm0 */
        if (!w && q[0] == 0x0F && (q[1] == 0x11 || q[1] == 0x29) && (q[2] == 0x41 || q[2] == 0x81)) {   /* movups/movaps [rcx+d], xmm0 */
            p = q + (q[2] == 0x41 ? 4 : 7); stores++; continue;
        }
        return 0;
    }
    return 0;
}

static int audit_listed(const char *name) {
    int lo = 0, hi = (int)(sizeof audit_whitelist / sizeof audit_whitelist[0]) - 1;
    while (lo <= hi) {                                       /* the generated list is sorted with strcmp */
        int mid = (lo + hi) / 2, r = strcmp(audit_whitelist[mid], name);
        if (r == 0) return 1;
        if (r < 0) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
}

static int g_strict = -1;                  /* 0 off, 1 stop, 2 report, 3 path (stop at the first call of an open row), 4 pathreport */
static int g_audit_started, g_audit_hostfn_bad;   /* before audit_startup, host-function findings are only counted, so the whole list is printed */
static int audit_mode(void) {
    if (g_strict < 0) {
        const char *e = getenv("SSBU_STRICT");
        g_strict = !e || !e[0] || !strcmp(e, "0") ? 0 : !strcmp(e, "report") ? 2 : !strcmp(e, "path") ? 3 : !strcmp(e, "pathreport") ? 4 : 1;
    }
    return g_strict;
}

static int audit_strict_on(void) { return audit_mode() == 1 || audit_mode() == 3; }
static int audit_open(const char *name) {
    int lo = 0, hi = (int)(sizeof audit_openlist / sizeof audit_openlist[0]) - 1;
    while (lo <= hi) {                                       /* the generated list is sorted with strcmp */
        int mid = (lo + hi) / 2, r = strcmp(audit_openlist[mid], name);
        if (r == 0) return 1;
        if (r < 0) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
}
static int audit_path_hostfn(const char *name) { return audit_mode() >= 3 && audit_open(name); }
static volatile LONG g_audit_path_hits;
static void audit_path_hit(const char *list, const char *name, uint64_t from) {
    InterlockedIncrement(&g_audit_path_hits);
    printf("STRICT(path): %s \"%s\" was called (from 0x%llx) and its audit row is open (plan\\fake_audit.csv)\n", list, name, (unsigned long long)from);
    trace_printf("STRICT(path): %s \"%s\" called, audit row open\n", list, name);
    if (g_strict == 3) { printf("STRICT(path): stopping (SSBU_STRICT=pathreport lists the calls without stopping)\n"); fflush(stdout); report_and_exit(5); }
}
static void audit_describe(char *buf, size_t size, int kind, long long x0, int sets) {
    if (kind == 1) snprintf(buf, size, "empty body");
    else if (sets) snprintf(buf, size, "only returns the constant 0x%llx", (unsigned long long)x0);
    else snprintf(buf, size, "only stores constants");
}

/* A run-time host function (vtable slot, NVN entry point) was handed out: check it. */
static void audit_hostfn(const char *name, ImportFn fn) {
    long long x0; int sets, kind;
    char what[96];
    if (!audit_mode() || audit_mode() >= 3 || !fn) return;
    kind = audit_trivial(fn, &x0, &sets);
    if (!kind || audit_listed(name)) return;
    audit_describe(what, sizeof what, kind, x0, sets);
    printf("STRICT: run-time host function \"%s\" is bound to a do-nothing handler (%s) that the audit does not white-list\n", name, what);
    trace_printf("STRICT: run-time host function \"%s\": %s\n", name, what);
    g_audit_hostfn_bad++;
    if (g_strict == 1 && g_audit_started) { printf("STRICT: stopping (SSBU_STRICT=report lists everything without stopping)\n"); fflush(stdout); ExitProcess(5); }
}

static void audit_write(const char *path, int with_counts) {
    FILE *f = fopen(path, "w");
#ifdef _WIN32
    uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
#else
    uintptr_t base = plat_module_base(NULL);
#endif
    if (!f) { printf("audit: cannot write %s\n", path); return; }
    fprintf(f, "# list\tname\tcalls\thandler_rva\tkind\tx0\tdata_redirect\n");
    for (int i = 0; i < dyn_sym_count; i++) {
        long long x0 = 0; int sets = 0, kind;
        if (dyn_syms[i].defined || !dyn_syms[i].name[0]) continue;
        kind = g_handlers[i] ? audit_trivial(g_handlers[i], &x0, &sets) : -1;
        fprintf(f, "import\t%s\t%llu\t%llx\t%d\t%s%llx\t%d\n", dyn_syms[i].name, with_counts ? g_import_calls[i] : 0ull,
                g_handlers[i] ? (unsigned long long)((uintptr_t)g_handlers[i] - base) : 0ull, kind, sets ? "" : "-", (unsigned long long)x0,
                (int)(g_import_addr && g_import_addr[i]));
    }
    for (int i = 0; i < g_hostfn_count; i++) {
        long long x0 = 0; int sets = 0;
        int kind = g_hostfn[i].fn ? audit_trivial(g_hostfn[i].fn, &x0, &sets) : -1;
        fprintf(f, "hostfn\t%s\t%lld\t%llx\t%d\t%s%llx\t0\n", g_hostfn[i].name, with_counts ? (long long)g_hostfn[i].calls : 0ll,
                g_hostfn[i].fn ? (unsigned long long)((uintptr_t)g_hostfn[i].fn - base) : 0ull, kind, sets ? "" : "-", (unsigned long long)x0);
    }
    fclose(f);
}

static void audit_exit_counts(void) {
    const char *p = getenv("SSBU_AUDIT_COUNTS");
    if (p && p[0]) audit_write(p, 1);
}

/* Called by boot.c after the last registration. */
void audit_startup(void) {
    const char *dump = getenv("SSBU_AUDIT_DUMP");
    int bad = 0, trivial = 0, listed = 0, unbound = 0;
    for (int i = 0; i < dyn_sym_count; i++) {
        long long x0; int sets, kind;
        char what[96];
        const char *name = dyn_syms[i].name;
        if (dyn_syms[i].defined || !name[0]) continue;
        if (!g_handlers[i]) {
            if (g_import_addr && g_import_addr[i]) continue;         /* data symbol with its real value (sdkdata.c, C++ runtime tables) */
            unbound++;
            if (audit_listed(name)) { listed++; continue; }
            bad++;
            if (audit_mode() == 1 || audit_mode() == 2) printf("STRICT: import \"%s\" has no handler and no data (a call would return 0)\n", name);
            continue;
        }
        kind = audit_trivial(g_handlers[i], &x0, &sets);
        if (!kind) continue;
        trivial++;
        if (audit_listed(name)) { listed++; continue; }
        bad++;
        if (audit_mode() == 1 || audit_mode() == 2) { audit_describe(what, sizeof what, kind, x0, sets); printf("STRICT: import \"%s\" is bound to a do-nothing handler (%s)\n", name, what); }
    }
    { void symidx_report(void); symidx_report(); }     /* (round 14) the name indexes' self-check (SSBU_SYMIDX_CHECK=1) */
    printf("fake audit: %d imports bound to do-nothing handlers, %d without handler or data; %d white-listed as correct by semantics, %d NOT white-listed%s\n",
           trivial, unbound, listed, bad, audit_mode() ? "" : " (SSBU_STRICT=1 lists them and stops)");
    if (dump && dump[0]) { audit_write(dump, 0); fflush(stdout); ExitProcess(0); }
    if (audit_mode() >= 3) {
        int open_n = 0;
        g_import_open = calloc((size_t)dyn_sym_count, 1);
        for (int i = 0; i < dyn_sym_count; i++)
            if (!dyn_syms[i].defined && dyn_syms[i].name[0] && audit_open(dyn_syms[i].name)) { g_import_open[i] = 1; open_n++; }
        printf("STRICT(path): %d imports have an open audit row; the run %s at the first one that is called\n", open_n, g_strict == 3 ? "stops" : "reports");
    }
    g_audit_started = 1;
    bad += g_audit_hostfn_bad;
    if (bad && audit_mode() == 1) {
        printf("STRICT: %d binding(s) are neither real nor proven correct: stopping. See plan\\FAKE_AUDIT.md; regenerate the list with python tools_audit\\fake_census.py\n", bad);
        fflush(stdout);
        ExitProcess(5);
    }
}

/* (0.2.79) SSBU_LOG_FLUSH (default 1; 0 = as 0.2.78; SSBU_ARENA_EXIT_REPORT=0, the launcher's switch for its report of a game that died
 * without the crash handler, also = as 0.2.78): the game log is stdout, which cmd.exe sends to build\game.log; it was unbuffered from the
 * start of main until 0.2.84 (since 0.2.85 a 64 KB buffer written out every 50 ms by a helper, boot.c stdout_setup, and at every
 * fflush(stdout); r1's LOG flushes too), so each line is in the file (the system's cache) at most ~50 ms after it is printed
 * and survives any death of the process (fast-fail, heap corruption, stack overflow, a kill). What a crash of Windows itself (a driver,
 * power) can still lose is the part not yet written to the disk: while an online fight runs (rb_rollback.c rbg_step, every pass), at most
 * once per second, a small helper thread is woken to write the log file to the disk (FlushFileBuffers). On the game's threads: one tick
 * compare per pass and a SetEvent per second; the disk write runs on the helper (below normal priority). Only when stdout is a disk file. */
#ifdef _WIN32
static HANDLE g_lf_ev, g_lf_out; static volatile LONG64 g_lf_n;
static DWORD WINAPI lf_main(void *p) { (void)p; for (;;) { WaitForSingleObject(g_lf_ev, INFINITE); FlushFileBuffers(g_lf_out); InterlockedIncrement64(&g_lf_n); } }
void log_flush_tick(void) {
    static int on = -1; static ULONGLONG last;
    if (on < 0) {
        const char *e = getenv("SSBU_LOG_FLUSH"), *x = getenv("SSBU_ARENA_EXIT_REPORT");
        on = !(e && e[0] == '0') && !(x && x[0] == '0');
        g_lf_out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (on && (!g_lf_out || g_lf_out == INVALID_HANDLE_VALUE || GetFileType(g_lf_out) != FILE_TYPE_DISK)) on = 0;
        if (on) { HANDLE t = NULL; g_lf_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
                  if (g_lf_ev) t = CreateThread(NULL, 64 << 10, lf_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
                  if (t) { SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(t); } else on = 0; }
        printf("log: SSBU_LOG_FLUSH %s\n", on ? "on: the game log is written to the disk at most once per second while an online fight runs" : "off (as 0.2.78)");
    }
    if (!on) return;
    ULONGLONG now = GetTickCount64();
    if (now - last < 1000) return;
    last = now; SetEvent(g_lf_ev);
}
long long log_flush_count(void) { return g_lf_n; }
#else
void log_flush_tick(void) {}
long long log_flush_count(void) { return 0; }
#endif

/* (round 19, memory map) SSBU_MEMTAG=1 (default off: nothing is logged): one line "memtag: <owner> <base> <bytes>" per big block the
 * runtime reserves or allocates itself (guest windows' shadow, ring pool and tables, fiber pool, Vulkan memory blocks, ...), so an outside
 * map of the process (neon93/r19/memmap.py: VirtualQueryEx + QueryWorkingSet, grouped by allocation base) can name the owner of each one. */
void rt_memtag(const char *owner, const void *p, unsigned long long n) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SSBU_MEMTAG"); on = e && e[0] == '1'; }
    if (!on || !p) return;
    printf("memtag: %s %p %llu\n", owner, p, n); fflush(stdout);
}
