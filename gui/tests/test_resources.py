#!/usr/bin/env python3
"""The resource panel's numbers (resources.py, the terminal UI's src/uires.c rules): /proc text parsing (a name
with spaces and parentheses, short or broken files), the CPU share between two looks, a new pid starting
afresh, the disk rate (3 s and 16 KB before it counts, paused freezes it, a new file restarts it), the time left
(the format's usual rate until then, said as an estimate; minutes, hours, then days, then "over a year"; never a
made-up duration), the transcriber's pid
trusted only when /proc says it is tapebox-scribe."""
import contextlib
import io
import os
import sys
import tempfile
import types
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from tapeboxgui import model, resources as r  # noqa: E402

STAT = "4242 (tape box (x) y) S 1 4242 4242 0 -1 4194560 3000 0 12 0 {ut} {st} 0 0 20 0 9 0 777 1000 300\n"


class ProcTextTest(unittest.TestCase):
    def test_stat(self):
        self.assertEqual(r.stat_ticks(STAT.format(ut=150, st=25)), 175)
        self.assertEqual(r.stat_ticks("1 (sh) R 0 1 1 0 -1 0 0 0 0 0 7 3 0 0\n"), 10)

    def test_stat_broken(self):
        for text in ("", "1 sh R 0", "1 (sh) R 0 1 1", "1 (sh) R 0 1 1 0 -1 0 0 0 0 0 x 3", "1 (sh) R 0 1 1 0 -1 0 0 0 0 0 -7 3"):
            self.assertIsNone(r.stat_ticks(text), text)

    def test_statm(self):
        self.assertEqual(r.statm_pages("12000 3400 800 10 0 900 0\n"), 3400)
        for text in ("", "12", "12 x", "1 -3", f"1 {1 << 51}"):
            self.assertIsNone(r.statm_pages(text), text)

    def test_read_proc(self):
        with tempfile.TemporaryDirectory() as root:
            os.makedirs(f"{root}/4242")
            with open(f"{root}/4242/stat", "w") as f:
                f.write(STAT.format(ut=100, st=20))
            with open(f"{root}/4242/statm", "w") as f:
                f.write("5000 1000 30 1 0 400 0\n")
            ok, ticks, rss = r.read_proc(4242, root)
            self.assertTrue(ok)
            self.assertEqual(ticks, 120)
            self.assertEqual(rss, 1000 * os.sysconf("SC_PAGE_SIZE"))
            self.assertEqual(r.read_proc(4243, root), (False, 0, -1))
            os.makedirs(f"{root}/4244")   # gone between its stat and its statm
            with open(f"{root}/4244/stat", "w") as f:
                f.write(STAT.format(ut=1, st=1))
            self.assertEqual(r.read_proc(4244, root), (False, 0, -1))
            self.assertEqual(r.read_proc(4242, root + "/\0x"), (False, 0, -1))   # a NUL in the path
            self.assertEqual(r.read_proc(0, root), (False, 0, -1))
        self.assertTrue(r.read_proc(os.getpid())[0])   # this test itself


class ProcFeedTest(unittest.TestCase):
    def test_cpu_share(self):
        p = r.Proc()
        r.proc_feed(p, 10, True, 1000, 4096, 100.0, 100)
        self.assertTrue(p.alive)
        self.assertEqual((p.cpu, len(p.hist)), (0.0, 0))   # one look: no share yet
        r.proc_feed(p, 10, True, 1050, 8192, 101.0, 100)
        self.assertAlmostEqual(p.cpu, 50.0)
        self.assertEqual((p.rss, list(p.hist)), (8192, [50.0]))
        r.proc_feed(p, 10, True, 1250, 8192, 102.0, 100)   # two cores
        self.assertAlmostEqual(p.cpu, 200.0)

    def test_clock_or_count_back(self):
        p = r.Proc()
        r.proc_feed(p, 10, True, 1000, 1, 100.0, 100)
        r.proc_feed(p, 10, True, 900, 1, 101.0, 100)
        self.assertEqual(p.cpu, 0.0)
        r.proc_feed(p, 10, True, 950, 1, 101.0, 100)
        self.assertEqual(p.cpu, 0.0)
        self.assertEqual(len(p.hist), 0)

    def test_new_pid_afresh(self):
        p = r.Proc()
        r.proc_feed(p, 10, True, 1000, 1, 100.0, 100)
        r.proc_feed(p, 10, True, 1100, 1, 101.0, 100)
        r.proc_feed(p, 11, True, 5, 1, 102.0, 100)
        self.assertEqual((p.pid, p.cpu, len(p.hist), p.have), (11, 0.0, 0, True))

    def test_gone(self):
        p = r.Proc()
        r.proc_feed(p, 10, True, 1000, 1, 100.0, 100)
        r.proc_feed(p, 10, False, 0, -1, 101.0, 100)
        self.assertEqual((p.alive, p.rss, p.cpu), (False, -1, 0.0))
        r.proc_feed(p, 0, True, 1, 1, 102.0, 100)
        self.assertFalse(p.alive)

    def test_minute_of_history(self):
        p = r.Proc()
        for i in range(200):
            r.proc_feed(p, 10, True, i * 10, 1, float(i), 100)
        self.assertEqual(len(p.hist), r.HIST)


class DiskTest(unittest.TestCase):
    def test_warmup(self):
        """3 s and 16 KB of growth before the rate counts"""
        d = r.Disk()
        r.disk_feed(d, True, False, 1000, 0.0)
        r.disk_feed(d, True, False, 1000 + 40000, 1.0)
        r.disk_feed(d, True, False, 1000 + 80000, 2.0)
        self.assertFalse(r.measured(d))
        r.disk_feed(d, True, False, 1000 + 120000, 3.0)
        self.assertTrue(r.measured(d))
        self.assertAlmostEqual(d.bps, 40000.0)

    def test_small_growth_not_enough(self):
        """a header or a buffering encoder: seconds of little growth are not "a zero rate, days left" """
        d = r.Disk()
        r.disk_feed(d, True, False, 44, 0.0)
        for i in range(1, 10):
            r.disk_feed(d, True, False, 44 + i * 100, float(i))
        self.assertFalse(r.measured(d))
        self.assertEqual(r.bps(d, "flac", 48000, False), r.typical_bps("flac", 48000, False))

    def test_paused_freezes(self):
        d = r.Disk()
        for i in range(5):
            r.disk_feed(d, True, False, i * 20000, float(i))
        rate = d.bps
        self.assertAlmostEqual(rate, 20000.0)
        r.disk_feed(d, True, True, 4 * 20000, 5.0)    # paused: nothing grows, nothing counts
        r.disk_feed(d, True, True, 4 * 20000, 30.0)
        self.assertEqual(d.bps, rate)
        r.disk_feed(d, True, False, 4 * 20000 + 500, 31.0)   # resumed: the pause is not recording time
        self.assertEqual(d.bps, rate)
        r.disk_feed(d, True, False, 4 * 20000 + 500 + 20000, 32.0)
        self.assertAlmostEqual(d.bps, 20000.0, delta=1.0)

    def test_new_file(self):
        d = r.Disk()
        for i in range(5):
            r.disk_feed(d, True, False, i * 20000, float(i))
        r.disk_feed(d, True, False, 100, 5.0)   # it shrank: the next recording
        self.assertFalse(r.measured(d))
        r.disk_feed(d, False, False, 0, 6.0)
        self.assertEqual((d.writing, d.bps), (False, 0.0))

    def test_typical(self):
        self.assertEqual(r.typical_bps("wav", 48000, False), 192000.0)
        self.assertEqual(r.typical_bps("opus", 48000, True), 48000.0)
        self.assertEqual(r.typical_bps("mp3", 0, False), 24000.0)
        self.assertEqual(r.typical_bps("flac", 96000, False), 250000.0)


class TextTest(unittest.TestCase):
    def test_duration(self):
        self.assertEqual(r.duration_text(-1.0), "?")
        self.assertEqual(r.duration_text(float("nan")), "?")
        self.assertEqual(r.duration_text(59.0), "0 min")
        self.assertEqual(r.duration_text(45 * 60.0), "45 min")
        self.assertEqual(r.duration_text(3 * 3600 + 12 * 60.0), "3 h 12 min")
        self.assertEqual(r.duration_text(47 * 3600 + 59 * 60.0), "47 h 59 min")
        self.assertEqual(r.duration_text(48 * 3600.0), "2 days")
        self.assertEqual(r.duration_text(9.2 * 86400), "9 days")      # 30.9 GB at 39 KB/s
        self.assertEqual(r.duration_text(364.9 * 86400), "364 days")
        self.assertEqual(r.duration_text(365 * 86400.0), "over a year")
        self.assertEqual(r.duration_text(1e30), "over a year")
        self.assertEqual(r.duration_text(float("inf")), "over a year")

    def test_time_left_never_made_up(self):
        """no free space known or no rate: "?", never a made-up duration"""
        self.assertEqual(r.time_left(-1, 1000.0), -1.0)
        self.assertEqual(r.time_left(10 ** 12, 0.0), -1.0)
        d = r.Disk()
        text, live = r.disk_text(d, "idle", -1, "flac", 48000, False, model.size_text)
        self.assertEqual((text, live), ("? free · ? of flac", False))
        r.disk_feed(d, True, False, 0, 0.0)
        r.disk_feed(d, True, False, 0, 10.0)   # growing nothing for ten seconds: still the usual rate
        text, _ = r.disk_text(d, "recording", 10 ** 9, "flac", 48000, False, model.size_text)
        self.assertNotIn("days", text)
        self.assertNotIn("year", text)
        self.assertIn("~", text)

    def test_disk_rows(self):
        d = r.Disk()
        free = 125000 * 3600 * 2   # two hours of flac
        self.assertEqual(r.disk_text(d, "idle", free, "flac", 48000, False, model.size_text),
                         (f"{model.size_text(free)} free · 2 h 0 min of flac", False))
        r.disk_feed(d, True, False, 0, 0.0)
        text, live = r.disk_text(d, "recording", free, "flac", 48000, False, model.size_text)
        self.assertEqual(text, f"writing · {model.size_text(free)} free · ~2 h 0 min left")
        self.assertTrue(live)
        for i in range(1, 5):
            r.disk_feed(d, True, False, i * 250000, float(i))
        text, _ = r.disk_text(d, "recording", free, "flac", 48000, False, model.size_text)
        self.assertEqual(text, f"writing {model.size_text(250000)}/s · {model.size_text(free)} free · 1 h 0 min left")
        r.disk_feed(d, True, True, 4 * 250000, 5.0)
        text, _ = r.disk_text(d, "paused", free, "flac", 48000, False, model.size_text)
        self.assertEqual(text, f"paused · {model.size_text(free)} free · 1 h 0 min left")

    def test_stream(self):
        self.assertEqual(r.stream_text(48000, "flac", False), "48 kHz · flac")
        self.assertEqual(r.stream_text(44100, "mp3", True), "44.1 kHz · mp3 + channel files")
        self.assertEqual(r.stream_text(0, "", False), "?")


class ScribeTest(unittest.TestCase):
    def proc(self, root, pid, comm):
        os.makedirs(f"{root}/{pid}", exist_ok=True)
        with open(f"{root}/{pid}/comm", "w") as f:
            f.write(comm + "\n")

    def test_trusted_only_by_name(self):
        with tempfile.TemporaryDirectory() as root:
            self.proc(root, 500, "tapebox-scribe")
            self.proc(root, 501, "firefox")
            self.assertEqual(r.scribe_pid({"pid": 500, "state": "working"}, root), 500)
            self.assertEqual(r.scribe_pid({"pid": 501, "state": "working"}, root), 0)   # the pid is someone else's
            self.assertEqual(r.scribe_pid({"pid": 502}, root), 0)                        # gone
            for bad in (None, {}, {"pid": "x"}, {"pid": 1}, {"pid": -500}, {"pid": 1 << 40}, {"pid": None}):
                self.assertEqual(r.scribe_pid(bad, root), 0, bad)



class PanelSampleTest(unittest.TestCase):
    """the panel's once-a-second sample never raises (GLib would drop the timeout and the panel would stop for
    good) and always asks to run again; the GTK widgets are not made (no display): a stand-in carries the state"""

    @classmethod
    def setUpClass(cls):
        try:
            import gi
            gi.require_version("Gtk", "4.0")
            from tapeboxgui import respanel
        except (ImportError, ValueError):
            raise unittest.SkipTest("PyGObject with GTK 4 is not installed") from None
        cls.respanel = respanel

    def stand_in(self, st):
        return types.SimpleNamespace(st=st, up=True, procs=[r.Proc(), r.Proc(), r.Proc()], disk=r.Disk(), free=-1,
                                     clk_tck=100, _show=lambda: None)

    def test_a_failing_look_is_said_and_sampling_goes_on(self):
        def boom():
            raise RuntimeError("boom")
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertIs(self.respanel.ResourcePanel._sample(types.SimpleNamespace(_look=boom)), True)
        self.assertIn("boom", err.getvalue())

    def test_odd_state(self):
        """a NUL in the file or the folder, a pid out of range, a scribe.json pid of 1e300: no exception"""
        with tempfile.TemporaryDirectory() as run:
            with open(f"{run}/scribe.json", "w") as f:
                f.write('{"pid": 1e300, "state": "working"}')
            old = os.environ.get("TAPEBOX_RUN_DIR")
            os.environ["TAPEBOX_RUN_DIR"] = run
            try:
                st = model.State(state="recording", file="/a\0b.flac", folder="/x\0y", pid=1 << 29)
                me = self.stand_in(st)
                self.respanel.ResourcePanel._look(me)
                self.assertFalse(me.disk.writing)
                self.assertEqual(me.procs[2].pid, 0)
            finally:
                if old is None:
                    del os.environ["TAPEBOX_RUN_DIR"]
                else:
                    os.environ["TAPEBOX_RUN_DIR"] = old


if __name__ == "__main__":
    unittest.main()
