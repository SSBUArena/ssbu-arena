"""tools/occ/port_hot.py: a hot list carried to another game version. Made-up functions, no game file."""
import os, sys, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools', 'occ'))
import port_hot


class PortHot(unittest.TestCase):
    OLD = [(0x100, 0x40), (0x140, 0x40), (0x180, 0x40), (0x1c0, 0x80)]
    NEW = [(0x100, 0x40), (0x140, 0x60), (0x1a0, 0x40), (0x1e0, 0x80)]

    def go(self, hot, left, lifted=None):
        return port_hot.carry(set(hot), set(left), self.OLD, self.NEW, {1}, lifted)

    def test_moves(self):
        self.assertEqual(self.go([0x100, 0x180, 0x1d0], [0x1c0]), ({0x100, 0x1a0, 0x1f0}, {0x1e0, 0x140}))

    def test_changed_hot_stays_hot_and_not_left(self):
        self.assertEqual(self.go([0x140], []), ({0x140}, set()))

    def test_place_inside_a_changed_function_is_not_guessed(self):
        self.assertEqual(self.go([0x150], [0x160]), (set(), {0x140}))

    def test_lift(self):
        self.assertEqual(self.go([0x100], [], {0x100, 0x140, 0x190, 0x1a0}), ({0x100}, {0x140, 0x190}))
        with self.assertRaises(SystemExit):
            self.go([0x180], [], {0x100, 0x140})


if __name__ == '__main__':
    unittest.main()
