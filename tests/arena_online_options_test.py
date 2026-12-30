"""(0.2.95) Options > Online answered once in a save the game has just made (tools/arena_cli/save.py online_options), with the
same places and values as the Windows launcher (tools/launcher/arena/BaseSave.cs). Made-up saves only."""
import os
import re
import sys
import unittest

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(HERE, 'tools', 'arena_cli'))
import save  # noqa: E402


def fresh():
    d = bytearray(save.SIZE)
    d[save.ONLINE:save.ONLINE + 16] = save.ONLINE_NEW
    return d


class OnlineOptions(unittest.TestCase):
    def test_new_save(self):
        d, was = fresh(), fresh()
        self.assertEqual(save.online_options(d), 1)
        self.assertEqual(d[save.ONLINE:save.ONLINE + 16], save.ONLINE_SAVED)
        self.assertEqual([d[o] for o in save.ONLINE_MARKS], [1, 1])
        for o in save.ONLINE_MARKS:
            d[o] = 0
        d[save.ONLINE:save.ONLINE + 16] = save.ONLINE_NEW
        self.assertEqual(d, was)

    def test_the_players_own(self):
        for o in (save.ONLINE, save.ONLINE + 5) + save.ONLINE_MARKS:
            d = fresh()
            d[o] = 3
            was = bytes(d)
            self.assertEqual(save.online_options(d), 0)
            self.assertEqual(bytes(d), was)

    def test_off(self):
        os.environ['SSBU_ARENA_ONLINE_OPTIONS'] = '0'
        try:
            self.assertEqual(save.online_options(fresh()), 0)
        finally:
            del os.environ['SSBU_ARENA_ONLINE_OPTIONS']

    def test_same_as_windows(self):
        with open(os.path.join(HERE, 'tools', 'launcher', 'arena', 'BaseSave.cs'), encoding='utf-8') as f:
            s = f.read()
        self.assertEqual(int(re.search(r'OnlineOptions = (0x[0-9A-Fa-f]+)', s).group(1), 16), save.ONLINE)
        self.assertEqual(tuple(int(x, 16) for x in re.search(r'OnlineOptionsMarks = \{ (.*?) \}', s).group(1).split(', ')), save.ONLINE_MARKS)
        for name, want in (('New', save.ONLINE_NEW), ('Saved', save.ONLINE_SAVED)):
            self.assertEqual(bytes(int(x, 0) for x in re.search(r'OnlineOptions%s = \{ (.*?) \}' % name, s, re.S).group(1).split(', ')), want)


if __name__ == '__main__':
    unittest.main()
