#!/usr/bin/env python3
"""The window's breakpoints (layout.py): one column below 700 px wide, two from 700, three from 1400 wide AND
900 high; the window's own size decides, each edge on its side. Inside a layout (arrange): two rows of two strips,
the cassette above the recorder and the narrow look where a column is phone-narrow (one column, two below 1000 px),
the cassette big with three columns."""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from tapeboxgui import layout as L  # noqa: E402
from tapeboxgui.layout import layout_for  # noqa: E402


class ArrangeTest(unittest.TestCase):
    def test_one(self):
        for w in (0, 360, 699):
            self.assertEqual(L.arrange(L.ONE, w), L.Arrangement(2, "apart", True))

    def test_two(self):
        self.assertEqual(L.arrange(L.TWO, 700), L.Arrangement(2, "apart", True))
        self.assertEqual(L.arrange(L.TWO, L.ROOMY - 1), L.Arrangement(2, "apart", True))
        self.assertEqual(L.arrange(L.TWO, L.ROOMY), L.Arrangement(4, "beside", False))
        self.assertEqual(L.arrange(L.TWO, 1399), L.Arrangement(4, "beside", False))
        self.assertEqual(L.arrange(L.TWO, 3840), L.Arrangement(4, "beside", False))   # wide and short

    def test_three(self):
        for w in (1400, 1600, 3840):
            self.assertEqual(L.arrange(L.THREE, w), L.Arrangement(4, "big", False))

    def test_roomy_between(self):
        self.assertTrue(L.TWO_AT < L.ROOMY < L.THREE_W)


class BreakpointsTest(unittest.TestCase):
    def test_one_two(self):
        self.assertEqual(layout_for(699, 720), L.ONE)
        self.assertEqual(layout_for(700, 720), L.TWO)
        self.assertEqual(layout_for(699, 2000), L.ONE)   # tall and narrow: still one column
        self.assertEqual(layout_for(360, 640), L.ONE)
        self.assertEqual(layout_for(0, 0), L.ONE)

    def test_two_three_width(self):
        self.assertEqual(layout_for(1399, 900), L.TWO)
        self.assertEqual(layout_for(1400, 900), L.THREE)
        self.assertEqual(layout_for(1399, 2000), L.TWO)

    def test_two_three_height(self):
        self.assertEqual(layout_for(1400, 899), L.TWO)
        self.assertEqual(layout_for(1400, 900), L.THREE)
        self.assertEqual(layout_for(3840, 899), L.TWO)   # wide and short: the lanes would squeeze the mixer
        self.assertEqual(layout_for(1600, 1000), L.THREE)

    def test_narrow_ignores_height(self):
        self.assertEqual(layout_for(699, 899), L.ONE)
        self.assertEqual(layout_for(699, 900), L.ONE)

    def test_names(self):
        self.assertEqual(L.LAYOUTS, (L.ONE, L.TWO, L.THREE))
        self.assertEqual([p[0] for p in L.PAGES], ["recorder", "mixer", "recordings", "transcript"])


class HysteresisTest(unittest.TestCase):
    """the way back down has a margin of HYST px; the way up is at the breakpoint; no current = pure"""

    def test_two_keeps_below_700(self):
        self.assertEqual(layout_for(690, 720, L.TWO), L.TWO)
        self.assertEqual(layout_for(700 - L.HYST, 720, L.TWO), L.TWO)
        self.assertEqual(layout_for(700 - L.HYST - 1, 720, L.TWO), L.ONE)
        self.assertEqual(layout_for(699, 720, L.ONE), L.ONE)       # up only at 700
        self.assertEqual(layout_for(700, 720, L.ONE), L.TWO)

    def test_three_keeps_below_edges(self):
        self.assertEqual(layout_for(1390, 890, L.THREE), L.THREE)
        self.assertEqual(layout_for(1400 - L.HYST - 1, 900, L.THREE), L.TWO)
        self.assertEqual(layout_for(1400, 900 - L.HYST - 1, L.THREE), L.TWO)
        self.assertEqual(layout_for(1399, 900, L.TWO), L.TWO)      # up only at the edge
        self.assertEqual(layout_for(1400, 899, L.TWO), L.TWO)

    def test_three_falls_to_one_far_enough(self):
        self.assertEqual(layout_for(600, 1000, L.THREE), L.ONE)

    def test_pure_unchanged(self):
        self.assertEqual(layout_for(699, 720, None), L.ONE)
        self.assertEqual(layout_for(1399, 900), L.TWO)

    def test_roomy(self):
        beside, apart = L.arrange(L.TWO, L.ROOMY), L.arrange(L.TWO, L.ROOMY - 1)
        self.assertEqual(L.arrange(L.TWO, L.ROOMY - L.HYST, beside), beside)
        self.assertEqual(L.arrange(L.TWO, L.ROOMY - L.HYST - 1, beside), apart)
        self.assertEqual(L.arrange(L.TWO, L.ROOMY - 1, apart), apart)
        self.assertEqual(L.arrange(L.TWO, L.ROOMY, apart), beside)


if __name__ == "__main__":
    unittest.main(verbosity=1)
