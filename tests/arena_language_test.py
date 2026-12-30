"""tools/arena_cli/game_language.py: the language chosen in OpenSmash Ultimate and the menu's message file, the same cases as
tools/launcher/arena_tests/GameLanguageTests.cs. Any system.   python tests/arena_language_test.py"""
import os
import struct
import sys
import tempfile
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [os.path.join(REPO, 'tools', 'arena_cli'), os.path.join(REPO, 'tools', 'ui'), os.path.join(REPO, 'scripts')]
import game_language as g                                                              # noqa: E402
import save                                                                            # noqa: E402


class Language(unittest.TestCase):
    def test_opensmash(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertIsNone(g.of_opensmash(None))
            self.assertIsNone(g.of_opensmash(d))
            os.mkdir(os.path.join(d, 'config'))
            for text, want in (('language = en-US', 'en-US'), ('language=EN-gb   ; mine', 'en-GB'), ('language = auto', None), ('language =', None),
                               ('language = klingon', None), ('ui_language = de', None), ('; language = de\nlanguage = it\nlanguage = fr', 'it')):
                with open(os.path.join(d, 'config', 'display.ini'), 'w') as f:
                    f.write('; display.ini\n\nwindow = windowed\n%s\nvolume = 25\n' % text)
                self.assertEqual(g.of_opensmash(d), want, text)
            with open(os.path.join(d, 'config', 'display.ini'), 'w') as f:
                f.write('language = en-US\n')
            os.environ['SSBU_ARENA_OS_LANGUAGE'] = '0'
            try:
                self.assertIsNone(g.of_opensmash(d))
            finally:
                del os.environ['SSBU_ARENA_OS_LANGUAGE']

    def test_region(self):
        for chosen, saved, system, want in (('en-US', 5, 'it-IT', 2), ('en-GB', -1, 'it-IT', 5), ('ja', 1, 'it-IT', 2), ('es-419', -1, '', 4), ('es', -1, '', 7), (None, -1, 'it-IT', 10),
                                            (None, 1, 'it-IT', 2), (None, 5, 'en-US', 10), (None, 1, 'en-GB', 5), (None, 2, 'fr-CA', 3), (None, 2, 'fr-FR', 6), (None, -1, 'es-MX', 4), (None, -1, 'pl-PL', 2)):
            self.assertEqual(g.region(chosen, saved, system), want, (chosen, saved, system))

    def test_save(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(g.in_save(d), -1)
            b = bytearray(save.SIZE)
            struct.pack_into('<2I', b, 0, save.SIZE, save.FORMAT)
            b[g.SAVE_AT] = 5
            os.makedirs(os.path.dirname(save.save_file(d)))
            with open(save.save_file(d), 'wb') as f:
                f.write(b)
            self.assertEqual(g.in_save(d), 5)

    def test_menu_tool(self):
        """every message file the menu tool knows has its labels, and the closed tile says so in each"""
        import prepare_menu_classic as m
        for lang, key in m.REGIONS.values():
            self.assertIn(chr(10), m.LABELS[key]['mnu_top_spirits'], lang)
        for code in g.CODES:
            self.assertIn(g.region(code, -1, ''), m.REGIONS)


if __name__ == '__main__':
    unittest.main()
