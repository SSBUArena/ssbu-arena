"""The language the game shows, as tools/launcher/arena/GameLanguage.cs: the one chosen in the game's own menu (F1: graphics.ini
language) wins; without it (auto) the one chosen in OpenSmash Ultimate (its config/display.ini, language); without that either
the game asks the system. SSBU_ARENA_OS_LANGUAGE=0: OpenSmash's choice is not read."""
import os
import re

import save

CODES = ('ja', 'en-US', 'en-GB', 'fr', 'fr-CA', 'de', 'it', 'es', 'es-419', 'zh-Hans', 'zh-Hant', 'ko', 'nl', 'ru')
BY_SAVE = ('ja', 'en', 'fr', 'es', 'de', 'it', 'nl', 'ru', 'zh', 'zh', 'ko')        # by the number the save holds (runtime/nnmisc.c)
SAVE_AT = 0x3C6098


def known(v):
    """a language as a settings file has it: its code, or None for auto, nothing or a word that is none"""
    v = re.sub(r'\s*[;#].*$', '', v or '').strip().lower()
    return next((c for c in CODES if c.lower() == v), None)


def of_opensmash(folder):
    """the game language chosen in this OpenSmash Ultimate folder, or None"""
    if not folder or os.environ.get('SSBU_ARENA_OS_LANGUAGE') == '0':
        return None
    for path in (os.path.join(folder, 'config', 'display.ini'), os.path.join(folder, 'display.ini')):
        if os.path.isfile(path):
            try:
                with open(path, encoding='utf-8-sig', errors='replace') as f:
                    m = re.search(r'^[ \t]*language[ \t]*=(.*)$', f.read(), re.M | re.I)       # the first one, as OpenSmash reads it
                return known(m[1]) if m else None
            except OSError:
                return None
    return None


def in_save(saves):
    """the language number in the save, -1 = no save (or one of another layout)"""
    if not save.made(saves):
        return -1
    try:
        with open(save.save_file(saves), 'rb') as f:
            f.seek(SAVE_AT)
            b = f.read(1)[0]
    except (OSError, IndexError):
        return -1
    return b if b < len(BY_SAVE) else -1


def region(chosen, saved, system):
    """the message file (tools/ui/prepare_menu_classic.py REGIONS) of the language the game shows: the one chosen, else the one the
    save was made with (the game keeps it), else the system's"""
    c = (chosen or system or '').lower()
    if not chosen and saved >= 0 and c.split('-')[0] != BY_SAVE[saved]:
        c = BY_SAVE[saved]
    if c.startswith('fr'):
        return 3 if c == 'fr-ca' else 6
    if c.startswith('es'):
        return 7 if c in ('es', 'es-es') else 4
    if c.startswith('en'):
        return 2 if c in ('en', 'en-us', 'en-ca') else 5
    return {'de': 8, 'nl': 9, 'it': 10, 'ru': 11}.get(c.split('-')[0], 2)            # (the open fonts have no Japanese, Korean, Chinese)
