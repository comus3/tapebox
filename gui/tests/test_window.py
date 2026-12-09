#!/usr/bin/env python3
"""The window in a headless compositor of its own (labwc, wlroots' headless backend, a scratch runtime dir: never the
desktop's session, its D-Bus or its sound server; no engine either). Skipped without PyGObject + GTK 4 or labwc.

- Resized across the three layouts (and back) by the compositor, as a tiling one does: each comes, nothing raises,
  GTK warns about nothing.
- A layout change moves the sections and keeps what they hold: a fader's place, the microphone picked, the selected
  recording, where the transcript is scrolled to; a fader moved afterwards talks once (no handler added twice).
- The cassette's frame clock and the resource panel's timer run while they are mapped, focused or not (another
  window has the focus: the cassette still draws), and stop while the window is hidden (or the cassette's page is
  not the one shown); both come back.
- Least sizes: one column fits a 360 px wide window, two narrow columns 700 px, two roomy columns layout.ROOMY,
  three columns 1400 px, in both shipped themes.
- The live transcript (a fake scribe.json naming a process that IS called tapebox-scribe, and a live file): the
  badge, how far behind, "listening...", new lines read and the newest in view, nothing to copy or play yet; a
  pick in the list during the recording shows that recording, a new recording is live again, and after it
  "finishing..." while the full pass runs. Share through a stub tapebox: what it made, the next step, a recording
  with no transcript, Stop sharing. The Share button and the badge show in all three layouts.
"""
import atexit
import dataclasses
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
import wave

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))

STEP_S = 6.0      # seconds a step may take (a busy machine: the compositor, GTK's first frames)


# the one warning let through: GTK's height-for-width estimate for a box holding wrapping labels can be a few px
# short while the window is being resized ("Trying to measure GtkBox for height of 1259, but it needs at least
# 1264"); GTK clamps, nothing shows. Anything else still fails.
KNOWN_GTK_WARNING = re.compile(r"Trying to measure GtkBox for height of \d+, but it needs at least \d+\.?")


def _have_gtk() -> bool:
    try:
        import gi
        gi.require_version("Gtk", "4.0")
        return True
    except (ImportError, ValueError):
        return False


class Nested:
    """labwc on the headless backend, in a scratch runtime dir"""

    def __init__(self) -> None:
        self.tmp = tempfile.mkdtemp(prefix="tapebox-gui-test.")
        self.run = os.path.join(self.tmp, "run")
        os.mkdir(self.run, 0o700)
        for d in ("home", "config", "tb", "cache"):
            os.mkdir(os.path.join(self.tmp, d))
        env = {k: v for k, v in os.environ.items()
               if k not in ("WAYLAND_DISPLAY", "DISPLAY", "DBUS_SESSION_BUS_ADDRESS", "HYPRLAND_INSTANCE_SIGNATURE",
                            "SWAYSOCK", "PIPEWIRE_REMOTE", "XDG_SESSION_TYPE")}
        env.update(XDG_RUNTIME_DIR=self.run, HOME=os.path.join(self.tmp, "home"),
                   XDG_CONFIG_HOME=os.path.join(self.tmp, "config"), WLR_BACKENDS="headless",
                   WLR_RENDERER="pixman", WLR_HEADLESS_OUTPUTS="1", WLR_LIBINPUT_NO_DEVICES="1")
        self.log = open(os.path.join(self.tmp, "labwc.log"), "wb")
        self.proc = subprocess.Popen(["labwc"], env=env, stdout=self.log, stderr=subprocess.STDOUT,
                                     stdin=subprocess.DEVNULL)
        until = time.monotonic() + 10
        while not os.path.exists(os.path.join(self.run, "wayland-0")):
            if self.proc.poll() is not None or time.monotonic() > until:
                self.stop()
                raise unittest.SkipTest("labwc does not start here (headless)")
            time.sleep(0.05)
        self.env = env
        # an output big enough for three columns (the headless one starts at 1280x720)
        out = subprocess.run(["wlr-randr"], env={**env, "WAYLAND_DISPLAY": "wayland-0"}, capture_output=True,
                             text=True, timeout=10).stdout.split()
        if not out or subprocess.run(["wlr-randr", "--output", out[0], "--custom-mode", "1920x1200"],
                                     env={**env, "WAYLAND_DISPLAY": "wayland-0"}, capture_output=True,
                                     timeout=10).returncode != 0:
            self.stop()
            raise unittest.SkipTest("wlr-randr cannot size the headless output")

    def stop(self) -> None:
        if self.log.closed:
            return
        if self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)   # (this process, started above: its pid only)
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        self.log.close()
        shutil.rmtree(self.tmp, ignore_errors=True)


NESTED: Nested | None = None


def setUpModule() -> None:
    global NESTED
    if not _have_gtk():
        raise unittest.SkipTest("PyGObject with GTK 4 is not installed")
    if shutil.which("labwc") is None or shutil.which("wlr-randr") is None:
        raise unittest.SkipTest("labwc or wlr-randr is not installed: no headless compositor for the window")
    NESTED = Nested()
    atexit.register(NESTED.stop)   # (also when the run is interrupted: no compositor left behind)
    # this process becomes a client of the nested compositor only (GTK reads these when it starts)
    for k in ("DISPLAY", "DBUS_SESSION_BUS_ADDRESS", "PIPEWIRE_REMOTE"):
        os.environ.pop(k, None)
    os.environ.update(XDG_RUNTIME_DIR=NESTED.run, WAYLAND_DISPLAY="wayland-0", GDK_BACKEND="wayland",
                      HOME=NESTED.env["HOME"], XDG_CONFIG_HOME=NESTED.env["XDG_CONFIG_HOME"], GSK_RENDERER="cairo",
                      GSETTINGS_BACKEND="memory", GTK_A11Y="none", NO_AT_BRIDGE="1",
                      TAPEBOX_GUI_BIN="true", TAPEBOX_RUN_DIR=os.path.join(NESTED.tmp, "tb"),
                      XDG_CACHE_HOME=os.path.join(NESTED.tmp, "cache"),
                      TAPEBOX_GUI_AUDIO_SINK="fakesink", PIPEWIRE_RUNTIME_DIR=NESTED.run)


def tearDownModule() -> None:
    if NESTED is not None:
        NESTED.stop()


def _wav(path: str, seconds: float) -> None:
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(8000)
        w.writeframes(b"\0\0" * int(8000 * seconds))


class Driver(unittest.TestCase):
    """one window (one Gtk.Application) per theme, driven step by step from its main loop"""

    def drive(self, theme_name: str, script: "list") -> list[str]:
        from gi.repository import Gdk, Gio, GLib, Gtk
        from tapeboxgui import window
        errors: list[str] = []
        old_hook = sys.excepthook

        def hook(kind, value, tb):  # an exception in a GTK callback is printed, not raised: catch it here
            errors.append(f"{kind.__name__}: {value}")
            old_hook(kind, value, tb)
        sys.excepthook = hook
        # GTK's own complaints (a size it cannot honour, a widget measured wrong) fail the run too
        flags = GLib.LogLevelFlags.LEVEL_WARNING | GLib.LogLevelFlags.LEVEL_CRITICAL
        def gtk_warning(_domain, _level, msg, *_a):
            if not KNOWN_GTK_WARNING.fullmatch(msg or ""):
                errors.append(f"Gtk: {msg}")
        gtk_log = GLib.log_set_handler("Gtk", flags, gtk_warning)
        app = Gtk.Application(application_id="io.github.comus3.Tapebox.Test",
                              flags=Gio.ApplicationFlags.NON_UNIQUE)
        steps = list(script)
        state: dict = {"deadline": 0.0}

        def advance() -> bool:
            tb = state["tb"]
            while steps:
                cond, act, what = steps[0]
                if cond is not None and not cond(tb):
                    if time.monotonic() > state["deadline"]:
                        errors.append(f"timed out: {what}")
                        steps.clear()
                        break
                    return True
                steps.pop(0)
                if os.environ.get("TB_DEBUG"):
                    print("step:", what, file=sys.stderr, flush=True)
                try:
                    if act is not None:
                        act(tb)
                except Exception as e:   # (raised out of here, GLib would drop the source: the test would hang)
                    errors.append(f"{what}: {type(e).__name__}: {e}")
                    steps.clear()
                    break
                state["deadline"] = time.monotonic() + STEP_S
                return True
            tb.win.close()
            app.quit()
            return False

        def activate(a):
            state["css"] = window.load_css(theme_name)
            state["tb"] = window.Tapebox(a, False)
            state["deadline"] = time.monotonic() + STEP_S * 2
            GLib.timeout_add(40, advance)

        def watchdog() -> bool:
            errors.append("the whole run took too long")
            app.quit()
            return False
        GLib.timeout_add_seconds(int(STEP_S * len(steps) + 30), watchdog)
        app.connect("activate", activate)
        try:
            app.run([])
        finally:
            sys.excepthook = old_hook
            GLib.log_remove_handler("Gtk", gtk_log)
            if "css" in state:   # (the next theme on its own)
                Gtk.StyleContext.remove_provider_for_display(Gdk.Display.get_default(), state["css"])
        return errors



class WindowTest(Driver):
    def test_layouts_keep_state(self):
        from gi.repository import Gtk
        from tapeboxgui import layout as L
        folder = tempfile.mkdtemp(dir=NESTED.tmp)
        for i in range(3):
            _wav(os.path.join(folder, f"call {i}.wav"), 0.2)
            os.utime(os.path.join(folder, f"call {i}.wav"), (1e9 + i, 1e9 + i))
        calls = {"fader": 0}
        keep: dict = {}

        def size(w, h):
            return lambda tb: tb.win.set_default_size(w, h)

        def is_(name, narrow=None):
            def cond(tb):
                return (tb.layout == name and not tb.layout_soon and tb.win.get_width() > 0
                        and (narrow is None or tb.arranged.narrow == narrow))
            return cond

        def prime(tb):
            # no engine: the line goes quiet and the controls are the test's (what the engine says would refill
            # them: _apply; a layout change never calls it)
            tb.link.close()
            tb._apply = lambda: None
            tb.st = dataclasses.replace(tb.st, folder=folder)
            tb._refresh_recordings()
            assert len(tb.rows) == 3, len(tb.rows)
            tb.list.select_row(tb.rows[1].row)
            tb.updating = True
            tb._fill(tb.mic_dd, ["System default (A)", "Mic A", "Mic B"], 2)
            tb.updating = False
            tb.strips["call"].fader.set_value(0.3)
            for i in range(150):
                tb.lines.append(Gtk.Label(label=f"line {i}"))
            keep["selected"] = tb.selected

        def long(tb):
            adj = tb.lines_scroll.get_vadjustment()
            return adj.get_page_size() > 0 and adj.get_upper() > adj.get_page_size() + 400

        def scroll(tb):
            tb.lines_scroll.get_vadjustment().set_value(300.0)

        def kept(tb):
            assert tb.mic_dd.get_selected() == 2, tb.mic_dd.get_selected()
            assert abs(tb.strips["call"].fader.get_value() - 0.3) < 1e-9, tb.strips["call"].fader.get_value()
            assert tb.selected == keep["selected"], tb.selected
            row = tb.list.get_selected_row()
            assert row is not None and row is tb.rows[1].row
            assert len(tb.rows) == 3
            assert tb.strips["mic"].box.get_parent() is tb.strip_grid
            for sec in (tb.sec_recorder, tb.sec_mixer, tb.sec_recs, tb.sec_words, tb.sec_res):
                assert sec.get_parent() is not None
            assert tb.logo.get_parent() is not None

        def scrolled(tb):
            if tb.lines.get_mapped():
                adj = tb.lines_scroll.get_vadjustment()
                assert abs(adj.get_value() - 300.0) < 1.0, adj.get_value()

        def page(name):
            return lambda tb: tb.stack.set_visible_child_name(name)

        def running(tb):
            assert tb.logo.tick_id != 0, "the cassette's clock stopped while it shows"
            assert tb.resources.timer != 0, "the resource panel stopped while it shows"

        def stopped(tb):
            assert tb.logo.tick_id == 0, "the cassette's clock runs while hidden"
            assert tb.resources.timer == 0, "the resource panel samples while hidden"

        def blur(tb):
            keep["other"] = Gtk.Window(title="another window")
            keep["other"].present()

        def unfocused(tb):
            if tb.win.is_active():
                return False
            keep.setdefault("drawn", tb.logo.drawn_at)
            return tb.logo.drawn_at > keep["drawn"] + 0.3   # frames go on, half a second later and more

        def refocus(tb):
            keep.pop("other").destroy()
            keep.pop("drawn", None)

        def fader_once(tb):
            tb._on_fader = lambda key: calls.__setitem__("fader", calls["fader"] + 1)
            tb.strips["mic"].fader.set_value(0.42)
            assert calls["fader"] == 1, calls["fader"]

        def fits(limit):
            def check(tb):
                body = tb.viewport.get_child()
                pad = 16 if tb.arranged.narrow else 24
                least = body.measure(Gtk.Orientation.HORIZONTAL, -1)[0] + pad
                keep.setdefault("least", {})[f"{tb.layout}{'-narrow' if tb.arranged.narrow else ''}"] = least
                assert least <= limit, f"{tb.layout}: {least} px > {limit}"
            return check

        script = [
            (is_(L.TWO, False), prime, "two roomy columns at the default size"),
            (long, scroll, "the transcript scrolled"),
            (None, kept, "state in two columns"),
            (None, running, "clocks run in two columns"),
            (None, fits(L.ROOMY), "two roomy columns fit"),
            (None, size(600, 900), "to one column"),
            (is_(L.ONE), kept, "state in one column"),
            (None, fits(360), "one column fits 360 px"),
            (None, running, "clocks run on the recorder page"),
            (None, page("transcript"), "the transcript page"),
            (lambda tb: tb.lines.get_mapped(), None, "the transcript page shows"),
            (None, scrolled, "the transcript keeps its place in one column"),
            (None, stopped, "the cassette's page is not shown: nothing ticks"),
            (None, page("recorder"), "the recorder page"),
            (lambda tb: tb.logo.get_mapped(), running, "clocks again on the recorder page"),
            (None, size(360, 640), "a phone-wide window"),
            (lambda tb: tb.win.get_width() <= 400 and not tb.layout_soon, kept, "state at 360 px"),
            (None, size(800, 700), "two narrow columns"),
            (is_(L.TWO, True), kept, "state in two narrow columns"),
            (None, fits(700), "two narrow columns fit 700 px"),
            (None, scrolled, "the transcript keeps its place in two narrow columns"),
            (None, size(1600, 1000), "to three columns"),
            (is_(L.THREE), kept, "state in three columns"),
            (None, fits(1400), "three columns fit 1400 px"),
            (None, scrolled, "the transcript keeps its place in three columns"),
            (None, running, "clocks run in three columns"),
            (None, blur, "another window takes the focus"),
            (unfocused, running, "the cassette turns in a window without the focus"),
            (None, refocus, "the other window gone"),
            (None, lambda tb: tb.win.set_visible(False), "the window hidden"),
            (lambda tb: not tb.win.get_mapped(), stopped, "nothing ticks while hidden"),
            (None, lambda tb: tb.win.present(), "the window back"),
            (lambda tb: tb.logo.get_mapped(), running, "the clocks come back"),
            (None, size(1180, 720), "back to two columns"),
            (is_(L.TWO, False), kept, "state back in two columns"),
            (None, fader_once, "a fader talks once after all the moves"),
        ]
        for theme_name in ("glass", "ice"):
            calls["fader"] = 0
            with self.subTest(theme=theme_name):
                errors = self.drive(theme_name, script)
                self.assertEqual(errors, [])
                print(f"  {theme_name}: least widths {keep.get('least')}", file=sys.stderr)


# a stand-in for the tapebox program: share answers as the real one does (one JSON line), --video takes its
# time (to be stopped); anything else fails
STUB = """#!/bin/sh
[ "$1" = share ] || exit 1
stem=${2%.*}
case "$4" in
--html) printf '{"ok":true,"recording":"%s","transcript":true,"made":[{"kind":"html","path":"%s.html","bytes":9}],"skipped":[],"notes":[]}\\n' "$2" "$stem"; exit 0 ;;
--subtitles) printf '{"ok":true,"recording":"%s","transcript":false,"made":[],"skipped":[{"kind":"srt","why":"no transcript: run tapebox transcribe FILE first"},{"kind":"vtt","why":"no transcript: run tapebox transcribe FILE first"}],"notes":[]}\\n' "$2"; exit 2 ;;
--video) exec sleep 30 ;;
esac
exit 1
"""


def _json(path: str, d: dict) -> None:
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".part", "w", encoding="utf-8") as f:
        json.dump(d, f)
    os.replace(path + ".part", path)   # (as the transcriber writes: never half a file)


def _live(lines: int) -> dict:
    return {"tapebox_transcript": 1, "live": True, "recording": "now.wav", "language": "en",
            "language_name": "English", "speakers": [{"id": "mic-1", "name": "You", "source": "mic", "seconds": 3}],
            "lines": [{"start": i * 5.0, "end": i * 5.0 + 2.5, "speaker": "mic-1", "text": f"live line {i}"}
                      for i in range(lines)]}


class LiveShareTest(Driver):
    def test_live_and_share(self):
        from tapeboxgui import layout as L
        from tapeboxgui import model
        folder = tempfile.mkdtemp(dir=NESTED.tmp)
        for i in range(2):
            _wav(os.path.join(folder, f"call {i}.wav"), 0.2)
            os.utime(os.path.join(folder, f"call {i}.wav"), (1e9 + i, 1e9 + i))
        stub = os.path.join(NESTED.tmp, "stub-tapebox")
        with open(stub, "w") as f:
            f.write(STUB)
        os.chmod(stub, 0o755)
        # a process named tapebox-scribe: sleep under that name (ours: its pid only is signalled, below)
        scribe = os.path.join(NESTED.tmp, "tapebox-scribe")
        shutil.copy("/bin/sleep", scribe)
        proc = subprocess.Popen([scribe, "300"], stdin=subprocess.DEVNULL)
        self.addCleanup(lambda: (proc.terminate(), proc.wait()))
        run_dir, cache = os.environ["TAPEBOX_RUN_DIR"], os.environ["XDG_CACHE_HOME"]
        now, nxt = os.path.join(folder, "now.wav"), os.path.join(folder, "next.wav")
        status = os.path.join(run_dir, "scribe.json")
        live_now = model.live_json_for(now)
        self.assertTrue(live_now.startswith(cache + "/"), live_now)
        keep: dict = {}

        def recording(file):
            def act(tb):
                tb.st = dataclasses.replace(tb.st, state="recording", file=file, folder=folder)
                tb._refresh_recordings()
            return act

        def prime(tb):
            tb.link.close()
            tb._apply = lambda: None
            tb.connected = True        # (the engine is the test's: no socket)
            tb.bin = stub
            spawn = tb._spawn
            keep["asked"] = []     # (this theme's window only)

            def asked(args, done):   # every program the window runs, to check none reads the file being made
                keep.setdefault("asked", []).append(list(args))
                return spawn(args, done)
            tb._spawn = asked
            tb.st = dataclasses.replace(tb.st, folder=folder)
            tb._refresh_recordings()
            assert len(tb.rows) == 2, len(tb.rows)
            tb.list.select_row(tb.rows[0].row)

        def scribe_says(state, rec, **kw):
            return lambda tb: _json(status, {"pid": proc.pid, "state": state, "recording": rec, **kw})

        def live(tb):
            return tb.tr_live and tb.words_badge.get_text().startswith("\u25cf live")

        def empty_live(tb):
            assert tb.words_badge.get_text() == "● live · 7 s behind", tb.words_badge.get_text()
            assert tb.lines_empty.get_text() == "listening… nothing written down yet", tb.lines_empty.get_text()
            assert not tb.line_rows

        def at_end(tb):
            adj = tb.lines_scroll.get_vadjustment()
            return (len(tb.line_rows) == 60 and adj.get_upper() > adj.get_page_size() > 0
                    and adj.get_value() >= adj.get_upper() - adj.get_page_size() - 1)

        def nothing_yet(tb):
            assert tb.words_badge.get_text() == "● live", tb.words_badge.get_text()   # (under 5 s behind)
            assert all(r.get_child().get_opacity() < 1 and r.get_child().has_css_class("name")
                       for r, _l in tb.line_rows), "live lines are dim, at the normal size"
            assert not tb.speakers_row.get_visible(), "no speakers to rename while live"
            for b in (tb.wcopy_btn, tb.wopen_btn):
                assert not b.get_sensitive(), b.get_label()
            # the recording being made has the first row of the list, selected: Transcribe there is about it alone
            assert tb.live_row is not None and tb.list.get_selected_row() is tb.live_row
            assert tb.list.get_row_at_index(0) is tb.live_row and tb.selected == ""
            assert tb.transcribe_btn.get_sensitive() and tb.transcribe_btn.get_label() == "Transcribe"
            assert not any(w.get_sensitive() for w in (tb.play_btn, tb.rename_btn, tb.delete_btn)), "nothing of a file"
            tb._on_line(tb.lines, tb.line_rows[3][0])
            assert tb.said == model.LIVE_WAIT, tb.said
            assert tb.player.state != "playing"
            tb._say("")
            tb._speaker_open("mic-1")
            assert tb.said == model.LIVE_WAIT and not tb.speaker_pop.get_visible()

        def pick(tb):
            tb.list.select_row(tb.rows[1].row)

        def picked(tb):
            assert tb.list.get_selected_row() is not tb.live_row and tb.live_row is not None
            assert not tb.tr_live and tb.words_badge.get_text() == ""
            assert tb.words_state.get_text() == "Not written down yet.", tb.words_state.get_text()
            assert tb.back_live_btn.get_visible(), "a way back to live"

        def live_row_click(tb):
            assert tb.live_row is not None
            tb.list.select_row(tb.live_row)         # what a click on it does

        def on_live_row(tb):
            return live(tb) and tb.list.get_selected_row() is tb.live_row and not tb.back_live_btn.get_visible()

        def transcribe_on_live(tb):
            # Transcribe while the live view shows: never another recording; "transcribe" is turned on and said
            assert tb.picked_during == "" and tb.selected == ""
            before = len(keep["asked"])
            tb.st = dataclasses.replace(tb.st, transcribe=False)
            tb.transcribe_btn.emit("clicked")
            assert tb.auto_words_chk.get_active(), "the engine is told: transcribe on"
            assert tb.said == "This recording will be written down when you stop. Live text starts with the next recording.", tb.said
            assert not [a for a in keep["asked"][before:] if a and a[0] == "transcribe"], keep["asked"][before:]
            tb.st = dataclasses.replace(tb.st, transcribe=True)
            tb.transcribe_btn.emit("clicked")
            assert tb.said == "Live text is being written for this recording; it is written down in full when you stop.", tb.said
            tb.scribe = None
            tb.transcribe_btn.emit("clicked")
            assert tb.said == "No live text for this recording; it will be written down when you stop.", tb.said
            assert not [a for a in keep["asked"][before:] if a and a[0] == "transcribe"], keep["asked"][before:]
            assert tb.list.get_selected_row() is tb.live_row and tb.selected == ""
            tb.auto_words_chk.set_active(False)

        def never_read(tb):
            bad = [a for a in keep.get("asked", []) if any(x in (now, nxt) for x in a)]
            assert not bad, bad

        def ended(tb):
            _wav(now, 0.2)
            tb.select_next = now
            tb.st = dataclasses.replace(tb.st, state="idle", file="", last=now)
            tb._refresh_recordings()

        def finishing(tb):
            return tb.tr_live and tb.words_state.get_text() == "finishing… 40%" and tb.selected == now

        def done(tb):
            os.unlink(status)
            os.unlink(live_now)

        def in_layout(name, page=None):
            def act(tb):
                tb.win.set_default_size(*{L.ONE: (600, 900), L.TWO: (1180, 720), L.THREE: (1600, 1000)}[name])
            def cond(tb):
                return tb.layout == name and not tb.layout_soon
            return [(None, act, f"to {name}"), (cond, None, f"{name} laid out")]

        def shows(*widgets):
            def cond(tb):
                return all(getattr(tb, w).get_mapped() for w in widgets)
            return cond

        def page(name):
            return lambda tb: tb.stack.set_visible_child_name(name)

        def share(kind):
            return lambda tb: tb._share(kind)

        def idle_share(tb):
            return tb.share_proc is None and bool(tb.said)

        def made(tb):
            assert tb.said == "Made call 0.html", tb.said
            assert not tb.message.has_css_class("warn")
            assert tb.shared.page == os.path.join(folder, "call 0.html"), tb.shared
            assert tb.shared_pop.get_visible() and tb.shared_page_btn.get_visible()
            tb._shared_copy()
            assert tb.said == "Path sent to the clipboard." and not tb.shared_pop.get_visible()

        def no_transcript(tb):
            assert tb.said == "Nothing made \u00b7 " + model.NO_TRANSCRIPT, tb.said
            assert not tb.message.has_css_class("warn"), "no transcript is not an error"
            assert not tb.shared_pop.get_visible()     # (nothing made: nothing to offer)

        def open_menu(tb):
            tb._share_click()
            assert tb.share_pop.get_visible()
            assert [b.get_label() for b in tb.share_items] == [k[1] for k in model.SHARE_KINDS]

        def running(tb):
            return tb.share_proc is not None and tb.share_btn.get_label() == "Stop sharing" \
                and tb.said == "Making share files for call 0..."

        script = [
            (lambda tb: tb.win.get_width() > 0, prime, "a window with two recordings"),
            (None, scribe_says("live", now, seconds_done=2.0, seconds_recorded=9.2), "a transcriber follows"),
            (None, recording(now), "the engine records"),
            (None, lambda tb: _json(live_now, _live(0)), "its first live file, empty"),
            (live, empty_live, "the live box, listening"),
            (None, scribe_says("live", now, seconds_done=40.0, seconds_recorded=41.0), "it catches up"),
            (None, lambda tb: _json(live_now, _live(60)), "sixty lines said"),
            (at_end, nothing_yet, "new lines read, the newest in view, nothing to copy or play"),
            *in_layout(L.ONE), (None, page("transcript"), "the transcript page"),
            (shows("words_badge"), page("recordings"), "the badge in one column"),
            (shows("share_btn"), None, "Share in one column"),
            *in_layout(L.THREE), (shows("words_badge", "share_btn"), None, "the badge and Share in three columns"),
            *in_layout(L.TWO), (shows("words_badge", "share_btn"), None, "the badge and Share in two columns"),
            (lambda tb: at_end(tb), None, "still at the newest line after the moves"),
            (None, pick, "the user picks a recording during the call"),
            (lambda tb: not tb.tr_live, picked, "that recording shows"),
            (None, lambda tb: tb.back_live_btn.emit("clicked"), "Back to live"),
            (lambda tb: live(tb) and not tb.back_live_btn.get_visible(), None, "live again"),
            (None, pick, "the user picks a recording again"),
            (lambda tb: not tb.tr_live, picked, "that recording"),
            (None, live_row_click, "a click on the live row"),
            (on_live_row, transcribe_on_live, "back on the live view, by the row: Transcribe is about it alone"),
            (None, lambda tb: _json(status, {"pid": proc.pid, "state": "live", "recording": now,
                                            "seconds_done": 40.0, "seconds_recorded": 41.0}), "(the transcriber follows again)"),
            (None, pick, "the user picks the recording again"),
            (lambda tb: not tb.tr_live, picked, "that recording again"),
            (None, lambda tb: _json(model.live_json_for(nxt), _live(2)), "the next recording's live file"),
            (None, scribe_says("live", nxt, seconds_done=1.0, seconds_recorded=2.0), "the transcriber follows it"),
            (None, recording(nxt), "a new recording"),
            (live, None, "a new recording starts on live again"),
            (None, lambda tb: os.unlink(model.live_json_for(nxt)), "(its live file gone)"),
            (None, recording(now), "back to the first one"),
            (None, scribe_says("working", now, percent=40), "the full pass after the live one"),
            (None, never_read, "nothing read the file being made"),
            (None, ended, "the recording ends"),
            (finishing, None, "finishing... while the full pass runs"),
            (None, done, "the full pass done"),
            (lambda tb: not tb.tr_live, None, "the live view is over"),
            (None, lambda tb: tb.list.select_row(tb.rows[-1].row), "call 0 selected"),
            (lambda tb: tb.share_btn.get_sensitive() and tb.share_btn.get_label() == "Share…", open_menu,
             "Share... opens its list"),
            (None, share("html"), "a web page"),
            (idle_share, made, "made, and the next step offered"),
            (None, lambda tb: tb._say(""), ""),
            (None, share("subtitles"), "subtitles of a recording with no transcript"),
            (idle_share, no_transcript, "said in the window's words, in the error colour"),
            *in_layout(L.ONE), (None, page("transcript"), "one column, on the transcript page"),
            (None, share("html"), "a web page from there"),
            (lambda tb: tb.shared_pop.get_visible(), None, "the next step offered"),
            (None, lambda tb: None if tb.stack.get_visible_child_name() == "recordings" else (_ for _ in ()).throw(
                AssertionError(tb.stack.get_visible_child_name())), "on the Recordings page"),
            (None, lambda tb: tb.shared_pop.popdown(), ""),
            *in_layout(L.TWO),
            (None, share("video"), "a video (slow)"),
            (running, lambda tb: tb._share_click(), "Stop sharing stops it"),
            (lambda tb: tb.share_proc is None, lambda tb: keep.setdefault("said", tb.said), "it stopped"),
            (None, lambda tb: None if tb.said == "Stopped making share files." else (_ for _ in ()).throw(
                AssertionError(tb.said)), "said so"),
            (None, lambda tb: None if tb.share_btn.get_label() == "Share…" else (_ for _ in ()).throw(
                AssertionError(tb.share_btn.get_label())), "Share... again"),
        ]
        for theme_name in ("glass", "ice"):
            for path in (status, live_now):
                if os.path.exists(path):
                    os.unlink(path)
            if os.path.exists(now):
                os.unlink(now)
            with self.subTest(theme=theme_name):
                self.assertEqual(self.drive(theme_name, script), [])


class TranscribeAgainTest(Driver):
    def test_asks_before_replacing_a_transcript(self):
        from tapeboxgui import model
        folder = tempfile.mkdtemp(dir=NESTED.tmp)
        for name in ("done", "fresh"):
            _wav(os.path.join(folder, f"{name}.wav"), 0.2)
        os.utime(os.path.join(folder, "done.wav"), (1e9, 1e9))
        os.utime(os.path.join(folder, "fresh.wav"), (1e9 + 5, 1e9 + 5))
        _json(os.path.join(folder, "done.transcript.json"),
              {**_live(1), "live": False, "recording": "done.wav", "lines": [
                  {"start": 0.0, "end": 1.0, "speaker": "mic-1", "text": "kept words"}]})
        keep: dict = {"asked": [], "confirms": []}

        def prime(tb):
            tb.link.close()
            tb._apply = lambda: None
            tb.connected = True
            tb.st = dataclasses.replace(tb.st, folder=folder)
            tb._refresh_recordings()
            assert [r.rec.name for r in tb.rows] == ["fresh", "done"], [r.rec.name for r in tb.rows]
            spawn = tb._spawn

            def asked(args, done):
                keep["asked"].append(list(args))
                return spawn(args, done)
            tb._spawn = asked
            tb.bin = "true"
            tb._confirm = lambda message, detail, ok, on_yes: keep["confirms"].append((message, detail, ok, on_yes))

        def select(i):
            return lambda tb: tb.list.select_row(tb.rows[i].row)

        def transcribes():
            return [a for a in keep["asked"] if a and a[0] == "transcribe"]

        def done_selected(tb):
            return tb.selected == os.path.join(folder, "done.wav") and tb.transcript is not None

        def again(tb):
            assert tb.transcribe_btn.get_label() == "Again"
            tb.transcribe_btn.emit("clicked")
            assert len(keep["confirms"]) == 1 and not transcribes(), (keep["confirms"], keep["asked"])
            message, detail, ok, _yes = keep["confirms"][0]
            assert message == 'Write "done" down again?' and detail == model.AGAIN_DETAIL, (message, detail)
            assert ok == "Write it down again"

        def said_yes(tb):
            keep["confirms"][0][3]()
            assert transcribes() == [["transcribe", os.path.join(folder, "done.wav")]], keep["asked"]

        def fresh(tb):
            assert tb.transcribe_btn.get_label() == "Transcribe"
            tb.transcribe_btn.emit("clicked")
            assert len(keep["confirms"]) == 1, "nothing to replace: no question"
            assert transcribes()[-1] == ["transcribe", os.path.join(folder, "fresh.wav")], keep["asked"]

        script = [
            (lambda tb: tb.win.get_width() > 0, prime, "a window with two recordings"),
            (None, select(1), "the one with a transcript"),
            (done_selected, again, "Again asks first, and nothing starts"),
            (None, said_yes, "yes starts it, on that recording"),
            (None, lambda tb: tb.transcribing.clear(), ""),
            (None, select(0), "the one without"),
            (lambda tb: tb.selected.endswith("fresh.wav"), fresh, "Transcribe starts at once"),
        ]
        for theme_name in ("glass",):
            with self.subTest(theme=theme_name):
                self.assertEqual(self.drive(theme_name, script), [])


if __name__ == "__main__":
    unittest.main(verbosity=1)
