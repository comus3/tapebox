#!/usr/bin/env python3
"""Tapebox's window model: the engine's lines (answers, state events, levels, and broken ones), the fader
and meter laws, the meters' fall and peak hold, the texts, the list of recordings (per-channel files folded
into their recording), renaming, copies, the socket's path, request lines; and the files a row hands over
when it is dragged out (GTK's content provider, when GTK is there)."""
import json
import os
import sys
import tempfile
import time
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from tapeboxgui import model  # noqa: E402


def answer(**kw):
    d = {"re": "status", "ok": True, "msg": "", "version": "0.1.0", "pid": 77, "state": "idle", "file": "", "last": "",
         "seconds": 0.0, "rate": 48000, "dropped": 0, "error": "", "listening": True, "format": "flac",
         "formats": ["flac", "wav", "opus", "mp3"], "stems": False, "folder": "/rec", "limiter": True, "master": 0.0,
         "mic": {"volume": -3.5, "mute": False, "feeding": 1, "source": "default", "name": "alsa_input.usb",
                 "label": "USB Mic", "present": True},
         "call": {"volume": 0.0, "mute": False, "feeding": 2, "auto": True},
         "other": {"volume": 0.0, "mute": True, "feeding": 1},
         "sources": [{"name": "alsa_input.usb", "label": "USB Mic", "default": True},
                     {"name": "voicefx_mic", "label": "Voice FX Mic", "default": False}],
         "apps": [{"id": "vesktop", "label": "Vesktop", "channel": "call", "on_mic": True, "pinned": False, "streams": 2},
                  {"id": "spotify", "label": "Spotify", "channel": "other", "on_mic": False, "pinned": False,
                   "streams": 1}]}
    d.update(kw)
    return json.dumps(d)


class ParseTest(unittest.TestCase):
    def test_answer(self):
        kind, st = model.parse(answer())
        self.assertEqual(kind, "re")
        self.assertEqual((st.what, st.ok, st.state, st.rate, st.format, st.folder), ("status", True, "idle", 48000,
                                                                                    "flac", "/rec"))
        self.assertEqual(st.formats, ("flac", "wav", "opus", "mp3"))
        self.assertEqual(st.channels["mic"], model.Channel(-3.5, False, 1))
        self.assertEqual(st.channels["other"], model.Channel(0.0, True, 1))
        self.assertEqual((st.mic_source, st.mic_name, st.mic_label, st.mic_present), ("default", "alsa_input.usb",
                                                                                      "USB Mic", True))
        self.assertEqual(st.sources[1], model.Source("voicefx_mic", "Voice FX Mic", False))
        self.assertEqual(st.apps[0], model.App("vesktop", "Vesktop", "call", True, False, 2))
        self.assertFalse(st.recording)

    def test_pid(self):
        """the engine's pid (the resource panel samples it); nonsense is no pid"""
        self.assertEqual(model.parse(answer())[1].pid, 77)
        for bad in (0, 1, -5, 1e300, "77", True, None, 1 << 31):
            self.assertEqual(model.parse(answer(pid=bad))[1].pid, 0, bad)

    def test_state_event(self):
        d = json.loads(answer(state="recording", file="/rec/a.flac"))
        del d["re"]
        d["ev"] = "state"
        kind, st = model.parse(json.dumps(d))
        self.assertEqual((kind, st.what, st.state, st.file), ("state", "state", "recording", "/rec/a.flac"))
        self.assertTrue(st.recording)

    def test_refusal_carries_its_reason(self):
        _kind, st = model.parse(answer(re="start", ok=False, msg="already recording"))
        self.assertEqual((st.what, st.ok, st.msg), ("start", False, "already recording"))

    def test_levels(self):
        kind, lv = model.parse('{"ev":"lv","t":12.5,"mic":[-14.0,-15.0],"call":[-20,-21],"other":[-120.0,-120.0],'
                               '"out":[-6.1,-6.2],"gr":-2.5}')
        self.assertEqual(kind, "lv")
        self.assertEqual(lv.inputs["mic"], (-14.0, -15.0))
        self.assertEqual(lv.inputs["call"], (-20.0, -21.0))
        self.assertEqual((lv.out, lv.reduction, lv.seconds), ((-6.1, -6.2), -2.5, 12.5))

    def test_levels_with_holes(self):
        _kind, lv = model.parse('{"ev":"lv","mic":[1],"call":"x","out":[true,false]}')
        for pair in (*lv.inputs.values(), lv.out):
            self.assertEqual(pair, (model.DB_FLOOR, model.DB_FLOOR))

    def test_junk_is_nothing(self):
        for line in ("", "not json", "[1, 2]", "42", '{"hello": 1}', '{"ev": "other"}'):
            self.assertEqual(model.parse(line), ("", None), line)

    def test_wrong_types_get_defaults(self):
        kind, st = model.parse('{"re":"status","ok":"yes","state":7,"rate":"fast","formats":"flac","mic":[],'
                               '"apps":[1,{"id":""},{"id":"x","streams":"many"}],"sources":{"a":1},"master":true}')
        self.assertEqual(kind, "re")
        self.assertEqual((st.ok, st.state, st.rate, st.formats, st.master), (True, "idle", 0, ("flac",), 0.0))
        self.assertEqual(st.channels["mic"], model.Channel())
        self.assertEqual(st.apps, (model.App("x", "x", "other", False, False, 0),))
        self.assertEqual(st.sources, ())


class FaderTest(unittest.TestCase):
    def test_landmarks(self):
        self.assertEqual(model.fader_to_db(0.0), model.VOL_MIN)
        self.assertAlmostEqual(model.fader_to_db(0.75), 0.0)
        self.assertAlmostEqual(model.fader_to_db(1.0), model.VOL_MAX)
        self.assertAlmostEqual(model.fader_to_db(0.10), -40.0)
        self.assertEqual(model.db_to_fader(model.VOL_MIN), 0.0)
        self.assertAlmostEqual(model.db_to_fader(0.0), 0.75)
        self.assertAlmostEqual(model.db_to_fader(12.0), 1.0)

    def test_round_trip_and_order(self):
        last = -1000.0
        for i in range(1, 1001):
            pos = i / 1000
            db = model.fader_to_db(pos)
            self.assertGreaterEqual(db, last)
            last = db
            if pos > 0.006:
                self.assertAlmostEqual(model.db_to_fader(db), pos, places=6)

    def test_out_of_range(self):
        self.assertEqual(model.fader_to_db(-3), model.VOL_MIN)
        self.assertEqual(model.fader_to_db(7), model.VOL_MAX)
        self.assertEqual(model.db_to_fader(-500), 0.0)
        self.assertEqual(model.db_to_fader(99), 1.0)

    def test_snap(self):
        self.assertEqual(model.snap_db(0.3), 0.0)
        self.assertEqual(model.snap_db(-0.34), 0.0)
        self.assertEqual(model.snap_db(-0.4), -0.4)
        self.assertEqual(model.snap_db(-12.34), -12.3)
        self.assertEqual(model.snap_db(40), 12.0)
        self.assertEqual(model.snap_db(-90), -60.0)

    def test_texts(self):
        self.assertEqual(model.db_text(0.0), "0.0 dB")
        self.assertEqual(model.db_text(-3.5), "-3.5 dB")
        self.assertEqual(model.db_text(6.0), "+6.0 dB")
        self.assertEqual(model.db_text(-60.0), "off")


class MeterTest(unittest.TestCase):
    def test_fill(self):
        self.assertEqual(model.meter_fill(0.0), 1.0)
        self.assertEqual(model.meter_fill(6.0), 1.0)
        self.assertEqual(model.meter_fill(model.METER_MIN), 0.0)
        self.assertEqual(model.meter_fill(model.DB_FLOOR), 0.0)
        self.assertAlmostEqual(model.meter_fill(-27.0), 0.5)

    def test_jumps_up_falls_steadily(self):
        b = model.Ballistics()
        b.feed(-10.0, 100.0)
        self.assertEqual(b.level, -10.0)
        b.feed(-80.0, 100.5)
        self.assertAlmostEqual(b.level, -10.0 - model.Ballistics.FALL * 0.5)
        b.feed(-80.0, 110.0)
        self.assertEqual(b.level, -80.0)
        b.feed(-5.0, 110.04)
        self.assertEqual(b.level, -5.0)

    def test_mark_holds_then_falls(self):
        b = model.Ballistics()
        b.feed(-6.0, 10.0)
        b.feed(-40.0, 10.5)
        self.assertEqual(b.mark, -6.0)
        b.feed(-40.0, 11.0)
        self.assertEqual(b.mark, -6.0)
        b.feed(-40.0, 11.5)          # past the hold: it starts to fall
        self.assertLess(b.mark, -6.0)
        b.feed(-40.0, 20.0)
        self.assertEqual(b.mark, -40.0)
        b.feed(-3.0, 20.1)           # a new peak takes the mark at once
        self.assertEqual(b.mark, -3.0)

    def test_never_below_the_floor(self):
        b = model.Ballistics()
        b.feed(model.DB_FLOOR, 1.0)
        b.feed(model.DB_FLOOR, 500.0)
        self.assertEqual((b.level, b.mark), (model.DB_FLOOR, model.DB_FLOOR))

    def test_history_keeps_the_newest(self):
        h = model.History(3)
        for i in range(5):
            h.push(i / 10, i % 2 == 0)
        self.assertEqual(h.values, [(0.2, True), (0.3, False), (0.4, True)])
        h.push(7.0, False)
        self.assertEqual(h.values[-1], (1.0, False))


class TextTest(unittest.TestCase):
    def test_clocks(self):
        self.assertEqual(model.clock(0), "0:00:00")
        self.assertEqual(model.clock(3725.9), "1:02:05")
        self.assertEqual(model.clock(-4), "0:00:00")
        self.assertEqual(model.short_clock(75.4), "1:15")
        self.assertEqual(model.short_clock(3725), "1:02:05")

    def test_sizes(self):
        self.assertEqual(model.size_text(10), "1 KB")
        self.assertEqual(model.size_text(380 * 1024), "380 KB")
        self.assertEqual(model.size_text(5 * 1024 * 1024 + 1), "5.0 MB")
        self.assertEqual(model.size_text(3 * (1 << 30)), "3.0 GB")

    def test_when(self):
        now = time.mktime((2026, 12, 7, 15, 0, 0, 0, 0, -1))
        self.assertEqual(model.when_text(now - 3600, now), "Today 14:00")
        self.assertEqual(model.when_text(now - 86400, now), "Yesterday 15:00")
        self.assertEqual(model.when_text(now - 10 * 86400, now), "27 Nov 15:00")
        self.assertEqual(model.when_text(now - 400 * 86400, now), "02 Nov 2025")

    def test_when_is_english_whatever_the_locale(self):
        import locale
        before = locale.setlocale(locale.LC_TIME)
        try:
            for name in ("fr_FR.UTF-8", "fr_BE.UTF-8", "de_DE.UTF-8"):
                try:
                    locale.setlocale(locale.LC_TIME, name)
                    break
                except locale.Error:
                    continue
            else:
                self.skipTest("no other language installed to try")
            now = time.mktime((2026, 12, 7, 15, 0, 0, 0, 0, -1))
            self.assertEqual(model.when_text(now - 10 * 86400, now), "27 Nov 15:00")
            self.assertEqual(model.when_text(time.mktime((2025, 8, 3, 9, 5, 0, 0, 0, -1)), now), "03 Aug 2025")
        finally:
            locale.setlocale(locale.LC_TIME, before)

    def test_state_text(self):
        st = model.parse(answer(state="paused"))[1]
        self.assertEqual(model.state_text(st, True), "Paused")
        self.assertEqual(model.state_text(st, False), "Starting...")
        self.assertEqual(model.state_text(model.parse(answer(state="recording"))[1], True), "Recording")
        self.assertEqual(model.state_text(model.State(), True), "Ready")

    def test_strip_notes(self):
        st = model.parse(answer())[1]
        self.assertEqual(model.strip_note(st, "mic"), "USB Mic")
        self.assertEqual(model.strip_note(st, "call"), "Vesktop")
        self.assertEqual(model.strip_note(st, "other"), "Spotify")
        self.assertEqual(model.strip_note(st, "master"), "What goes into the file")
        st = model.parse(answer(apps=[], mic={"source": "none"}))[1]
        self.assertEqual(model.strip_note(st, "mic"), "No microphone")
        self.assertEqual(model.strip_note(st, "call"), "No call right now")
        self.assertEqual(model.strip_note(st, "other"), "Nothing else plays")
        st = model.parse(answer(apps=[], call={"auto": False}, mic={"source": "default", "name": ""}))[1]
        self.assertEqual(model.strip_note(st, "call"), "No app chosen")
        self.assertEqual(model.strip_note(st, "mic"), "No default microphone")
        st = model.parse(answer(mic={"source": "gone_mic", "name": "gone_mic", "label": "Gone Mic", "present": False}))[1]
        self.assertEqual(model.strip_note(st, "mic"), "Gone Mic (not there)")

    def test_a_microphone_nobody_has_open_says_why_its_meter_stands_still(self):
        asleep = {"volume": 0.0, "mute": False, "feeding": 0, "source": "default", "name": "usb", "label": "USB Mic",
                  "present": True}
        st = model.parse(answer(mic=asleep))[1]
        self.assertEqual(model.strip_note(st, "mic"), model.MIC_ASLEEP)
        st = model.parse(answer(mic=dict(asleep, feeding=1)))[1]          # a call has it open
        self.assertEqual(model.strip_note(st, "mic"), "USB Mic")
        st = model.parse(answer(mic=asleep, state="recording"))[1]        # being plugged in right now
        self.assertEqual(model.strip_note(st, "mic"), "USB Mic")

    def test_every_file_asked_about_gets_a_length_or_none(self):
        a, b, c = ("/r/a.flac", 1.0, 10), ("/r/b.flac", 2.0, 20), ("/r/c.flac", 3.0, 30)
        out = "\n".join([json.dumps({"file": "/r/a.flac", "ok": True, "seconds": 12.5}),
                         json.dumps({"file": "/r/b.flac", "ok": False, "msg": "not a sound file"}),
                         "tapebox: something on stderr", json.dumps({"file": "/r/elsewhere.flac", "ok": True,
                                                                     "seconds": 3})])
        self.assertEqual(model.lengths_said(out, [a, b, c]), {a: 12.5, b: -1.0, c: -1.0})
        # the tool did not run at all: nothing is left to ask again
        self.assertEqual(model.lengths_said("cannot run tapebox: No such file", [a, b]), {a: -1.0, b: -1.0})
        self.assertEqual(model.lengths_said("", []), {})

    def test_an_app_that_stopped_playing_is_not_named(self):
        st = model.parse(answer(apps=[{"id": "a", "label": "A", "channel": "call", "pinned": True, "streams": 0}]))[1]
        self.assertEqual(model.strip_note(st, "call"), "No call right now")

    def test_mic_choices(self):
        st = model.parse(answer())[1]
        self.assertEqual(model.mic_choices(st), [("default", "System default (USB Mic)"), ("alsa_input.usb", "USB Mic"),
                                                 ("voicefx_mic", "Voice FX Mic"), ("none", "None")])
        st = model.parse(answer(sources=[], mic={"source": "old_mic"}))[1]
        self.assertEqual(model.mic_choices(st), [("default", "System default"), ("old_mic", "old_mic (not there)"),
                                                 ("none", "None")])

    def test_mic_button_text(self):
        st = model.parse(answer(mic={"source": "default", "label": "USB Mic"}))[1]
        self.assertEqual(model.mic_button_text(st), "Microphone: USB Mic \u25be")
        st = model.parse(answer(mic={"source": "default"}))[1]
        self.assertEqual(model.mic_button_text(st), "Microphone: System default \u25be")
        st = model.parse(answer(mic={"source": "none"}))[1]
        self.assertEqual(model.mic_button_text(st), "Microphone: None \u25be")

    def test_deaf_microphone(self):
        w = model.MicWatch()
        self.assertFalse(w.feed(True, -80.0, 100.0))
        self.assertFalse(w.feed(True, -80.0, 104.9))
        self.assertTrue(w.feed(True, -80.0, 105.0))
        self.assertTrue(w.feed(True, -61.0, 110.0))      # stays while the silence does
        self.assertFalse(w.feed(True, -40.0, 111.0))     # sound clears it, and restarts the count
        self.assertFalse(w.feed(True, -80.0, 112.0))
        self.assertFalse(w.feed(True, -80.0, 116.0))
        self.assertTrue(w.feed(True, -80.0, 117.0))
        self.assertFalse(w.feed(False, -80.0, 118.0))    # not recording: nothing to warn about
        self.assertFalse(w.feed(True, -80.0, 119.0))     # the count began again

    def test_copy_of_the_texts(self):
        self.assertEqual(model.GONE, "That recording is gone.")
        self.assertEqual(model.MIC_WARNING, "The microphone hears nothing \u2014 pick another")

    def test_format_labels(self):
        self.assertEqual(model.format_label("flac"), "FLAC (lossless)")
        self.assertEqual(model.format_label("xyz"), "XYZ")

    def test_tidy_and_paths(self):
        self.assertEqual(model.tidy("saved /rec/My call.flac (0:12)", "/rec"), "Saved My call.flac (0:12)")
        self.assertEqual(model.tidy("recording to /rec/a.flac", "/rec/"), "Recording to a.flac")
        self.assertEqual(model.tidy("", "/rec"), "")
        self.assertEqual(model.short_path("/home/u/Music/Tapebox", "/home/u"), "~/Music/Tapebox")
        self.assertEqual(model.short_path("/srv/rec/x", "/home/u"), "/srv/rec/x")
        self.assertEqual(model.short_path("/home/u", "/home/u/"), "~")

    def test_free_text(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertRegex(model.free_text(os.path.join(d, "not", "made", "yet")), r"^[0-9.]+ (KB|MB|GB) free$")
            self.assertGreater(model.free_bytes(d), 0)


class RecordingsTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.d = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def put(self, name, mtime, size=10):
        path = os.path.join(self.d, name)
        with open(path, "wb") as f:
            f.write(b"x" * size)
        os.utime(path, (mtime, mtime))
        return path

    def test_newest_first_and_only_sound(self):
        self.put("old.flac", 100)
        self.put("new.mp3", 300, 2048)
        self.put("mid.OPUS", 200)
        self.put("notes.txt", 400)
        self.put(".hidden.flac", 500)
        os.mkdir(os.path.join(self.d, "folder.wav"))
        recs = model.recordings(self.d)
        self.assertEqual([(r.name, r.ext) for r in recs], [("new", "mp3"), ("mid", "opus"), ("old", "flac")])
        self.assertEqual((recs[0].size, recs[0].mtime), (2048, 300))

    def test_channel_files_hang_on_their_recording(self):
        mix = self.put("Call 1.flac", 100)
        tracks = [self.put(f"Call 1 ({t}).flac", 100) for t in ("Microphone", "Call", "Other sounds")]
        orphan = self.put("Gone (Call).flac", 50)
        self.put("Call 1 (Call).wav", 60)            # another format: not this recording's
        recs = model.recordings(self.d)
        self.assertEqual([r.name for r in recs], ["Call 1", "Call 1 (Call)", "Gone (Call)"])
        self.assertEqual(recs[0].path, mix)
        self.assertEqual(recs[0].tracks, tuple(sorted(tracks)))
        self.assertEqual((recs[2].path, recs[2].tracks), (orphan, ()))

    def test_the_file_being_written_is_left_out(self):
        mix = self.put("Now.flac", 100)
        self.put("Now (Microphone).flac", 100)
        self.put("Before.flac", 50)
        self.assertEqual(model.writing_paths(mix)[:2], (mix, os.path.join(self.d, "Now (Microphone).flac")))
        self.assertEqual([r.name for r in model.recordings(self.d, model.writing_paths(mix))], ["Before"])
        self.assertEqual(model.writing_paths(""), ())

    def test_no_folder(self):
        self.assertEqual(model.recordings(os.path.join(self.d, "nope")), [])

    def test_stem_base(self):
        self.assertEqual(model.stem_base("Call 1 (Microphone)"), "Call 1")
        self.assertEqual(model.stem_base("Call 1 (Other sounds)"), "Call 1")
        self.assertIsNone(model.stem_base("Call 1 (2)"))
        self.assertIsNone(model.stem_base(" (Call)"))

    def test_track_title(self):
        rec = model.recordings(self.d) or None
        self.assertIsNone(rec)
        self.put("A.flac", 1)
        t = self.put("A (Other sounds).flac", 1)
        rec = model.recordings(self.d)[0]
        self.assertEqual(model.track_title(rec, t), "Other sounds")

    def test_rename_plan(self):
        self.put("A.flac", 100)
        self.put("A (Microphone).flac", 100)
        self.put("A (Call).flac", 100)
        self.put("Taken.flac", 90)
        rec = model.recordings(self.d)[0]
        moves, why = model.rename_plan(rec, "  Family: call / one.  ")
        self.assertEqual(why, "")
        self.assertEqual([(os.path.basename(a), os.path.basename(b)) for a, b in moves],
                         [("A.flac", "Family: call - one.flac"), ("A (Call).flac", "Family: call - one (Call).flac"),
                          ("A (Microphone).flac", "Family: call - one (Microphone).flac")])
        self.assertEqual(model.rename_plan(rec, "A"), ([], ""))
        self.assertEqual(model.rename_plan(rec, " .. "), ([], "A name is needed."))
        self.assertEqual(model.rename_plan(rec, "x" * 121), ([], "That name is too long."))
        self.assertEqual(model.rename_plan(rec, "Taken"), ([], "Taken.flac is already there."))
        self.assertEqual(model.rename_plan(rec, "tab\there")[0][0][1], os.path.join(self.d, "tabhere.flac"))

    def test_rename_refused_when_a_channel_file_is_in_the_way(self):
        self.put("A.flac", 100)
        self.put("A (Call).flac", 100)
        self.put("B (Call).flac", 90)
        rec = model.recordings(self.d)[0]
        self.assertEqual(model.rename_plan(rec, "B"), ([], "B (Call).flac is already there."))

    def test_copy_target(self):
        a = self.put("A.flac", 100)
        self.assertEqual(model.copy_target(a, "mp3"), os.path.join(self.d, "A.mp3"))
        self.put("A.mp3", 100)
        self.put("A (2).mp3", 100)
        self.assertEqual(model.copy_target(a, "mp3"), os.path.join(self.d, "A (3).mp3"))


class WireTest(unittest.TestCase):
    def test_socket_path(self):
        self.assertEqual(model.socket_path({"TAPEBOX_RUN_DIR": "/a", "XDG_RUNTIME_DIR": "/b"}), "/a/engine.sock")
        self.assertEqual(model.socket_path({"XDG_RUNTIME_DIR": "/run/user/7"}), "/run/user/7/tapebox/engine.sock")
        self.assertEqual(model.socket_path({"TAPEBOX_RUN_DIR": "relative"}), f"/tmp/tapebox-{os.getuid()}/engine.sock")

    def test_request_is_one_line(self):
        self.assertEqual(model.request("set", "folder", "/a b/c"), b"set folder /a b/c\n")
        self.assertEqual(model.request("start", "bad\nstop\rquit"), b"start bad stop quit\n")
        self.assertEqual(model.request("stop"), b"stop\n")


class DragOutTest(unittest.TestCase):
    def test_a_dragged_row_is_a_file(self):
        """what a row offers when it is dragged out: a list of files, which GTK hands to other programs as
        text/uri-list (the drop itself is tried for real in the window's real-input test)"""
        try:
            import gi
            gi.require_version("Gtk", "4.0")
            gi.require_version("Gdk", "4.0")
            from gi.repository import Gdk
            from tapeboxgui import window
        except (ImportError, ValueError) as e:
            self.skipTest(f"GTK 4 is not there: {e}")
        formats = window.file_provider(["/rec/My call.flac"]).ref_formats()
        self.assertTrue(formats.contain_gtype(Gdk.FileList))
        self.assertIn("text/uri-list", formats.union_serialize_mime_types().get_mime_types())

    def test_move_never_replaces(self):
        try:
            from tapeboxgui import window
        except (ImportError, ValueError) as e:
            self.skipTest(f"GTK 4 is not there: {e}")
        with tempfile.TemporaryDirectory() as d:
            a, b = os.path.join(d, "a"), os.path.join(d, "b")
            for p, text in ((a, "A"), (b, "B")):
                with open(p, "w") as f:
                    f.write(text)
            with self.assertRaises(FileExistsError):
                window.move_noreplace(a, b)
            with open(b) as f:
                self.assertEqual(f.read(), "B")
            window.move_noreplace(a, os.path.join(d, "c"))
            self.assertEqual(sorted(os.listdir(d)), ["b", "c"])


class TranscriptTest(unittest.TestCase):
    def write(self, d: str, name: str, text: str) -> str:
        path = os.path.join(d, name)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        return path

    def test_recordings_know_their_transcript(self):
        with tempfile.TemporaryDirectory() as d:
            self.write(d, "talk.flac", "x")
            self.write(d, "talk (Microphone).flac", "x")
            self.write(d, "talk.transcript.json", "{}")
            self.write(d, "talk.transcript.txt", "x")
            self.write(d, "memo.wav", "x")
            recs = {r.name: r for r in model.recordings(d)}
            self.assertEqual(sorted(recs), ["memo", "talk"])     # the transcript files are no recordings
            self.assertEqual(recs["talk"].transcript, os.path.join(d, "talk.transcript.json"))
            self.assertGreater(recs["talk"].transcript_mtime, 0)
            self.assertEqual(recs["memo"].transcript, "")
            self.assertEqual(model.transcript_paths(recs["talk"]),
                             (os.path.join(d, "talk.transcript.json"), os.path.join(d, "talk.transcript.txt")))

    def test_rename_takes_the_transcript_along(self):
        with tempfile.TemporaryDirectory() as d:
            for n in ("talk.flac", "talk (Call).flac", "talk.transcript.json", "talk.transcript.txt"):
                self.write(d, n, "x")
            rec = next(r for r in model.recordings(d) if r.name == "talk")
            moves, why = model.rename_plan(rec, "meeting")
            self.assertEqual(why, "")
            self.assertEqual(sorted(os.path.basename(b) for _a, b in moves),
                             ["meeting (Call).flac", "meeting.flac", "meeting.transcript.json", "meeting.transcript.txt"])
            self.write(d, "meeting.transcript.txt", "taken")
            self.assertEqual(model.rename_plan(rec, "meeting"), ([], "meeting.transcript.txt is already there."))

    def test_a_copy_does_not_take_the_transcript(self):
        with tempfile.TemporaryDirectory() as d:
            self.write(d, "talk.flac", "x")
            self.write(d, "talk.mp3", "x")                       # Save a Copy: the same name, another format
            self.write(d, "talk.transcript.json", json.dumps({"tapebox_transcript": 1, "recording": "talk.flac"}))
            self.write(d, "talk.transcript.txt", "x")
            recs = {r.ext: r for r in model.recordings(d)}
            self.assertTrue(recs["flac"].transcript)
            self.assertEqual(recs["mp3"].transcript, "")
            moves, _why = model.rename_plan(recs["mp3"], "copy")
            self.assertEqual([os.path.basename(b) for _a, b in moves], ["copy.mp3"])

    def test_load_transcript(self):
        with tempfile.TemporaryDirectory() as d:
            good = self.write(d, "a.transcript.json", json.dumps({
                "tapebox_transcript": 1, "language": "fr", "language_name": "French", "made": "2026-12-08 01:00",
                "model": "large-v3-turbo",
                "speakers": [{"id": "mic-1", "name": "Me", "source": "mic", "seconds": 12.5, "known": False,
                              "voice": [0.1, 0.2]},
                             {"id": "call-1", "name": "Jeremy", "source": "call", "seconds": 3, "known": True}],
                "lines": [{"start": 0.5, "end": 2, "speaker": "mic-1", "text": "Salut."},
                          {"start": 2.5, "end": 4, "speaker": "mic-1", "text": "Ca va ?"},
                          {"start": 5, "end": 7, "speaker": "call-1", "text": "Oui."},
                          {"start": 7.2, "end": 8, "speaker": "mic-1", "text": "Bon."},
                          {"start": 20, "end": 21, "speaker": "mic-1", "text": "Plus tard."},
                          {"start": 22, "end": 23, "speaker": "mic-1", "text": ""}]}))
            t = model.load_transcript(good)
            self.assertIsNotNone(t)
            assert t is not None
            self.assertEqual(len(t.lines), 5)                     # the empty line is left out
            self.assertEqual(t.name_of("call-1"), "Jeremy")
            self.assertEqual(t.name_of("nobody"), "nobody")
            self.assertTrue(t.speakers[0].has_voice and not t.speakers[1].has_voice)
            self.assertTrue(t.speakers[1].known)
            self.assertEqual(model.transcript_summary(t), "French, 2 speakers")
            p = model.transcript_rows(t)     # a row per line, the name where the voice changes
            self.assertEqual([(x.start, x.speaker, x.text, bool(named)) for x, named in p],
                             [(0.5, "mic-1", "Salut.", True), (2.5, "mic-1", "Ca va ?", False),
                              (5.0, "call-1", "Oui.", True), (7.2, "mic-1", "Bon.", True),
                              (20.0, "mic-1", "Plus tard.", False)])
            self.assertIsNone(model.load_transcript(self.write(d, "b.json", "[1, 2]")))
            self.assertIsNone(model.load_transcript(self.write(d, "c.json", "{\"lines\": []}")))
            self.assertIsNone(model.load_transcript(self.write(d, "d.json", "not json")))
            self.assertIsNone(model.load_transcript(os.path.join(d, "none.json")))
            empty = model.load_transcript(self.write(d, "e.json", "{\"tapebox_transcript\": 1}"))
            assert empty is not None
            self.assertEqual(model.transcript_summary(empty), "nobody speaks")

    def test_scribe_status(self):
        with tempfile.TemporaryDirectory() as d:
            env = {"TAPEBOX_RUN_DIR": d}
            self.assertIsNone(model.scribe_status(env))
            self.write(d, "scribe.json", json.dumps({"pid": os.getpid(), "recording": "/r/a.flac", "state": "working",
                                                     "percent": 40}))
            sc = model.scribe_status(env)
            assert sc is not None
            self.assertTrue(sc["alive"])
            self.assertEqual(sc["percent"], 40)
            self.write(d, "scribe.json", json.dumps({"pid": 2 ** 22 + 12345, "state": "working"}))
            sc = model.scribe_status(env)
            assert sc is not None
            self.assertFalse(sc["alive"])
            self.write(d, "scribe.json", "garbage")
            self.assertIsNone(model.scribe_status(env))
            # pids that would overflow os.kill or int(), or make no sense: no process, nothing raised
            for text in ('{"pid": 1e300, "state": "working"}', '{"pid": Infinity, "state": "working"}',
                         '{"pid": -Infinity}', '{"pid": NaN}', '{"pid": -5}', '{"pid": 1}', '{"pid": "12"}'):
                self.write(d, "scribe.json", text)
                sc = model.scribe_status(env)
                assert sc is not None
                self.assertEqual((sc["pid"], sc["alive"]), (0, False), text)

    def test_free_bytes_odd_paths(self):
        self.assertEqual(model.free_bytes("/a\0b"), model.free_bytes("/"))   # a NUL: the nearest folder that is there

    def test_scribe_said(self):
        self.assertEqual(model.scribe_said("noise\ntapebox: the speech model is not there\n"), "the speech model is not there")
        self.assertEqual(model.scribe_said(""), "")

    def test_state_has_the_transcribe_settings(self):
        kind, st = model.parse(json.dumps({"ev": "state", "state": "idle", "transcribe": True, "language": "fr"}))
        assert isinstance(st, model.State)
        self.assertTrue(st.transcribe)
        self.assertEqual(st.language, "fr")
        kind, st = model.parse(json.dumps({"ev": "state", "state": "idle"}))
        assert isinstance(st, model.State)
        self.assertFalse(st.transcribe)
        self.assertEqual(st.language, "auto")


class LiveTest(unittest.TestCase):
    """the live transcript: scribe.json as the engine reads it, the badge, where the file is, which one shows"""

    def status(self, d: str, text: str, root: str) -> "model.Scribe | None":
        with open(os.path.join(d, "scribe.json"), "w", encoding="utf-8") as f:
            f.write(text)
        return model.scribe_read({"TAPEBOX_RUN_DIR": d}, root)

    def test_scribe_read_as_the_engine(self):
        with tempfile.TemporaryDirectory() as d, tempfile.TemporaryDirectory() as root:
            os.mkdir(os.path.join(root, "4242"))
            with open(os.path.join(root, "4242", "comm"), "w") as f:
                f.write("tapebox-scribe\n")
            os.mkdir(os.path.join(root, "4243"))
            with open(os.path.join(root, "4243", "comm"), "w") as f:
                f.write("python3\n")
            self.assertIsNone(model.scribe_read({"TAPEBOX_RUN_DIR": d}, root))
            sc = self.status(d, json.dumps({"pid": 4242, "state": "live", "recording": "/r/a.flac",
                                            "seconds_done": 3.0, "seconds_recorded": 10.4}), root)
            assert sc is not None
            self.assertEqual((sc.state, sc.pid, sc.recording), ("live", 4242, "/r/a.flac"))
            self.assertEqual(model.live_behind(sc), 7)
            # live or working counts only for a running tapebox-scribe: another process, none, no pid
            for pid in (4243, 4244, 0):
                self.assertIsNone(self.status(d, json.dumps({"pid": pid, "state": "live"}), root), pid)
                self.assertIsNone(self.status(d, json.dumps({"pid": pid, "state": "working"}), root), pid)
            # an integer too big for a float: not a status file (it must not raise and stop the window's timer)
            self.assertIsNone(self.status(d, '{"pid": 4242, "state": "live", "seconds_done": 1' + "0" * 400 + "}", root))
            # the other states stand without a process
            sc = self.status(d, json.dumps({"pid": 4244, "state": "done", "percent": 100}), root)
            assert sc is not None
            self.assertEqual(sc.state, "done")
            # the clamps
            sc = self.status(d, json.dumps({"pid": 4242, "state": "working", "percent": 250.7}), root)
            assert sc is not None
            self.assertEqual(sc.percent, 100)
            sc = self.status(d, json.dumps({"pid": 4242, "state": "working", "percent": -3, "seconds_done": 5}), root)
            assert sc is not None
            self.assertEqual((sc.percent, sc.seconds_done), (0, 0.0))   # (a lag only while live)
            sc = self.status(d, json.dumps({"pid": 4242, "state": "live", "seconds_done": -1,
                                            "seconds_recorded": 2e9}), root)
            assert sc is not None
            self.assertEqual((sc.seconds_done, sc.seconds_recorded), (0.0, 0.0))
            self.assertEqual(model.live_behind(sc), 0)
            sc = self.status(d, json.dumps({"pid": 4242, "state": "live", "seconds_done": 9, "seconds_recorded": 4}),
                             root)
            self.assertEqual(model.live_behind(sc), 0)   # (ahead is not behind)
            self.assertEqual(self.status(d, json.dumps({"pid": 1e300, "state": "done"}), root).pid, 0)
            # not the status file: junk, a key of the wrong kind, NaN, too big
            for text in ("garbage", "[1]", '{"pid": "4242", "state": "live"}', '{"state": 3}',
                         '{"percent": NaN, "state": "done"}', '{"percent": true, "state": "done"}',
                         '{"state": "done", "msg": "' + "x" * 5000 + '"}'):
                self.assertIsNone(self.status(d, text, root), text[:40])
            self.assertEqual(model.live_behind(None), -1)
            self.assertEqual(model.live_behind(model.Scribe(state="working")), -1)

    def test_scribe_alive_reads_proc(self):
        self.assertFalse(model.scribe_alive(os.getpid()))   # (python, not a transcriber)
        self.assertFalse(model.scribe_alive(0))
        self.assertFalse(model.scribe_alive(-4))

    def test_badge(self):
        self.assertEqual(model.live_badge(0), "● live")
        self.assertEqual(model.live_badge(4), "● live")
        self.assertEqual(model.live_badge(5), "● live · 5 s behind")
        self.assertEqual(model.live_badge(-1), "● live")

    def test_live_files(self):
        env = {"XDG_CACHE_HOME": "/c", "HOME": "/h"}
        self.assertEqual(model.live_dir(env), "/c/tapebox/live")
        self.assertEqual(model.live_dir({"XDG_CACHE_HOME": "rel", "HOME": "/h"}), "/h/.cache/tapebox/live")
        self.assertEqual(model.live_json_for("/r/call 1.flac", env), "/c/tapebox/live/call 1.transcript.live.json")
        self.assertEqual(model.live_json_for("/r/a.b.wav", env), "/c/tapebox/live/a.b.transcript.live.json")
        self.assertEqual(model.live_json_for("/r/.hidden", env), "/c/tapebox/live/.hidden.transcript.live.json")
        self.assertEqual(model.live_json_for("/r/", env), "")
        self.assertEqual(model.live_json_for("", env), "")

    def test_selection_rule(self):
        making = "/r/now.flac"
        # nothing picked during the recording: the one being made shows, whatever is selected
        self.assertEqual(model.transcript_subject("recording", making, "/r/old.flac", ""), (making, True))
        self.assertEqual(model.transcript_subject("paused", making, "", ""), (making, True))
        # picked during it: that one
        picked = model.picked_during("recording", making)
        self.assertEqual(picked, making)
        self.assertEqual(model.transcript_subject("recording", making, "/r/old.flac", picked), ("/r/old.flac", False))
        # a new recording starts on live again
        self.assertEqual(model.transcript_subject("recording", "/r/next.flac", "/r/old.flac", picked),
                         ("/r/next.flac", True))
        # idle: the selected one; a pick while idle remembers nothing
        self.assertEqual(model.picked_during("idle", ""), "")
        self.assertEqual(model.transcript_subject("idle", "", "/r/old.flac", ""), ("/r/old.flac", False))

    def test_live_row_and_transcribe_on_it(self):
        self.assertEqual(model.live_row_sub(42.4), "0:42")
        self.assertEqual(model.live_row_sub(3725.0), "1:02:05")
        self.assertEqual(model.live_row_sub(-3.0), "0:00")
        # Transcribe on the recording being made: off -> turned on, and told when it is written down; on -> only said
        on, text = model.live_transcribe_note(False, False)
        self.assertTrue(on)
        self.assertIn("written down when you stop", text)
        self.assertIn("Live text starts with the next recording", text)
        on, text = model.live_transcribe_note(True, True)
        self.assertFalse(on)
        self.assertIn("Live text is being written", text)
        on, text = model.live_transcribe_note(True, False)
        self.assertFalse(on)
        self.assertIn("No live text", text)
        self.assertIn("written down when you stop", text)
        self.assertEqual(model.AGAIN_TITLE.format(name="standup"), 'Write "standup" down again?')
        self.assertEqual(model.AGAIN_DETAIL, "The current transcript and the names you gave are replaced.")

    def test_source(self):
        there = {"/c/a.transcript.live.json"}.__contains__
        live = "/c/a.transcript.live.json"
        self.assertEqual(model.transcript_source("/r/a.flac", True, "", False, live, there), (live, True))
        self.assertEqual(model.transcript_source("/r/a.flac", False, "", True, live, there), (live, True))
        # neither made nor followed; or the live file is not there yet; or the final one is there
        self.assertEqual(model.transcript_source("/r/a.flac", False, "", False, live, there), ("", False))
        self.assertEqual(model.transcript_source("/r/a.flac", True, "", False, "/c/b.json", there), ("", False))
        self.assertEqual(model.transcript_source("/r/a.flac", False, "/r/a.transcript.json", True, live, there),
                         ("/r/a.transcript.json", False))

    def test_rows(self):
        sp = (model.Speaker("a", "Ann", "mic", 1, False, False), model.Speaker("b", "Bo", "call", 1, False, False))
        lines = tuple(model.Line(i, i + 0.5, who, f"t{i}") for i, who in enumerate("aabba"))
        rows = model.transcript_rows(model.Transcript("en", "English", "", "", sp, lines))
        self.assertEqual([(ln.start, name) for ln, name in rows], [(0, "Ann"), (1, ""), (2, "Bo"), (3, ""), (4, "Ann")])
        rows = model.transcript_rows(model.Transcript("en", "English", "", "", sp[:1], lines[:2]))
        self.assertEqual([name for _ln, name in rows], ["", ""])    # (one voice: no names)


class ShareTest(unittest.TestCase):
    def test_args(self):
        self.assertEqual(model.share_args("/r/a.flac", "html"), ["share", "/r/a.flac", "--json", "--html"])
        self.assertEqual(model.share_args("/r/a.flac", "video"), ["share", "/r/a.flac", "--json", "--video"])
        self.assertEqual(model.share_args("/r/a.flac", "subtitles"), ["share", "/r/a.flac", "--json", "--subtitles"])
        self.assertEqual(model.share_args("/r/a.flac", "all"), ["share", "/r/a.flac", "--json"])
        self.assertEqual([k for k, _l in model.SHARE_KINDS], ["html", "video", "subtitles", "all"])

    def line(self, **kw):
        d = {"ok": True, "recording": "/r/a.flac", "transcript": True, "made": [], "skipped": [], "notes": []}
        d.update(kw)
        return json.dumps(d)

    def test_made(self):
        out = self.line(made=[{"kind": "html", "path": "/r/a.html", "bytes": 10},
                              {"kind": "srt", "path": "/r/a.srt", "bytes": 1},
                              {"kind": "vtt", "path": "/r/a.vtt", "bytes": 1}])
        r = model.share_result(0, out + "\n")
        self.assertEqual(r, model.Shared("Made a.html, a.srt, a.vtt", False, "/r/a.html", "/r/a.html"))
        # no page: the first file made is the one offered
        r = model.share_result(0, self.line(made=[{"kind": "srt", "path": "/r/a.srt"}, {"kind": "vtt", "path": "/r/a.vtt"}]))
        self.assertEqual((r.page, r.path), ("", "/r/a.srt"))

    def test_skipped_and_notes(self):
        out = "tapebox: some noise on stderr\n" + self.line(
            made=[{"kind": "html", "path": "/r/a.html"}],
            skipped=[{"kind": "mp4", "why": "ffmpeg is not installed"}, {"kind": "srt", "why": "another reason"}],
            notes=["the video is over 10 MB: some chats refuse it", "a second note"])
        r = model.share_result(2, out)
        self.assertEqual(r.text, "Made a.html \u00b7 Skipped mp4: ffmpeg is not installed \u00b7 Skipped srt: another "
                                 "reason \u00b7 the video is over 10 MB: some chats refuse it \u00b7 a second note")
        self.assertTrue(r.error)

    def test_no_transcript(self):
        why = 'no transcript: run "tapebox transcribe FILE" first'
        r = model.share_result(2, self.line(made=[{"kind": "html", "path": "/r/a.html"}],
                                            skipped=[{"kind": "srt", "why": why}, {"kind": "vtt", "why": why}],
                                            notes=[why + ", then share again"]))
        self.assertEqual(r.text, "Made a.html \u00b7 This recording has no transcript yet: Transcribe it first.")
        self.assertFalse(r.error)      # (exit 2, but only for want of a transcript: not an error, as the TUI)
        r = model.share_result(0, self.line(made=[{"kind": "html", "path": "/r/a.html"}], notes=[why]))
        self.assertEqual(r.text, "Made a.html \u00b7 This recording has no transcript yet: Transcribe it first.")
        self.assertFalse(r.error)
        r = model.share_result(2, self.line(skipped=[{"kind": "srt", "why": why}, {"kind": "mp4", "why": "no ffmpeg"}]))
        self.assertEqual(r.text, "Nothing made \u00b7 Skipped mp4: no ffmpeg \u00b7 " + model.NO_TRANSCRIPT)
        self.assertTrue(r.error)

    def test_failed(self):
        r = model.share_result(1, json.dumps({"ok": False, "error": "no such recording: /r/x.flac", "made": [],
                                              "skipped": [], "notes": []}))
        self.assertEqual(r, model.Shared("Cannot share: no such recording: /r/x.flac", True))
        self.assertEqual(model.share_result(127, "cannot run tapebox: not found").text,
                         "Cannot share: cannot run tapebox: not found")
        self.assertEqual(model.share_result(1, "").text, "Cannot make the share files.")
        self.assertEqual(model.share_result(0, "{broken").text, "Nothing made")


if __name__ == "__main__":
    unittest.main()
