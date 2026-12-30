"""The classic Arena menu: the game's own menus (main menu and its sub-menus) with their layout, buttons and navigation,
recoloured in the Arena palette (menu_recolor.py), the right-hand side bar hidden, and the main menu's buttons given
the Arena destinations (menu_actions_classic.py): Smash, Spirits (closed), Online Ranked, Online LDN, Settings (the Vault)
and Exit (the eShop button). A loose-file override built from the owner's
dump (nothing of the game in this repository), like prepare_menu.py.

    python tools/ui/prepare_menu_classic.py [--out DIR] [--region N] [--arc data.arc] [--build DIR]

(0.2.50) --build: the install's build folder (default: scripts/build_location.py, i.e. build_location.txt or <repo>/build).
Before, the dump and the language were always read from <repo>/build: an install in another folder (the installer's
"Install location") never got the Arena menu (state.json not found) and the game started with the original menu.
The last file written is arena_menu.json (MARKER): the files made, their sizes, the region; the launcher checks it.
    python tools/ui/menu_probe.py --tag classic --loose build/characters_ui_classic
"""
import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.append(str(REPO / 'scripts'))
import build_location  # noqa: E402  (0.2.50) the install's build folder, not always <repo>/build
import bflyt_patch
import menu_actions_classic
import menu_recolor
import menu_shapes
from PIL import Image
import menu_textures
import msbt_patch
from lua_chunk import Chunk
from prepare_menu import Arc
from texture_surface import replace_rgba, replace_sarc_member

MAIN = 'ui/layout/menu/main_menu/main_menu/layout.arc'
SIDEBAR = 'ui/layout/menu/pallet_menu/pallet_menu/layout.arc'
FOOTER = 'ui/layout/menu/main_menu_footer/main_menu_footer/layout.arc'
MESSAGES = 'ui/message/msg_menu.msbt'
SCRIPTS = 'ui/script/menu/main/'
MARKER = 'arena_menu.json'      # (0.2.50) written last: the launcher (Core.ArenaMenuOk) checks the files it names
MARKER_VERSION = 8              # (0.2.53) 2: the elo texts below too; (22/11) 3: the Peak / Mastery Points labels; 4: the rank emblems; 5: the label slot; 6: the tile "Online Matchmaking" named "Online Ranked" again; 7: Spirits again instead of Battle Arena (the launcher makes the menu again for an older marker)
# (0.2.53, ranked elo per fighter, PHASE 2: on by default since 0.2.54) with SSBU_ONLINE_ELO_UI (=0 off) the game's own Global Smash Power panel shows the
# elo (runtime online_elo.c) and its name becomes "Arena Elo". Written from the player's own message files into characters/arena_elo_text
# (beside arena_menu), a folder the loose-file layer leaves out with SSBU_ONLINE_ELO_UI=0 (the game's own texts). Labels read off the game's msg_common / msg_melee (results item, the
# character select's "GSP" and "Roster GSP"); a label a region does not have is skipped. Nothing of the game is in this file.
ELO_DIR = 'arena_elo_text'
# (22/11, SSBU_RANK_LABEL) the select panel's row label "Elo" is followed by 32 spaces: a fixed-length slot the launcher overwrites at
# PLAY with "Elo - <tier>" (tools/launcher/arena/Mastery.cs RankLabel), so the file's sizes never change; trailing spaces do not show
ELO_TEXT = {'ui/message/msg_common.msbt': {'cmn_world_pw': 'Arena Elo'},
            'ui/message/msg_melee.msbt': {'mel_result_item_36': 'Arena Elo', 'mel_chara_select_world_pw': 'Elo' + ' ' * 32,
                                          'mel_chara_select_synthesize_world_pw': 'Mastery Points', 'mel_chara_select_highest_score': 'Peak'}}
# (22/11, runtime online_mastery.c SSBU_MASTERY_PANEL) the Online select's GSP panel: row 2 ("No.1" + "Elo") is the account's peak rating -> "Peak",
# row 3 ("Roster Elo") the fighter's mastery points -> "Mastery Points"
NAVY = '0a1424ff'                                     # the launcher's page background


def _accent_hex():
    r, g, b = menu_recolor._accent_linear()             # materials are linear values (menu_recolor.recolour_rgb)
    return '%02x%02x%02xff' % (r, g, b)


EDIT_MAIN = {
    'main_menu.bflyt': {'bg': {'material_white': NAVY, 'material_black': NAVY, 'vertex_colors': [NAVY] * 4},
                        'set_parts_text_scroll': {'visible': False}},     # the news ticker (it named the side bar's ZR)
    # the selected tile's highlight (white in the game, shown by main_menu_btn3_00_OnOff): the launcher's accent
    'main_menu_btn3_00.bflyt': {'high_light': {'material_white': _accent_hex()}},
}
# the side bar is moved off the screen, not hidden: its native controller still runs the Local Wireless and Options
# commands for the Arena buttons (competitive.c), and it reports them done only after its own animations
# The tiles (layout units: 1920 x 1080, centre 0, y up), drawn by menu_shapes.py. Online LDN is Smash's tile mirrored
# (its cut for the centre circle on the left), cut straight on the right; Online Ranked is cut straight on the right
# too. Settings and Exit are rectangles in the column on their right, Settings level with LDN (and Smash), Exit with
# Online Ranked. A pane is (centre x, centre y, width, height); their selection cursors (window panes of the centre
# layout) are centred on the new tiles.
RIGHT_EDGE = 690                                     # LDN's and Online Ranked's right edge
COL_LEFT, COL_RIGHT = 719, 940                       # the Settings / Exit column
TOP, MID_BOTTOM, LOW_TOP, BOTTOM = 423, -66, -95, -434   # Smash's top and bottom, Spirits' top and bottom
# (0.2.8, measured at 1920 x 1080, 1 unit = 1 pixel: Smash's and Spirits' tiles are the game's, their gap 29; every
# other gap made 29 too: Settings and Exit 29 right of LDN and Online Ranked, Online Ranked 29 right of Spirits, and
# the lower row level with Spirits. The gaps were 29 / 49 / 52 between the rows and 30 / 42 between the columns)
CIRCLE_X = 6                                         # the centre circle's x (the centre of Smash's cut, measured)
LDN_PANE = (2 * CIRCLE_X + 514, 178, 1000, 560)      # Smash's mask (-514, 178) mirrored about the circle
LDN_LEFT = 2 * CIRCLE_X + 45                         # (Smash's visible right edge is -45)
RANKED_PANE = (311, -274, 872, 384)                  # the game's
_cw, _cx = COL_RIGHT - COL_LEFT, (COL_LEFT + COL_RIGHT) / 2
SET_PANE = (_cx, (TOP + MID_BOTTOM) / 2, _cw, TOP - MID_BOTTOM)
EXIT_PANE = (_cx, (LOW_TOP + BOTTOM) / 2, _cw, LOW_TOP - BOTTOM)
EXIT_CURSOR = 14                                     # Exit's bright border: 7 outside the tile on every side
CURSOR_BAND = 19                                     # the bright band's width (Smash's cursor's, measured)
ESHOP_GROUP = (158, -615)                            # the eShop group's offset (Exit's panes are inside it)
LDN_X = 515                                          # LDN's button (its icon and name), right of the centre circle
RANKED_LEFT = -106                                   # Online Ranked's visible left edge (Spirits' right edge is -136)
SETTINGS_BG = 105
SPIRITS_BG, SPIRITS_DIM = 36, 150                     # the closed tile: its art and its icon and name (alpha, of 255)
LDN_LINE = -45                                       # Online / LDN: the gap between the lines 60% smaller (measured)
RING = (6, 36, 280)                                  # the centre circle's ring: Spirits' cut (centre, radius; measured)
FONT_CLOSED = [46, 109]                               # the closed tile's two lines
FONT = [62, 146.9]                                   # every tile's name: Online Ranked's height, narrower
_lx, _ly, _lw, _lh = (LDN_LEFT + RIGHT_EDGE) / 2, (TOP + MID_BOTTOM) / 2, RIGHT_EDGE - LDN_LEFT, TOP - MID_BOTTOM
_sx, _sy, _sw, _sh = SET_PANE
_ex, _ey, _ew, _eh = EXIT_PANE
_rx, _rw = (RANKED_LEFT + RIGHT_EDGE) / 2, RIGHT_EDGE - RANKED_LEFT
_ry, _rh = (LOW_TOP + BOTTOM) / 2, LOW_TOP - BOTTOM


def _hits(hw, hh, x=0, y=0):
    """the button's six hit points (main_menu_btn3_00 hit_00..05) as a hw x hh half-size rectangle centred on (x, y): the
    d-pad selector compares them (a tile counts as above another only when it is wholly above its hit points)"""
    corners = [(-hw, hh), (hw, hh), (hw, 0), (hw, -hh), (0, -hh), (-hw, -hh)]
    return {'hit_%02d' % i: {'pos': [x + cx, y + cy]} for i, (cx, cy) in enumerate(corners)}


_font = {'txt_on': {'font_size': FONT}, 'txt_off': {'font_size': FONT}}
# Smash's button keeps the part's own text panes, drawn smaller: the same height there is 1.29 x FONT
EDIT_MAIN['main_menu_btn3_00.bflyt'].update({k: {'font_size': [v * 1.29 for v in FONT]} for k in ('txt_on', 'txt_off')})
# the half-circle beside each tile (lit white when selected, under the centre circle's ring in the game): none
EDIT_MAIN['main_menu_btn3_00.bflyt']['circle_position'] = {'scale': [0, 0]}
EDIT_MAIN['main_menu.bflyt'].update({
    # (0.2.95) Spirits is closed and must look so at once: its art nearly dark, a padlock (ICONS), its icon and name dimmed, and
    # "Not in Arena" under the name (LABELS), laid out as Online / Rooms
    'set_parts_bg_spirits': {'alpha': SPIRITS_BG},
    'set_parts_btn_spirits': {'alpha': SPIRITS_DIM, 'parts': {
        'icon_positoin': {'pos': [11, 44], 'scale': [0.62, 0.62]}, 'txt_position': {'pos': [10, -72]},
        'txt_on': {'font_size': FONT_CLOSED, 'line_space': LDN_LINE}, 'txt_off': {'font_size': FONT_CLOSED, 'line_space': LDN_LINE}}},
    'mask_other': {'pos': LDN_PANE[:2], 'size': LDN_PANE[2:]},
    'null_btn_other': {'pos': [LDN_X, _ly]},
    # the frame and hit box on the tile, offset from the button (which stays right of the centre circle)
    'set_parts_btn_other': {'parts': dict({'frame': {'pos': [LDN_PANE[0] - LDN_X, LDN_PANE[1] - _ly], 'size': LDN_PANE[2:]},
                                           # its name on two lines: the icon higher, the name lower
                                           'icon_positoin': {'pos': [-61, 60]}, 'txt_position': {'pos': [-58, -80]},
                                           'txt_on': {'font_size': FONT, 'line_space': LDN_LINE},
                                           'txt_off': {'font_size': FONT, 'line_space': LDN_LINE},
                                           'circle_position': {'scale': [0, 0]}},
                                          **_hits(_lw / 2, _lh / 2, _lx - LDN_X))},
    'mask_colle': {'pos': [_sx, _sy], 'size': [_sw, _sh], 'alpha': 255},
    'set_parts_bg_colle': {'alpha': SETTINGS_BG},   # the Vault's art is lighter than the others' (over the black page)
    # Settings at scale 1, its frame the tile; its icon (above the centre) and name (below) smaller inside the button
    # (the button's blink_scale is offset -17, 2 in this tile; the part's icon sits 149 above icon_positoin)
    'null_btn_colle': {'pos': [_sx, _sy]},
    'set_parts_btn_colle': {'pos': [0, 0], 'size': [_sw, _sh], 'parts': {
        'frame': {'pos': [0, 0], 'size': [_sw, _sh]},
        'icon_positoin': {'pos': [17, 50 - 149 * 0.75], 'scale': [0.75, 0.75]},
        'txt_position': {'pos': [17, -100], 'scale': [0.38, 0.38]},
        'txt_on': {'font_size': FONT, 'size': [600, 96]},
        'txt_off': {'font_size': FONT, 'size': [600, 96]},
        'circle_position': {'scale': [0, 0]},
        **_hits(_sw / 2, _sh / 2),
    }},
    # Exit: its mask and button on the rectangle (inside the eShop group), the frame and hit box the tile's
    'mask_eshop': {'pos': [_ex - ESHOP_GROUP[0], _ey - ESHOP_GROUP[1]], 'size': [_ew, _eh]},
    'set_parts_btn_eshop': {'pos': [_ex - ESHOP_GROUP[0], _ey - ESHOP_GROUP[1]], 'parts': {
        'frame': {'pos': [0, 0], 'size': [_ew, _eh]}, 'icon_positoin': {'pos': [45, -40]},
        # its name (hidden in the game, an eShop tile): shown, read from mnu_top_notices (the hidden news ticker's;
        # its own label, mnu_top_online, is Online Ranked's) under the icon
        'txt_position': {'visible': True, 'pos': [40, -110], 'scale': [0.42, 0.42]},
        'txt_sdw': {'scale': [0, 0]},      # (0.2.8: the eShop name's shadow lit a band across the tile behind Exit's name)
        'txt_on': {'font_size': FONT, 'size': [600, 96], 'text_id': ['mnu_top_online', 'mnu_top_notices']},
        'txt_off': {'font_size': FONT, 'size': [600, 96], 'text_id': ['mnu_top_online', 'mnu_top_notices']},
        **_hits(_ew / 2, _eh / 2)}},
    # Online Ranked: the frame is redrawn on its own pane (menu_shapes); its hit box ends at the straight edge
    'set_parts_btn_online': {'parts': dict(_font, **_hits(_rw / 2, (LOW_TOP - BOTTOM) / 2, _rx - RANKED_PANE[0], (LOW_TOP + BOTTOM) / 2 - RANKED_PANE[1]))},
})
# the help line above the tiles: the footer moved up by its height plus the screen's (its bar then fills the top band)
EDIT_FOOTER = {'main_menu_footer.bflyt': {'RootPane': {'pos': [0, 966]}}}
# the cursors, centred on their tiles (the game's extend past the screen's edge)
EDIT_MAIN['main_menu_lct_center_00.bflyt'] = {
    # (0.2.8) every cursor as Smash's own (the reference): its bright band 19 wide, its outer edge 7 outside the tile's.
    # Measured at 1920 x 1080 (1 unit = 1 pixel) and moved by what each was off (a window's frames keep their size, so
    # a change of its size moves its band by as much). LDN's was 8 too far right and 13 short at the bottom
    # (its top, as Smash's, 10 above the tile: under the help bar 11 of its band show)
    'other_crs_square_01': {'pos': [_lx - 4, _ly - 27.5]},
    'sel_csr_blink_04': {'size': [_lw + 40, _lh + 59]}, 'sel_csr_hl_00_add_03': {'size': [_lw + 40, _lh + 59]},
    'sel_csr_hl_01_add_03': {'size': [_lw + 40, _lh + 59]},
    'other_crs_00': {'pos': [_lx - 4, _ly - 27.5], 'size': [_lw + 50, _lh + 69]},
    # Settings' 6 too narrow on each side, 5 too high at the top and 7 too low at the bottom
    'collection_crs_square_01': {'pos': [_sx - 9, _sy - 27.5]},
    'sel_csr_blink_07': {'size': [_sw + 50, _sh + 59]}, 'sel_csr_hl_00_add_06': {'size': [_sw + 50, _sh + 59]},
    'sel_csr_hl_01_add_06': {'size': [_sw + 50, _sh + 59]},
    'collection_crs_00': {'pos': [_sx - 9, _sy - 27.5], 'size': [_sw + 60, _sh + 69]},
    # Spirits' (the game's) reached 29 below its tile (the game's footer used to cover it) and 6 too far right
    'spirits_crs_square_00': {'pos': [-561 - 3, -306 + 11.5]},
    **{w: {'size': [911 - 6, 426 - 21]} for w in ('sel_csr_blink_00', 'sel_csr_hl_00_add_00', 'sel_csr_hl_01_add_00')},
    'spirit_crs_00': {'pos': [-566 - 3, -305 + 11.5], 'size': [916 - 6, 426 - 21]},
    # the pointer from the centre circle to the selected tile (white tab, its black backing, the arrow): LDN's is
    # Smash's mirrored, Online Ranked's Spirits' mirrored (x 0 is the circle's centre in this layout; measured on
    # screen: Ranked's tab centre (201, -156) mirrors Spirits' (-182, -154) about the circle's centre x 8)
    # (each quad mirrored about its centre: the white tabs are anchored at a corner, made centred here)
    **{pane: {'material_like': ['main_menu_lct_center_00.bflyt', like], 'texture_uv': True, 'pos': pos, 'size': size,
              'scale': [-1, 1], 'origin': 0}
       for pane, like, pos, size in (('pic_02', 'pic_00', [176, 101], [260, 412]),
                                     ('pic_03', 'pic_01', [204, -194], [132, 132]), )},
    'other_arrow': {'rotate': 180 + 27.2},
    # (their black backings, Smash's and Spirits' mirrored, covered the new tiles' names: none)
    'black_07': {'scale': [0, 0]}, 'black_00': {'scale': [0, 0]},
    # (0.2.8) Settings is not beside the centre circle (Online LDN is between them): no pointer, like Exit; the selected
    # tile's bright border says it. The Vault's black backing lay across Online LDN's name, its white tab pointed at
    # nothing, and its black arrow is only seen on that white tab
    'black_08': {'scale': [0, 0]}, 'pic_04': {'scale': [0, 0]}, 'collection_arrow': {'scale': [0, 0]},
    'online_arrow': {'rotate': 180 - 43},
    # Online Ranked's: the game's three-band border (a straight and a slanted frame) made Settings' one-band window
    # (CURSOR_LIKE: its texture, one frame for four corners, 80 wide), mirrored as Settings' is, and placed as Settings'
    # on its tile; its glow windows (scaled 1.05 in the game) likewise
    'online_crs_square_00': {'pos': [_rx - 9, _ry - 29]},
    **{w: {'size': [(_rw + 50) / 1.05, (_rh + 56) / 1.05], 'window_frames': [32, 32, 32, 32]}      # (scaled 1.05: the border's size)
       for w in ('sel_csr_blink_09', 'sel_csr_hl_00_add_09', 'sel_csr_hl_00_add_08')},
    'online_crs': {'pos': [_rx - 9, _ry - 29], 'size': [_rw + 60, _rh + 66], 'scale': [-1, 1], 'window_frames': [80, 80, 80, 80]},
    # Exit's cursor: its windows (at (493, -95) in their square, scaled 1.05) its dark rim, one-frame windows like
    # Settings' (cursor_like; measured 20 x 24 smaller and 10, 30 off); its bright border the eshop_crs picture, its
    # texture redrawn as a rectangle (tile_shapes); its glow and name balloon are not used
    # (0.2.8: its band lay wholly outside the tile, 14 wide, so the tile's own line showed inside it: now 19 wide, 7 out)
    'echop_crs_square_01': {'pos': [_ex - 493 - 9, _ey + 95 - 29]},
    **{w: {'size': [(_ew + 50) / 1.05, (_eh + 56) / 1.05], 'window_frames': [32, 32, 32, 32]}
       for w in ('sel_csr_blink_11', 'sel_csr_hl_00_add_11', 'sel_csr_hl_00_add_12')},
    'eshop_crs': {'pos': [_ex - 9, _ey - 29], 'size': [_ew + EXIT_CURSOR, _eh + EXIT_CURSOR],   # (9, 29 off: measured)
                  'material_white': '2a9bffff', 'texture_uv': True},    # Settings' cursor colour (measured)
    'eshop_glow': {'scale': [0, 0]},
    'bg_bln': {'scale': [0, 0]}, 'txt_eshop': {'scale': [0, 0]},     # (nul_bln's own scale is animated)
}
HIDE_SIDEBAR = {'pallet_menu.bflyt': {'RootPane': {'pos': [4000, 0]}}}
# the buttons' icons (BC4 masks, normal and glow): authored in menu_textures.icon, or another icon of the same archive
# (the online menu's options gear, read from the owner's dump)
ICONS = {'spirits': 'lock', 'online': 'ranked', 'other': 'wireless',
         'colle': 'online_top_btn3_02_icon_off^s', 'eshop': 'power'}
# names and help lines, by the message file's region (2 US English, 5 UK English, 10 Italian)
LABELS = {
    'it': {'mnu_top_spirits': 'Spiriti' + chr(10) + 'Non in Arena',
           'mnu_top_help_spirits': 'Gli Spiriti non fanno parte di SSBU Arena.',
           'mnu_top_online': 'Online Ranked', 'mnu_top_help_online': 'Classificate 1v1 online: trova un avversario, elo per personaggio, con il rollback.',
           'mnu_top_other': 'Online' + chr(10) + 'Rooms', 'mnu_top_help_other': 'Stanze online con gli altri giocatori, con il rollback.',
           'mnu_top_collection': 'Impostazioni', 'mnu_top_help_collection': 'Impostazioni del gioco. Dentro, premi + per le impostazioni di SSBU Arena.',
           'mnu_top_tip_eshop': 'Esci', 'mnu_top_notices': 'Esci', 'mnu_top_help_eshop': 'Chiudi SSBU Arena.'},
    'en': {'mnu_top_spirits': 'Spirits' + chr(10) + 'Not in Arena',
           'mnu_top_help_spirits': 'Spirits are not part of SSBU Arena.',
           'mnu_top_online': 'Online Ranked', 'mnu_top_help_online': 'Ranked 1v1 online: find an opponent, an elo per fighter, with rollback.',
           'mnu_top_other': 'Online' + chr(10) + 'Rooms', 'mnu_top_help_other': 'Online rooms with other players, with rollback.',
           'mnu_top_collection': 'Settings', 'mnu_top_help_collection': "The game's settings. Inside, press + for the SSBU Arena settings.",
           'mnu_top_tip_eshop': 'Exit', 'mnu_top_notices': 'Exit', 'mnu_top_help_eshop': 'Close SSBU Arena.'},
    'fr': {'mnu_top_spirits': 'Esprits' + chr(10) + 'Pas dans Arena',
           'mnu_top_help_spirits': 'Les esprits ne font pas partie de SSBU Arena.',
           'mnu_top_online': 'Online Ranked', 'mnu_top_help_online': 'Classé 1v1 en ligne : trouvez un adversaire, un elo par combattant, avec le rollback.',
           'mnu_top_other': 'Online' + chr(10) + 'Rooms', 'mnu_top_help_other': 'Salles en ligne avec les autres joueurs, avec le rollback.',
           'mnu_top_collection': 'Paramètres', 'mnu_top_help_collection': "Paramètres du jeu. À l'intérieur, appuyez sur + pour les paramètres de SSBU Arena.",
           'mnu_top_tip_eshop': 'Quitter', 'mnu_top_notices': 'Quitter', 'mnu_top_help_eshop': 'Fermer SSBU Arena.'},
    'es': {'mnu_top_spirits': 'Espíritus' + chr(10) + 'No en Arena',
           'mnu_top_help_spirits': 'Los espíritus no forman parte de SSBU Arena.',
           'mnu_top_online': 'Online Ranked', 'mnu_top_help_online': 'Clasificatoria 1v1 en línea: encuentra un rival, un elo por luchador, con rollback.',
           'mnu_top_other': 'Online' + chr(10) + 'Rooms', 'mnu_top_help_other': 'Salas en línea con otros jugadores, con rollback.',
           'mnu_top_collection': 'Ajustes', 'mnu_top_help_collection': 'Ajustes del juego. Dentro, pulsa + para los ajustes de SSBU Arena.',
           'mnu_top_tip_eshop': 'Salir', 'mnu_top_notices': 'Salir', 'mnu_top_help_eshop': 'Cerrar SSBU Arena.'},
    'de': {'mnu_top_spirits': 'Geister' + chr(10) + 'Nicht in Arena',
           'mnu_top_help_spirits': 'Die Geister sind kein Teil von SSBU Arena.',
           'mnu_top_online': 'Online Ranked', 'mnu_top_help_online': 'Ranglistenkämpfe 1v1 online: finde einen Gegner, ein Elo pro Kämpfer, mit Rollback.',
           'mnu_top_other': 'Online' + chr(10) + 'Rooms', 'mnu_top_help_other': 'Online-Räume mit anderen Spielern, mit Rollback.',
           'mnu_top_collection': 'Optionen', 'mnu_top_help_collection': 'Die Spieloptionen. Drücke darin +, um die Einstellungen von SSBU Arena zu öffnen.',
           'mnu_top_tip_eshop': 'Beenden', 'mnu_top_notices': 'Beenden', 'mnu_top_help_eshop': 'SSBU Arena schließen.'},
    'nl': {'mnu_top_spirits': 'Spirits' + chr(10) + 'Niet in Arena',
           'mnu_top_help_spirits': 'Spirits maken geen deel uit van SSBU Arena.',
           'mnu_top_online': 'Online Ranked', 'mnu_top_help_online': 'Ranked 1v1 online: vind een tegenstander, een elo per vechter, met rollback.',
           'mnu_top_other': 'Online' + chr(10) + 'Rooms', 'mnu_top_help_other': 'Online kamers met andere spelers, met rollback.',
           'mnu_top_collection': 'Opties', 'mnu_top_help_collection': 'De opties van het spel. Druk daarin op + voor de instellingen van SSBU Arena.',
           'mnu_top_tip_eshop': 'Afsluiten', 'mnu_top_notices': 'Afsluiten', 'mnu_top_help_eshop': 'SSBU Arena afsluiten.'},
    'ru': {'mnu_top_spirits': 'Духи' + chr(10) + 'Нет в Arena',
           'mnu_top_help_spirits': 'Духи не входят в SSBU Arena.',
           'mnu_top_online': 'Online Ranked', 'mnu_top_help_online': 'Рейтинговые бои 1v1 онлайн: найдите соперника, эло для каждого бойца, с роллбэком.',
           'mnu_top_other': 'Online' + chr(10) + 'Rooms', 'mnu_top_help_other': 'Онлайн-комнаты с другими игроками, с роллбэком.',
           'mnu_top_collection': 'Настройки', 'mnu_top_help_collection': 'Настройки игры. Внутри нажмите +, чтобы открыть настройки SSBU Arena.',
           'mnu_top_tip_eshop': 'Выход', 'mnu_top_notices': 'Выход', 'mnu_top_help_eshop': 'Закрыть SSBU Arena.'},
}
# the message file's regions (data.arc ui/message, checked by their Vault name) -> the game language and LABELS' key;
# Japanese (1), Korean (12) and Chinese (13, 14) are left out: the open-source fonts have none of their characters
REGIONS = {2: ('en-US', 'en'), 3: ('fr-CA', 'fr'), 4: ('es-419', 'es'), 5: ('en-GB', 'en'), 6: ('fr', 'fr'), 7: ('es', 'es'),
           8: ('de', 'de'), 9: ('nl', 'nl'), 10: ('it', 'it'), 11: ('ru', 'ru')}


# Exit's cursor windows (a slanted left and right frame) drawn as Settings' (one rectangular frame): (window, from)
CURSOR_LIKE = (('sel_csr_blink_11', 'sel_csr_blink_07'), ('sel_csr_hl_00_add_11', 'sel_csr_hl_00_add_06'),
               ('sel_csr_hl_00_add_12', 'sel_csr_hl_01_add_06'),
               # Online Ranked's (slanted on the right in the game) too
               ('sel_csr_blink_09', 'sel_csr_blink_07'), ('sel_csr_hl_00_add_09', 'sel_csr_hl_00_add_06'),
               ('sel_csr_hl_00_add_08', 'sel_csr_hl_01_add_06'),
               ('online_crs', 'collection_crs_00'))



def cursor_like(data):
    """each CURSOR_LIKE window gets the other's frame count and flags (wnd1, at 0x64: one frame for the four corners), and
    its frame's and content's materials the other's (texture, colours, texture SRT: the records are the same size);
    the materials stay its own, so they follow Exit's selection animations"""
    import struct
    d = bytearray(data)
    s, e = bflyt_patch.sarc_files(d)['blyt/main_menu_lct_center_00.bflyt']
    idx = bflyt_patch.panes(d, s, e)
    materials = bflyt_patch.material_offsets(d, s, e) + [None]

    def used(o):
        """(content material, first frame material) indices of a window"""
        table = o + struct.unpack_from('<I', d, o + 0x6C)[0]
        return (struct.unpack_from('<H', d, o + struct.unpack_from('<I', d, o + 0x68)[0] + 16)[0],
                struct.unpack_from('<H', d, o + struct.unpack_from('<I', d, table)[0])[0])
    for window, source in CURSOR_LIKE:
        o, src = idx[window], idx[source]
        d[o + 0x64:o + 0x66] = d[src + 0x64:src + 0x66]
        for dst_i, src_i in zip(used(o), used(src)):
            dm, sm = materials[dst_i], materials[src_i]
            length = sm and (materials[src_i + 1] - sm)
            if materials[dst_i + 1] - dm != length:
                raise ValueError('cursor materials differ in size: %d, %d' % (dst_i, src_i))
            d[dm + 28:dm + length] = d[sm + 28:sm + length]
    return bytes(d)


def tile_shapes(data):
    """the tiles' masks and frames (menu_shapes.py) into the archive's BNTX"""
    files = bflyt_patch.sarc_files(data)
    s, e = files['timg/__Combined.bntx']
    bntx = data[s:e]
    masks = {'other': menu_shapes.game_mask(bntx, 'melee', LDN_PANE, mirror=True, right=RIGHT_EDGE),
             'online': menu_shapes.cut_rectangle(RANKED_PANE, RANKED_LEFT, RIGHT_EDGE, LOW_TOP, BOTTOM, RING),
             'colle': menu_shapes.rectangle(SET_PANE), 'eshop': menu_shapes.rectangle(EXIT_PANE)}
    bntx, frames = menu_shapes.write(bntx, masks)
    frames['main_menu_btn3_00_online_crs_00_r^t'] = menu_shapes.read_bc5(bntx, 'main_menu_btn3_00_online_crs_00_l^t').transpose(
        Image.Transpose.FLIP_LEFT_RIGHT)
    frames['main_menu_btn3_00_eshop_crs_00^t'] = menu_shapes.outline((_ew + EXIT_CURSOR, _eh + EXIT_CURSOR), CURSOR_BAND)
    return replace_sarc_member(bytearray(data[:s] + bntx + data[e:]), 'timg/__Combined.bntx', replace_rgba(bntx, frames))


def locale_code():
    """off Windows: the user's language from the environment, chosen as the runtime chooses it (plat_posix.c locale_tag, then
    nnmisc.c desired_language); '' = none set"""
    tag = next((v for v in map(os.environ.get, ('LANGUAGE', 'LC_ALL', 'LC_MESSAGES', 'LANG')) if v and v not in ('C', 'POSIX')), '')
    tag = re.split('[.@:]', tag)[0].replace('_', '-')
    if tag.lower() in [lang.lower() for lang, _ in REGIONS.values()]:
        return tag
    language = tag.split('-')[0].lower()
    if language == 'en':
        return 'en-US' if tag.lower() == 'en-ca' else 'en-GB'
    return 'es-419' if language == 'es' and tag.lower() != 'es-es' else language


def default_region(build=None):
    """the message region of the language the game will use (nnmisc.c desired_language): graphics.ini language when set,
    else the Windows display language; US English for any other (Chinese, Japanese and Korean too)"""
    ini = Path(build or build_location.get(str(REPO))) / 'config' / 'graphics.ini'
    code = ''
    try:
        for line in ini.read_text(encoding='utf-8', errors='replace').splitlines():
            k, _, v = line.partition('=')
            if k.strip() == 'language' and v.strip() and v.strip() != 'auto':
                code = v.strip()
    except OSError:
        pass
    if not code and sys.platform != 'win32':
        code = locale_code()
    if not code:
        try:
            lid = ctypes.windll.kernel32.GetUserDefaultUILanguage()
        except (AttributeError, OSError):
            return 2
        primary = lid & 0x3ff
        code = {0x07: 'de', 0x10: 'it', 0x13: 'nl', 0x19: 'ru'}.get(primary, '')
        if primary == 0x09:
            code = 'en-US' if lid in (0x0409, 0x1009) else 'en-GB'
        elif primary == 0x0c:
            code = 'fr-CA' if lid == 0x0c0c else 'fr'
        elif primary == 0x0a:
            code = 'es' if lid in (0x040a, 0x0c0a) else 'es-419'
    for region, (lang, _) in REGIONS.items():
        if lang.lower() == code.lower():
            return region
    for region, (lang, _) in REGIONS.items():
        if lang.split('-')[0].lower() == code.split('-')[0].lower():
            return region
    return 2


def recolour_archive(data):
    """materials of every layout, then the colour surfaces of the archive's BNTX"""
    data, mats = menu_recolor.recolour_materials(data)
    data, keys = menu_recolor.recolour_animations(data)
    mats += keys
    files = bflyt_patch.sarc_files(data)
    if 'timg/__Combined.bntx' not in files:
        return data, mats, 0
    s, e = files['timg/__Combined.bntx']
    images = menu_recolor.recolour_bntx(data[s:e])
    if images:
        data = replace_sarc_member(bytearray(data), 'timg/__Combined.bntx', replace_rgba(data[s:e], images))
    return bytes(data), mats, len(images)


def inset(im, scale=0.6, lift=0.04):
    """the icon smaller inside its square, a little high: the game's own icons leave that margin around the symbol"""
    from PIL import Image
    w, h = im.size
    small = im.resize((int(w * scale), int(h * scale)), Image.Resampling.LANCZOS)
    out = Image.new('L', (w, h))
    out.paste(small, ((w - small.width) // 2, (h - small.height) // 2 - int(h * lift)))
    return out


def glow(icon):
    """the glow texture of an icon, like the game's: a soft halo around the symbol, the symbol itself left out (drawn
    dark under the icon it is its outline, bright when the tile is selected)"""
    from PIL import ImageChops, ImageFilter
    w = icon.width
    halo = icon.filter(ImageFilter.MaxFilter(2 * (w // 60) + 1)).filter(ImageFilter.GaussianBlur(w / 40))
    halo = halo.point(lambda v: min(255, int(v * 1.6)))
    return ImageChops.multiply(halo, ImageChops.invert(icon))


def icons(data):
    d = bytearray(data)
    s, e = bflyt_patch.sarc_files(d)['timg/__Combined.bntx']
    bntx = bytearray(d[s:e])
    for tile, design in ICONS.items():
        symbol = menu_textures.get_bc4(bntx, design) if '^' in design else menu_textures.icon(design)
        symbol = inset(symbol.resize((512, 512)))
        menu_textures.put_bc4(bntx, 'icon_main_menu_%s_normal^s' % tile, symbol)
        menu_textures.put_bc4(bntx, 'icon_main_menu_%s_glow^s' % tile, glow(symbol))
    d[s:e] = bntx                                       # BC4 slots keep their size
    return bytes(d)


def elo_texts(arc, region, out):
    """(0.2.53) "Global Smash Power" -> "Arena Elo" in the player's own msg_common / msg_melee (ELO_TEXT) into out; a failure is only
    said (the elo still shows, under the game's own name)"""
    for path, edits in ELO_TEXT.items():
        try:
            data = arc.get(path, region)
            names, _ = msbt_patch.messages(data)
            have = {k: v for k, v in edits.items() if k in names}
            content = msbt_patch.apply_grow(data, have)
            dest = out / path
            dest.parent.mkdir(parents=True, exist_ok=True)
            tmp = dest.with_suffix(dest.suffix + '.tmp')
            tmp.write_bytes(content)
            tmp.replace(dest)
            print('%s: %d of %d elo labels, %d bytes' % (dest.relative_to(out.parent), len(have), len(edits), len(content)))
        except Exception as e:      # (cosmetic: never stops the menu)
            print('elo texts: %s not written (%s)' % (path, e))


def rank_emblem_textures(arc, out, tiers):
    """(22/11) the tier emblems as game textures for the Online select's panel (rank_emblems.py; runtime online_mastery.c
    SSBU_RANK_EMBLEM): the colours of the launcher's copy of public.ranked_tiers when there is one. Cosmetic: a failure is only said."""
    try:
        import rank_emblems
        import struct
        from PIL import Image
        cols = rank_emblems.family_colours(str(tiers) if tiers.exists() else None)
        for fam, slot in zip(rank_emblems.FAMILIES, rank_emblems.SLOTS):
            path = 'ui/replace/chara/chara_0/chara_0_%s_00.bntx' % slot
            data = arc.get(path)
            slots = menu_textures.texture_slots(bytearray(data))
            imgs = {}
            for name, b in slots.items():
                w, h = struct.unpack_from('<II', data, b + 0x24)
                imgs[name] = rank_emblems.emblem(fam, cols[fam], w).resize((w, h), Image.LANCZOS)
            dest = out / path
            dest.parent.mkdir(parents=True, exist_ok=True)
            tmp = dest.with_suffix('.tmp')
            tmp.write_bytes(rank_emblems.texture_surface.replace_rgba(data, imgs))
            tmp.replace(dest)
        print('rank emblems: %d textures in %s' % (len(rank_emblems.SLOTS), out))
    except Exception as e:      # (cosmetic: never stops the menu)
        print('rank emblems: not written (%s)' % e)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--arc', type=Path)
    ap.add_argument('--out', type=Path, default=REPO / 'build' / 'characters_ui_classic' / 'ui_menu')
    ap.add_argument('--region', type=int, default=None, help='message file region (2 US English, 10 Italian; default: the game language)')
    ap.add_argument('--build', type=Path, default=None, help='the build folder (default: build_location.txt, else <repo>/build)')
    a = ap.parse_args()
    build = a.build or Path(build_location.get(str(REPO)))
    if a.region is None:
        a.region = default_region(build)
    marker = a.out / MARKER
    if marker.exists():
        marker.unlink()          # (0.2.50) a run that stops half way leaves no marker: the launcher makes the menu again
    state = json.loads((build / 'state.json').read_text()) if not a.arc else None
    arc = Arc(str(a.arc or Path(state['dump']['romfs']) / 'data.arc'))
    print('build folder %s, data.arc %s, region %d' % (build, a.arc or Path(state['dump']['romfs']) / 'data.arc', a.region))
    outputs = {}
    main_arc, _ = bflyt_patch.apply(arc.get(MAIN), EDIT_MAIN)
    main_arc = cursor_like(tile_shapes(icons(main_arc)))
    main_arc, m, t = recolour_archive(main_arc)
    outputs[MAIN], cur = menu_recolor.accent_windows(main_arc, 'main_menu_lct_center_00.bflyt')   # after: kept bright
    print('main menu: %d material colours, %d textures recoloured, %d cursor colours -> accent, %d icons' % (m, t, cur, 2 * len(ICONS)))
    outputs[SIDEBAR], _ = bflyt_patch.apply(arc.get(SIDEBAR), HIDE_SIDEBAR)
    outputs[FOOTER], m, t = recolour_archive(bflyt_patch.apply(arc.get(FOOTER), EDIT_FOOTER)[0])
    print('footer: %d material colours, %d textures recoloured; side bar hidden' % (m, t))
    for name, transform in (('main_menu_layer_top', menu_actions_classic.top), ('main_menu_common', menu_actions_classic.common)):
        source = arc.get(SCRIPTS + name + '.lc')
        if Chunk(source).dump() != source:
            raise ValueError('Lua chunk round-trip changed ' + name)
        outputs[SCRIPTS + name + '.lc'] = transform(source)
    outputs[MESSAGES] = msbt_patch.apply_grow(arc.get(MESSAGES, a.region), LABELS[REGIONS.get(a.region, ('en-US', 'en'))[1]])
    print('routes: Spirits closed, Online Ranked, Online Rooms, Settings, Exit; labels for region %d' % a.region)
    for relative, content in outputs.items():
        dest = a.out / relative
        dest.parent.mkdir(parents=True, exist_ok=True)
        tmp = dest.with_suffix(dest.suffix + '.tmp')
        tmp.write_bytes(content)
        tmp.replace(dest)
        print('%s: %d bytes, sha256 %s' % (dest.relative_to(a.out), len(content), hashlib.sha256(content).hexdigest()[:16]))
    elo_texts(arc, a.region, a.out.parent / ELO_DIR)
    rank_emblem_textures(arc, a.out.parent / 'arena_rank_emblems', build / 'cache' / 'ranked_tiers.json')
    # (0.2.50) the marker last: the files and their sizes (no game content: names and numbers only)
    info = {'version': MARKER_VERSION, 'region': a.region, 'files': {r: len(c) for r, c in outputs.items()}}
    tmp = marker.with_suffix('.json.tmp')
    tmp.write_text(json.dumps(info, indent=1), encoding='utf-8')
    tmp.replace(marker)
    print('%s: %d files' % (MARKER, len(outputs)))


if __name__ == '__main__':
    main()
