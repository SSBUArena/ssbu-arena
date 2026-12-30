#!/usr/bin/env python3
"""DLC given to OpenSmash Ultimate (tools/arena_cli/shared_dlc.py): the cases of tools/launcher/arena_tests/SharedDlcTests.cs.
Any system.   python tests/arena_shared_dlc_test.py"""
import builtins
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'tools', 'arena_cli'))

import shared_dlc                                                                   # noqa: E402

MINE = '# mine\n0x001   # Joker é\n2\n01006A800016F010\n'.encode()
LIST = ('# add-on content of 01006A800016E000: <index> <title id> <version>\n1 01006A800016F001 v1 needs application v4\n2 01006A800016F002 v1\n'
        '16 01006A800016F010 v1\nnot a line\n7 0100000000001007 v1\n')


class SharedDlc(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp)
        os.environ.pop('SSBU_SHARED_DLC', None)
        self.os, self.f, self.log = os.path.join(tmp, 'dlc os'), os.path.join(tmp, 'dlc arena', 'dlc.txt'), []
        self.cfg = os.path.join(self.os, 'dump', 'modules', 'aoc.cfg')
        os.makedirs(os.path.dirname(self.cfg))
        os.makedirs(os.path.dirname(self.f))

    def put(self, path, data, mode='wb'):
        with open(path, mode) as f:
            f.write(data if isinstance(data, bytes) else data.encode())

    def play(self):
        """a start; -> dlc.txt after it (None = not there)"""
        shared_dlc.before_play(self.f, self.os, self.log.append)
        self.assertFalse(os.path.exists(self.f + '.tmp'))
        if not os.path.exists(self.f):
            return None
        with open(self.f, 'rb') as f:
            return f.read()

    def test_added(self):
        self.put(self.f, MINE)
        self.assertEqual((self.play(), self.log), (MINE, []), 'no aoc.cfg')
        self.put(self.cfg, LIST)
        self.assertEqual((self.play(), self.log), (MINE, []), 'everything there already (0x, decimal, whole id)')
        self.put(self.cfg, '3 01006A800016F003 v2 needs application v10\r\n', 'ab')
        new = MINE + b'0x003   # from OpenSmash Ultimate (01006A800016F003)\n'
        self.assertEqual(self.play(), new, "one more in OpenSmash: added, the player's own lines kept")
        self.assertEqual(len(self.log), 1)
        self.assertEqual((self.play(), len(self.log)), (new, 1), 'a second start adds nothing')
        off = new.replace(b'0x003', b'#off 0x003').replace(b'\n2\n', b'\n  #off 2\n')          # as the F1 menu writes it
        self.put(self.f, off)
        self.assertEqual(self.play(), off, 'turned off in the F1 menu: they stay off')

    def test_line_ends(self):
        self.put(self.cfg, LIST)
        self.put(self.f, b'\xef\xbb\xbf0x001   # \xff\r\n2')                                     # another program's: Windows' line ends, no last one, not UTF-8
        self.assertEqual(self.play(), b'\xef\xbb\xbf0x001   # \xff\r\n2\r\n0x010   # from OpenSmash Ultimate (01006A800016F010)\r\n')

    def test_off(self):
        self.put(self.cfg, LIST)
        with mock.patch.dict(os.environ, SSBU_SHARED_DLC='0'):
            self.assertIsNone(self.play(), 'SSBU_SHARED_DLC=0')
        mark = os.path.join(os.path.dirname(self.f), 'dlc_off.txt')
        self.put(mark, '')
        self.assertIsNone(self.play(), 'after Clear DLC nothing comes back')
        os.remove(mark)
        os.rmdir(os.path.dirname(self.f))
        rows = [r for r in self.play().decode().splitlines() if not r.startswith('#')]
        self.assertEqual([r.split()[0] for r in rows], ['0x001', '0x002', '0x010'], "no dlc.txt yet: made from OpenSmash's list")

    def test_nothing_stops_the_start(self):
        self.put(self.f, MINE)
        self.put(self.cfg, LIST + '4 01006A800016F004 v2\n')
        real = builtins.open

        def shut(path, *a, **k):
            if path == self.cfg:
                raise PermissionError(13, 'Permission denied')
            return real(path, *a, **k)
        with mock.patch.object(builtins, 'open', shut):
            self.assertEqual(self.play(), MINE)
        self.assertIn('not read', self.log[0])
        with mock.patch.object(os, 'replace', side_effect=OSError(28, 'No space left')):
            shared_dlc.before_play(self.f, self.os, self.log.append)
        self.assertEqual(len(self.log), 2)
        self.assertEqual(self.play(), MINE + b'0x004   # from OpenSmash Ultimate (01006A800016F004)\n')
        for gone in (None, '', os.path.join(self.os, 'gone')):
            shared_dlc.before_play(self.f, gone, lambda s: self.fail(s))


if __name__ == '__main__':
    unittest.main()
