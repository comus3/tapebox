#!/usr/bin/env python3
"""The spinning cassette's shapes (logo.py, no GTK): the terminal's motion rules (idle slow, recording fast with
a red rim, paused facing you and rocking), the same frame for the same time, every point inside the allocation
whatever the pose and the size, the wordmark and its travelling wave, nonsense inputs."""
import math
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from tapeboxgui import logo  # noqa: E402

BLUE = tuple((0.0, 0.0, 0.2 + 0.2 * i, 1.0) for i in range(5))
COL = logo.Colours(stops=BLUE, rec=(1.0, 0.0, 0.0, 1.0), window=(0.0, 0.0, 0.05, 1.0), light=(0.0, 1.0, 1.0, 1.0))
SIZES = ((150, 124), (104, 84), (60, 40), (400, 300), (800, 200), (90, 400), (12, 9))
STATES = ("idle", "recording", "paused")


def points(frame):
    for s in frame.shapes:
        for ring in s.rings:
            yield from ring


class PoseTest(unittest.TestCase):
    def test_speeds(self):
        """spin and reels: idle 0.55 and 0.8 rad/s, recording 1.6 and 6.0 (the terminal's)"""
        for state, spin, reel in (("idle", 0.55, 0.8), ("recording", 1.6, 6.0)):
            a, b = logo.pose(0.1, state), logo.pose(0.11, state)
            self.assertAlmostEqual((b.spin - a.spin) / 0.01, spin, places=6)
            self.assertAlmostEqual((b.reel - a.reel) / 0.01, reel, places=6)

    def test_paused_rocks(self):
        """paused: facing you (the spin a small rocking), the reels still"""
        spins = [logo.pose(t / 10, "paused").spin for t in range(200)]
        self.assertLessEqual(max(abs(s) for s in spins), 0.12 + 1e-9)
        self.assertGreater(max(spins) - min(spins), 0.2)
        self.assertTrue(all(logo.pose(t / 10, "paused").reel == 0.0 for t in range(50)))

    def test_tilt_range(self):
        for state in STATES:
            for t in range(400):
                p = logo.pose(t * 0.173, state)
                self.assertTrue(logo.TILT_MIN <= p.tilt <= logo.TILT_MAX, (state, t, p))

    def test_long_running_clock(self):
        """a clock that has run for months gives a sane pose"""
        p = logo.pose(3e7 + 0.5, "recording")
        self.assertTrue(0 <= p.spin < 2 * math.pi and 0 <= p.reel < 2 * math.pi)
        self.assertEqual(logo.pose(float("nan"), "idle"), logo.pose(0.0, "idle"))


class FrameTest(unittest.TestCase):
    def test_deterministic(self):
        for state in STATES:
            a = logo.Logo().frame(150, 124, 12.34, state, 0.4, COL)
            b = logo.Logo().frame(150, 124, 12.34, state, 0.4, COL)
            self.assertEqual(a, b)
            c = logo.Logo().frame(150, 124, 12.84, state, 0.4, COL)
            self.assertNotEqual(a, c)

    def test_inside_allocation(self):
        """every point of every shape, and the glow's centre, inside (0, 0, w, h), in every pose and size"""
        lg = logo.Logo()
        for w, h in SIZES:
            for state in STATES:
                for i in range(160):
                    t = i * 0.0731 + (i % 7) * 1.37
                    f = lg.frame(w, h, t, state, (i % 10) / 9, COL)
                    for x, y in points(f):
                        self.assertTrue(0.0 <= x <= w and 0.0 <= y <= h, (w, h, state, t, x, y))
                    if f.glow:
                        self.assertTrue(0 <= f.glow.x <= w and 0 <= f.glow.y <= h)

    def test_size_from_allocation(self):
        small = logo.layout(104, 84)
        big = logo.layout(300, 248)
        self.assertGreater(big.k1, small.k1 * 2.5)
        self.assertLess(logo.layout(1, 1).k1, 0.5)   # no room: nothing drawn
        self.assertEqual(logo.Logo().frame(1, 1, 0.0, "idle", 0.0, COL).shapes, ())

    def test_face_towards_you_when_paused(self):
        for i in range(40):
            f = logo.Logo().frame(150, 124, i * 0.11, "paused", 0.0, COL)
            self.assertEqual(sum(1 for s in f.shapes if s.face), 1)

    def test_recording_red_rim(self):
        """recording: the rim and the reels go red (the idle cassette has no red at all, the colours here are blue)"""
        for i in range(20):
            idle = logo.Logo().frame(150, 124, i * 0.3, "idle", 0.5, COL)
            self.assertTrue(all(s.rgba[0] == 0.0 for s in idle.shapes))
            rec = logo.Logo().frame(150, 124, i * 0.3, "recording", 0.5, COL)
            self.assertTrue(any(s.rgba[0] >= 0.55 for s in rec.shapes))
            self.assertTrue(rec.glow is not None and rec.glow.rgba[0] == 1.0)

    def test_reels_glow_with_level(self):
        def reel(level):
            f = logo.Logo().frame(150, 124, 0.0, "recording", level, COL)
            return [s.rgba for s in f.shapes if [len(r) for r in s.rings[:3]] == [logo.REEL_N, logo.REEL_N, 5]][0]   # a ring, its hole, teeth
        self.assertEqual(reel(0.0), (1.0, 0.0, 0.0, 1.0))
        self.assertAlmostEqual(reel(1.0)[0], 0.7)
        self.assertAlmostEqual(reel(1.0)[1], 0.3)

    def test_shapes_merged(self):
        """one fill per shade: a frame is a few dozen shapes, not a thousand"""
        f = logo.Logo().frame(400, 300, 2.0, "idle", 0.0, COL)
        self.assertLess(len(f.shapes), 2 * logo.LEVELS + 10)
        colours = [s.rgba for s in f.shapes if not s.face and not s.clip]
        self.assertGreater(len(colours), 10)

    def test_nonsense_inputs(self):
        for now, level in ((float("inf"), 0.5), (float("nan"), float("nan")), (-1e9, -3.0), (5.0, 9.0)):
            f = logo.Logo().frame(150, 124, now, "recording", level, COL)
            self.assertTrue(all(math.isfinite(x) and math.isfinite(y) for x, y in points(f)))
        logo.Logo().frame(150, 124, 1.0, "whatever", 0.0, COL)   # an unknown state moves as idle


class WordmarkTest(unittest.TestCase):
    def dots(self, f):
        return [ring for s in f.shapes if len(s.rings[0]) == 8 for ring in s.rings]

    def test_all_dots(self):
        f = logo.Logo().frame(150, 124, 0.0, "idle", 0.0, COL)
        self.assertEqual(len(self.dots(f)), len(logo.DOTS))
        self.assertEqual(len(logo.DOTS), 88)

    def test_below_the_cassette(self):
        lay = logo.layout(150, 124)
        top = min(p[1] for d in lay.dots for p in d)
        self.assertGreater(top, lay.cy + lay.size * 0.3)

    def test_wave_travels(self):
        """the colour of a dot changes with time, faster while recording"""
        lay = logo.layout(150, 124)

        def first(now, state):
            for s in logo.wordmark(lay.dots, now, state, COL):
                if lay.dots[0] in s.rings:
                    return s.rgba
            return None
        self.assertNotEqual(first(0.0, "idle"), first(0.5, "idle"))
        self.assertEqual(first(0.0, "idle"), first(2 * math.pi / 1.6, "idle"))
        self.assertEqual(first(0.0, "recording")[0], 0.5)          # half way to tb_rec
        self.assertEqual(first(2 * math.pi / 4.0, "recording"), first(0.0, "recording"))

    def test_no_room(self):
        self.assertEqual(logo.layout(40, 30).dots, ())


if __name__ == "__main__":
    unittest.main()
