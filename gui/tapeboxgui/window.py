"""Tapebox's window: GTK4. The look is a theme (theme.py: glass by default, ice, or a CSS file).

  run(test, theme)   one Gtk.Application, id io.github.comus3.Tapebox (the Wayland app id; a second
                     start presents the running window), window title "Tapebox"

The layout follows the window's own size (layout.py: a tiling compositor picks it): one column below 700 px
wide, the sections as pages of a stack with a switcher; two columns (as below); three columns from 1400 x 900,
the cassette, the recorder and the resources | the mix in big lanes, one per channel, and the mixer | the
recordings and the transcript. A change moves the sections (built once) without touching what they hold; a tile
smaller than a layout's least size scrolls.

Left column
- Recorder: the spinning cassette (logowidget.py), a lamp, the running time, Record / Pause / Stop, a name
  for the next recording, the mix as it scrolls by (red: went into the file; blue: only heard), the
  format, "one more file per channel", the folder.
- Mixer: Microphone, Call, Other sounds, each with its fader, its meter, Mute and who is plugged in;
  then Recording, what goes into the file (its own fader, the limiter). The microphone is picked from
  a list; the call is, by default, every app that uses the microphone (Apps: pin any app to it).
  A grey meter: the sound is there but does not go in (muted).
Right column
- Recordings: the folder's sound files, newest first. A click shows one (its picture, to click or
  drag for a place in it), Enter / double click plays it. Rename, Delete (to the trash), Save a Copy
  in another format, Open Folder. A row can be dragged out as a file (into a chat, a folder).
  A recording made with one more file per channel is one row; "Listen to" picks the channel.
  Share... makes files to send (`tapebox share`: a web page with a player and the transcript, a video, subtitles),
  in the background; then offers to open the page or the folder, or to copy the path.
- Transcript: what is said in the selected recording, and by whom, written down on this machine
  (`tapebox transcribe`: Whisper + a speaker model, nothing leaves the computer). Transcribe / Again,
  Stop, Copy, Open as Text; the speakers as buttons (a click renames one, and "Remember this voice"
  makes the next recordings know it by that name); a click on a line plays the recording from there.
  "Write down each new recording" (and its language) is a setting of the engine: it works with this
  window closed. Progress comes from the transcriber's status file, so a transcription started by the
  engine shows here too. While a recording is made and a transcriber follows it, the box shows what is said
  so far ("live", dim, the newest line in view) until the user picks a recording in the list during it.
  The first row of the list is the recording being made ("Recording now", with its length): selected by itself,
  a click on it brings the live view back. Transcribe on that row writes down only that recording (when it
  ends); Again on a recording that has a transcript asks first.
- Resources (respanel.py): CPU and memory of the engine, this window and the transcriber, the disk (how
  fast the recording grows, the free space and how long it lasts), dropped frames and the rate.

The sound work is the engine's (projects/tapebox): the window is one more client on its socket
(link.py), as the `tapebox` commands and the key are, so they never disagree. Closing the window
changes nothing: a running recording goes on (`tapebox stop`, or a key bound to `tapebox toggle`, ends it).
Ctrl+R starts / stops a recording, F2 renames, Delete deletes, Ctrl+Q / Escape close.

Test hooks (TAPEBOX_GUI_TEST=1):
- one JSON line per state change on stdout (see _emit);
- SIGUSR1 prints {"rects": {name: [x, y, w, h]}} (window coordinates);
  TAPEBOX_GUI_FULLSCREEN=1 opens it fullscreen (window coordinates are then output coordinates);
- TAPEBOX_GUI_BIN: the tapebox program instead of `tapebox` on PATH;
- TAPEBOX_GUI_AUDIO_SINK: where played recordings go (player.py).
"""
from __future__ import annotations

import errno
import json
import os
import shutil
import signal
import sys
import time
from dataclasses import dataclass
from typing import Any, Callable

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
gi.require_version("Pango", "1.0")
from gi.repository import Gdk, Gio, GLib, GObject, Gtk, Pango  # noqa: E402

from . import spawn  # noqa: E402

from . import layout, model, theme  # noqa: E402
from .link import Link  # noqa: E402
from .player import Player  # noqa: E402
from .logowidget import LogoView  # noqa: E402
from .respanel import ResourcePanel  # noqa: E402
from .widgets import Meter, Scrub, Wave  # noqa: E402

APP_ID = "io.github.comus3.Tapebox"
TITLE = "Tapebox"
KEYS_HINT = "tapebox toggle starts and stops a recording: bind it to a key in your desktop."
MAX_ROWS = 300
PEAK_BINS = 600
BIG_LOGO = (300, 230)    # the cassette's size on its own (three columns)
LANE_H = (48, 96)       # a lane of the big mix: least and natural height
SEND_EVERY_MS = 40      # a moving fader talks to the engine this often at most
HOLD = 0.6              # seconds a control the user just moved ignores what the engine says
SAY_FOR = 9.0           # seconds a message stays in the status bar
FADER_MARKS = ((12.0, "+12"), (0.0, "0"), (-12.0, "-12"), (-24.0, "-24"), (-40.0, "-40"))
STRIPS = ("mic", "call", "other", "master")
COPY_FORMATS = ("mp3", "opus", "flac", "wav")
MAX_LINES = 4000         # lines of a transcript shown (the file keeps them all)
LIVE_DIM = 0.55          # the live transcript's lines: the same text, lower contrast
CONTINUED_INDENT = 24    # px: a line of the voice that spoke the line before, under its first


def log(msg: str) -> None:
    print(f"tapebox-window: {msg}", file=sys.stderr, flush=True)


def load_css(spec: str | None) -> Gtk.CssProvider:
    """the theme (theme.py), over the desktop's own GTK style sheets: a theme is complete on its own, so it
    goes above the user's gtk.css too (a user who wants another look passes a theme file)"""
    th = theme.load(theme.pick(spec, os.environ), theme.gtk_errors)
    if th.reason:
        log(th.reason)
    prov = Gtk.CssProvider()
    prov.load_from_string(th.css)
    Gtk.StyleContext.add_provider_for_display(Gdk.Display.get_default(), prov,
                                              Gtk.STYLE_PROVIDER_PRIORITY_USER + 1)
    return prov


def move_noreplace(src: str, dst: str) -> None:
    """rename, never over a file that is there (a hard link then an unlink; plain rename where the
    file system has no hard links, after a look)"""
    try:
        os.link(src, dst)
    except OSError as e:
        if e.errno not in (errno.EPERM, errno.ENOTSUP, errno.EXDEV, errno.EMLINK):
            raise
        if os.path.lexists(dst):
            raise FileExistsError(errno.EEXIST, "already there", dst) from e
        os.rename(src, dst)
        return
    os.unlink(src)


@dataclass
class Strip:
    key: str
    box: Gtk.Box
    meter: Meter
    fader: Gtk.Scale
    readout: Gtk.Button
    note: Gtk.Label
    mute: Gtk.ToggleButton | None = None


@dataclass
class Row:
    rec: model.Recording
    row: Gtk.ListBoxRow
    sub: Gtk.Label


class Window(Gtk.ApplicationWindow):  # type: ignore[misc]  # gi is untyped: Gtk.ApplicationWindow is Any to mypy
    """the application window, which says its size each time it is laid out (the layout follows it)"""
    __gtype_name__ = "TapeboxWindow"

    def __init__(self, on_size: Callable[[int, int], None], **props: Any) -> None:
        super().__init__(**props)
        self.on_size = on_size

    def do_size_allocate(self, width: int, height: int, baseline: int) -> None:
        Gtk.ApplicationWindow.do_size_allocate(self, width, height, baseline)
        self.on_size(width, height)


class Tapebox:
    def __init__(self, gapp: Gtk.Application, test: bool = False) -> None:
        self.test = test
        self.bin = os.environ.get("TAPEBOX_GUI_BIN") or shutil.which("tapebox") or "tapebox"
        self.home = os.path.expanduser("~")
        self.st = model.State()
        self.connected = False
        self.down_why = ""
        self.updating = False            # set while the code (not the user) moves a control
        self.touched: dict[str, float] = {}
        self.to_send: dict[str, str] = {}
        self.send_timer = 0
        self.vol = {k: 0.0 for k in STRIPS}
        self.rec_seconds = 0.0
        self.was_recording = False
        self.said = ""
        self.said_at = 0.0
        self.last_json = ""
        # the recordings
        self.rows: list[Row] = []
        self.rec_key: list[tuple[str, float, int, tuple[str, ...], str, float]] | None = None
        self.lengths: dict[tuple[str, float, int], float] = {}
        self.asking: set[tuple[str, float, int]] = set()
        self.selected = ""               # the selected recording's path
        self.listen = ""                 # what the picture shows and Play plays: it, or one of its channels
        self.listen_paths: list[str] = []
        self.select_next = ""            # a recording to select once the list shows it
        self.folder_shown = ""
        self.file_shown = ""
        self.monitor: Any = None
        self.refresh_timer = 0
        self.peaks: dict[tuple[str, float, int], list[float]] = {}
        self.peaks_proc: Any = None
        self.peaks_for = ""
        self.copying = False
        self.choosing = False            # the folder dialog is open
        self.seek_sent = 0.0
        self.apps_key: tuple[Any, ...] | None = None
        self.mic_key: tuple[Any, ...] | None = None
        self.fmt_key: tuple[str, ...] | None = None
        self.copy_key: tuple[str, ...] | None = None
        self.tracks_key: tuple[str, ...] | None = None
        # the transcript of the selected recording
        self.transcript: model.Transcript | None = None
        self.transcript_key: tuple[str, int, int, bool] | None = None   # (file, mtime, size, live) shown
        self.scribe: model.Scribe | None = None     # what the transcriber at work says
        self.scribe_key: tuple[Any, ...] | None = None
        self.scribe_seen = False                    # a transcriber was at work (working or live) when last looked
        self.scribe_fail = ""                       # its live pass failed, its full pass may still do better
        self.live_behind = -1                       # seconds the live transcript is behind (-1: none is live)
        self.finishing = False                      # the full pass after a live one
        self.tr_live = False                        # the transcript shown is the live one (still being written)
        self.picked_during = ""                     # the recording being made when the user last picked in the list
        self.live_row: Gtk.ListBoxRow | None = None  # the list's first row while a recording is made (not in rows)
        self.live_sub: Gtk.Label | None = None      # its clock
        self.by_code = False                        # the code (not the user) selects a row
        # share (tapebox share): its process while it runs, and what the last one made
        self.share_proc: Any = None
        self.share_stopping = False
        self.shared = model.Shared("", False)
        self.scribe_checked = 0.0
        self.transcribing: set[str] = set()         # recordings this window asked to write down
        self.scribe_procs: dict[str, Any] = {}      # their processes (tapebox execs the transcriber in place)
        self.line_rows: list[tuple[Any, model.Line]] = []
        self.rename_for = ""                        # the recording the rename box is open for
        self.speaker_rec = ""                       # ... and the one the speaker box is open for
        self.speaker_for = ""                       # the speaker the rename box is open for
        self.lang_key: tuple[str, ...] | None = None
        self.strips_per_row = 0                     # the mixer: strips in a row (4, or 2: two rows)

        self._build(gapp)
        self.player = Player(self._on_player, self._say)
        self.link = Link(self.bin, self._on_message, self._on_link)
        self._apply()
        if test and os.environ.get("TAPEBOX_GUI_FULLSCREEN") == "1":
            self.win.fullscreen()
        self.win.present()
        self.link.start()
        GLib.timeout_add(50, self._tick)

    # ---- building ---------------------------------------------------------------------
    def _build(self, gapp: Gtk.Application) -> None:
        self.win = Window(self._on_size, application=gapp, title=TITLE)
        self.win.add_css_class("tapebox")
        self.win.set_default_size(1180, 720)
        self.win.connect("close-request", self._on_close)
        outer = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        outer.add_css_class("body")
        self.win.set_child(outer)

        # the sections are built once; a layout (layout.py) only moves them between its columns or pages, so
        # what they hold (a fader, the selection, the transcript's scroll) and their signals stay as they are
        self.sec_recorder = self._build_recorder()
        self.sec_mixer = self._build_mixer()
        self.sec_recs = self._build_recordings()
        self.sec_words = self._build_transcript()
        self.resources = ResourcePanel()
        self.sec_res = self._group("Resources", self.resources)
        self.sec_lanes = self._build_lanes()
        for w in (self.sec_mixer, self.sec_recs, self.sec_words, self.sec_lanes):
            w.set_vexpand(True)

        # one column: the sections are pages of a stack (the switcher above, shown only then)
        self.stack = Gtk.Stack(vexpand=True, hhomogeneous=False, vhomogeneous=False)
        self.pages: dict[str, Gtk.Box] = {}
        for name, title in layout.PAGES:
            self.pages[name] = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10, vexpand=True)
            self.stack.add_titled(self.pages[name], name, title)
        self.switcher = Gtk.StackSwitcher(stack=self.stack, halign=Gtk.Align.CENTER, visible=False)
        self.switcher.add_css_class("pages")
        outer.append(self.switcher)
        # Alt+1..4 pick a page (see _on_key); the tooltips name them
        button = self.switcher.get_first_child()
        for i, (_name, title) in enumerate(layout.PAGES, 1):
            if button is not None:
                button.set_tooltip_text(f"{title} (Alt+{i})")
                button = button.get_next_sibling()
        # a tile smaller than a layout's least size scrolls instead of pushing the window past it
        self.viewport = Gtk.Viewport(vscroll_policy=Gtk.ScrollablePolicy.MINIMUM,
                                     hscroll_policy=Gtk.ScrollablePolicy.MINIMUM)
        self.scroller = Gtk.ScrolledWindow(child=self.viewport, vexpand=True, propagate_natural_width=True,
                                           propagate_natural_height=True)
        self.scroller.add_css_class("layout")
        outer.append(self.scroller)
        self.layout = ""
        self.layout_soon = 0
        self.arranged: layout.Arrangement | None = None
        self._set_layout(layout.TWO, 1180)

        bar = Gtk.Box(spacing=4)
        bar.add_css_class("statusbar")
        self.message = Gtk.Label(label=KEYS_HINT, xalign=0, hexpand=True, ellipsize=Pango.EllipsizeMode.END)
        self.message.add_css_class("cell")
        self.facts = Gtk.Label(label="", xalign=1)
        self.facts.add_css_class("cell")
        bar.append(self.message)
        bar.append(self.facts)
        outer.append(bar)

        keys = Gtk.EventControllerKey(propagation_phase=Gtk.PropagationPhase.CAPTURE)
        keys.connect("key-pressed", self._on_key)
        self.win.add_controller(keys)

    # ---- the layout for the window's size ------------------------------------------------------
    def _on_size(self, width: int, height: int) -> None:
        """(from the window's size_allocate: the widget tree must not change there, so the move waits for an
        idle moment, then reads the size again)"""
        if width <= 0 or height <= 0:
            return
        name = layout.layout_for(width, height, self.layout or None)
        if (name != self.layout or layout.arrange(name, width, self.arranged) != self.arranged) \
                and not self.layout_soon:
            self.layout_soon = GLib.idle_add(self._layout_now)

    def _layout_now(self) -> bool:
        self.layout_soon = 0
        width, height = self.win.get_width(), self.win.get_height()
        if width > 0 and height > 0:     # (hidden meanwhile: keep the layout)
            self._set_layout(layout.layout_for(width, height, self.layout or None), width)
        return False

    def _set_layout(self, name: str, width: int) -> None:
        how = layout.arrange(name, width, self.arranged)
        if name == self.layout and how == self.arranged:
            return
        focus = self.win.get_focus()     # (a moved section loses it: given back below if it survives)
        for w in (self.sec_recorder, self.sec_mixer, self.sec_recs, self.sec_words, self.sec_res, self.sec_lanes,
                  self.logo):
            parent = w.get_parent()
            if parent is not None:
                parent.remove(w)
        # the cassette: by the clock, or on its own above the recorder (bigger with three columns)
        self.logo.set_size_request(*(BIG_LOGO if how.logo == "big" else (-1, -1)))
        self.logo.set_halign(Gtk.Align.FILL if how.logo == "beside" else Gtk.Align.CENTER)
        top: tuple[Gtk.Widget, ...] = ()
        if how.logo == "beside":
            self.head.prepend(self.logo)
        else:
            top = (self.logo,)
        if name == layout.THREE:
            body: Gtk.Widget = self._columns((*top, self.sec_recorder, self.sec_res),
                                             (self.sec_lanes, self.sec_mixer), (self.sec_recs, self.sec_words))
        elif name == layout.TWO:
            body = self._columns((*top, self.sec_recorder, self.sec_mixer),
                                 (self.sec_recs, self.sec_words, self.sec_res), even=how.narrow)
        else:
            for page, sections in (("recorder", (*top, self.sec_recorder, self.sec_res)), ("mixer", (self.sec_mixer,)),
                                   ("recordings", (self.sec_recs,)), ("transcript", (self.sec_words,))):
                for w in sections:
                    self.pages[page].append(w)
            body = self.stack
        self._arrange_strips(how.strips)
        self.actions.set_orientation(Gtk.Orientation.VERTICAL if how.narrow else Gtk.Orientation.HORIZONTAL)
        self.viewport.set_child(body)
        self.switcher.set_visible(name == layout.ONE)
        # (the theme's hooks: .layout-one / -two / -three, and .narrow where a column is as narrow as a phone)
        if self.layout:
            self.win.remove_css_class(f"layout-{self.layout}")
        self.win.add_css_class(f"layout-{name}")
        if how.narrow:
            self.win.add_css_class("narrow")
        else:
            self.win.remove_css_class("narrow")
        self.layout, self.arranged = name, how
        if focus is not None:
            GLib.idle_add(self._refocus, focus)
        if hasattr(self, "player"):   # (not the first one, while the window is built)
            self._emit()

    def _refocus(self, widget: Gtk.Widget) -> bool:
        # (a no-op when the widget is hidden now, e.g. on another page or the switcher itself)
        if widget.get_root() is self.win and widget.get_mapped():
            widget.grab_focus()
        return False

    def _columns(self, *columns: tuple[Gtk.Widget, ...], even: bool = False) -> Gtk.Box:
        """even: two halves (narrow: there GTK's box, sharing the width out by what each column asks, can report
        a least height over its natural one, and warns)"""
        cols = Gtk.Box(spacing=12, vexpand=True, homogeneous=even)
        for i, sections in enumerate(columns):
            # the last column takes the width that is left; the others what they need
            col = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10, hexpand=i == len(columns) - 1)
            for w in sections:
                col.append(w)
            cols.append(col)
        return cols

    def _arrange_strips(self, per_row: int) -> None:
        """the mixer's strips in one row of four, or two rows of two (one column: a phone-wide tile)"""
        if self.strips_per_row == per_row:
            return
        self.strips_per_row = per_row
        for strip in self.strips.values():
            if strip.box.get_parent() is not None:
                self.strip_grid.remove(strip.box)
        for i, key in enumerate(STRIPS):
            self.strip_grid.attach(self.strips[key].box, i % per_row, i // per_row, 1, 1)

    def _build_recorder(self) -> Gtk.Box:
        self.lamp = Gtk.Box(valign=Gtk.Align.CENTER)
        self.lamp.add_css_class("lamp")
        self.time_label = Gtk.Label(label="0:00:00", xalign=0)
        self.time_label.add_css_class("time")
        self.state_label = Gtk.Label(xalign=0, ellipsize=Pango.EllipsizeMode.END)
        self.state_label.add_css_class("strong")
        self.file_label = Gtk.Label(xalign=0, hexpand=True, ellipsize=Pango.EllipsizeMode.MIDDLE)
        self.file_label.add_css_class("hint")
        words = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=1, valign=Gtk.Align.CENTER, hexpand=True)
        words.append(self.state_label)
        words.append(self.file_label)
        top = Gtk.Box(spacing=12)
        top.append(self.lamp)
        top.append(self.time_label)
        top.append(words)

        self.wave = Wave()
        well = Gtk.Frame(child=self.wave)
        well.add_css_class("well")
        well.add_css_class("dark")

        # one toggle: Record while idle, Stop while recording or paused; Pause is dimmed when idle
        self.record_btn = self._button("Record", self._toggle_recording, "take")
        self.pause_btn = self._button("Pause", self._pause)
        self.deaf_label = Gtk.Label(label=model.MIC_WARNING, xalign=0, ellipsize=Pango.EllipsizeMode.END, opacity=0.0)
        self.deaf_label.add_css_class("warn")
        self.mic_watch = model.MicWatch()
        self.name_entry = Gtk.Entry(placeholder_text="Name (optional)", hexpand=True, max_length=100)
        self.name_entry.connect("activate", lambda _e: self._record())
        buttons = Gtk.Box(spacing=10)
        for b in (self.record_btn, self.pause_btn):
            buttons.append(b)
        buttons.append(self.name_entry)

        self.format_dd = self._dropdown(self._on_format)
        self.stems_chk = self._check("One more file per channel", self._on_stems)
        fmt = Gtk.Box(spacing=10)
        fmt.append(Gtk.Label(label="Format", xalign=0))
        fmt.append(self.format_dd)
        fmt.append(self.stems_chk)

        self.folder_label = Gtk.Label(xalign=0, hexpand=True, ellipsize=Pango.EllipsizeMode.START)
        self.change_btn = self._button("Change...", self._change_folder, "small")
        self.open_btn = self._button("Open Folder", self._open_folder, "small")
        folder = Gtk.Box(spacing=10)
        folder.append(Gtk.Label(label="Saves to", xalign=0))
        folder.append(self.folder_label)
        folder.append(self.change_btn)
        folder.append(self.open_btn)

        # the spinning cassette left of the clock and the scrolling mix (a widget of its own: the layout may move it)
        self.logo = LogoView()
        side = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10, hexpand=True)
        side.append(top)
        side.append(well)
        self.head = Gtk.Box(spacing=12)
        self.head.append(self.logo)
        self.head.append(side)

        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        for w in (self.head, buttons, self.deaf_label, fmt, folder):
            box.append(w)
        return self._group("Recorder", box)

    def _build_mixer(self) -> Gtk.Box:
        self.strips: dict[str, Strip] = {}
        tops = Gtk.SizeGroup(mode=Gtk.SizeGroupMode.VERTICAL)
        # (_arrange_strips puts them in: a row of four, or two rows of two)
        self.strip_grid = Gtk.Grid(column_homogeneous=True, row_spacing=12, vexpand=True)

        # its own full-width row above the strips, where "Microphone: <label> ▾" fits in full
        self.mic_dd = self._dropdown(self._on_mic)
        self.mic_dd.add_css_class("micpick")
        self.mic_dd.set_hexpand(True)
        self.mic_closed: Gtk.Label | None = None
        self.mic_text = ""
        self._mic_closed_factory()
        self.mic_dd.set_tooltip_text("The microphone that is recorded")

        self.auto_chk = self._check("Automatic: every app that uses the microphone", self._on_auto)
        self.apps_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
        self.apps_none = Gtk.Label(label="No app plays sound right now.", xalign=0)
        self.apps_none.add_css_class("hint")
        pop_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6)
        pop_box.add_css_class("menu")
        head = Gtk.Label(label="What counts as the call", xalign=0)
        head.add_css_class("strong")
        pop_box.append(head)
        pop_box.append(self.auto_chk)
        pop_box.append(Gtk.Separator())
        pop_box.append(self.apps_box)
        pop_box.append(self.apps_none)
        self.apps_pop = Gtk.Popover(child=pop_box)
        self.apps_btn = Gtk.MenuButton(label="Apps", popover=self.apps_pop)
        self.apps_btn.add_css_class("pick")
        self.apps_btn.set_tooltip_text("Which apps are the call")

        other_top = Gtk.Label(label="Everything else")
        other_top.add_css_class("hint")
        self.limiter_chk = self._check("Limiter", self._on_limiter)
        self.limiter_chk.set_halign(Gtk.Align.CENTER)
        self.limiter_chk.set_tooltip_text("Keeps loud moments from distorting the file")

        mic_top = Gtk.Label(label="Your voice")
        mic_top.add_css_class("hint")
        for key, top in (("mic", mic_top), ("call", self.apps_btn), ("other", other_top),
                         ("master", self.limiter_chk)):
            strip = self._strip(key, top)
            tops.add_widget(top)
            self.strips[key] = strip
            if key == "master":
                strip.box.add_css_class("master")
        self._arrange_strips(4)
        col = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8, vexpand=True)
        col.append(self.mic_dd)
        col.append(self.strip_grid)
        return self._group("Mixer", col)

    def _strip(self, key: str, top: Gtk.Widget) -> Strip:
        title = Gtk.Label(label=model.TITLES[key])
        title.add_css_class("strong")
        meter = Meter(reduction=key == "master")
        adj = Gtk.Adjustment(value=model.db_to_fader(0.0), lower=0.0, upper=1.0, step_increment=0.01,
                             page_increment=0.05)
        fader = Gtk.Scale(orientation=Gtk.Orientation.VERTICAL, adjustment=adj, inverted=True, draw_value=False,
                          vexpand=True)
        fader.add_css_class("fader")
        for db, text in FADER_MARKS:
            fader.add_mark(model.db_to_fader(db), Gtk.PositionType.RIGHT, text)
        fader.connect("value-changed", lambda _s, k=key: None if self.updating else self._on_fader(k))
        mid = Gtk.Box(spacing=8, halign=Gtk.Align.CENTER, vexpand=True)
        mid.append(meter)
        mid.append(fader)
        readout = self._button("0.0 dB", lambda: self._reset_fader(key), "small")
        readout.add_css_class("readout")
        readout.set_halign(Gtk.Align.CENTER)
        readout.set_tooltip_text("Back to 0 dB")
        note = Gtk.Label(wrap=True, wrap_mode=Pango.WrapMode.WORD_CHAR, lines=2, ellipsize=Pango.EllipsizeMode.END,
                         justify=Gtk.Justification.CENTER, max_width_chars=16, width_chars=10, yalign=0.0)
        note.add_css_class("hint")
        note.add_css_class("note")        # two lines high whatever it says: the strips stay level
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=7)
        box.add_css_class("strip")
        top.set_halign(Gtk.Align.CENTER)
        top.set_valign(Gtk.Align.CENTER)
        box.append(title)
        box.append(top)
        box.append(mid)
        box.append(readout)
        strip = Strip(key, box, meter, fader, readout, note)
        mute = Gtk.ToggleButton(label="Mute", halign=Gtk.Align.CENTER)
        for name in ("ok", "small", "mute"):
            mute.add_css_class(name)
        if key != "master":
            mute.connect("toggled", lambda b, k=key: None if self.updating else self._on_mute(k, b.get_active()))
            strip.mute = mute
        else:
            # what goes into the file has no mute: the same button, unseen, keeps the strips level
            mute.set_opacity(0.0)
            mute.set_sensitive(False)
            mute.set_can_target(False)
            mute.set_focusable(False)
        box.append(mute)
        box.append(note)
        return strip

    def _build_recordings(self) -> Gtk.Box:
        self.list = Gtk.ListBox(selection_mode=Gtk.SelectionMode.SINGLE, activate_on_single_click=False)
        self.list.add_css_class("recs")
        empty = Gtk.Label(label="No recordings yet.")
        empty.add_css_class("empty")
        self.list.set_placeholder(empty)
        self.list.connect("row-selected", self._on_row_selected)
        self.list.connect("row-activated", lambda _l, r: None if r is self.live_row else self.player.toggle())
        self.recs_scroll = Gtk.ScrolledWindow(child=self.list, vexpand=True, hscrollbar_policy=Gtk.PolicyType.NEVER)
        self.recs_scroll.set_min_content_height(130)
        well = Gtk.Frame(child=self.recs_scroll, vexpand=True)
        well.add_css_class("well")

        self.tracks_dd = self._dropdown(self._on_track)
        self.tracks_row = Gtk.Box(spacing=10)
        self.tracks_row.append(Gtk.Label(label="Listen to", xalign=0))
        self.tracks_row.append(self.tracks_dd)
        self.tracks_row.set_visible(False)

        self.scrub = Scrub(self._on_seek)
        swell = Gtk.Frame(child=self.scrub)
        swell.add_css_class("well")
        swell.add_css_class("dark")

        self.play_btn = self._button("Play", lambda: self.player.toggle())
        self.pstop_btn = self._button("Stop", lambda: self.player.stop(), "small")
        self.pos_label = Gtk.Label(label="", xalign=1, hexpand=True)
        self.pos_label.add_css_class("mono")
        transport = Gtk.Box(spacing=10)
        transport.append(self.play_btn)
        transport.append(self.pstop_btn)
        transport.append(self.pos_label)

        self.rename_btn = self._button("Rename", self._rename_open, "small")
        self.delete_btn = self._button("Delete", self._delete, "small")
        self.copy_btn = self._button("Save a Copy", self._copy, "small")
        self.share_btn = self._button("Share\u2026", self._share_click, "small")
        self.share_btn.set_tooltip_text("A web page, a video or subtitles of the recording, to send")
        self.copy_dd = self._dropdown(lambda: None)
        self.copy_dd.set_hexpand(False)
        # (a narrow column stacks the two halves: _set_layout)
        edit = Gtk.Box(spacing=8, hexpand=True)
        edit.append(self.rename_btn)
        edit.append(self.delete_btn)
        save = Gtk.Box(spacing=8, halign=Gtk.Align.END)
        save.append(self.share_btn)
        save.append(self.copy_btn)
        save.append(Gtk.Label(label="as"))
        save.append(self.copy_dd)
        self.actions = Gtk.Box(spacing=8)
        self.actions.append(edit)
        self.actions.append(save)

        self.rename_entry = Gtk.Entry(width_chars=36, max_length=120)
        self.rename_entry.connect("activate", lambda _e: self._rename_apply())
        self.rename_why = Gtk.Label(xalign=0, visible=False)
        self.rename_why.add_css_class("hint")
        ok = self._button("Rename", self._rename_apply, "small")
        line = Gtk.Box(spacing=8)
        line.append(self.rename_entry)
        line.append(ok)
        pbox = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6)
        pbox.add_css_class("menu")
        pbox.append(line)
        pbox.append(self.rename_why)
        self.rename_pop = Gtk.Popover(child=pbox)
        self.rename_pop.set_parent(self.rename_btn)

        self._build_share()

        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8, vexpand=True)
        for w in (well, self.tracks_row, swell, transport, self.actions):
            box.append(w)
        return self._group("Recordings", box)

    def _build_share(self) -> None:
        """the two popovers of Share: what to make, and once made, what to do with it"""
        def menu(*widgets: Gtk.Widget) -> Gtk.Popover:
            pbox = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
            pbox.add_css_class("menu")
            for w in widgets:
                pbox.append(w)
            pop = Gtk.Popover(child=pbox)
            pop.set_parent(self.share_btn)
            return pop

        def item(label: str, cb: Callable[[], Any]) -> Gtk.Button:
            b = self._button(label, cb)
            b.get_child().set_xalign(0)
            return b
        note = Gtk.Label(label=model.SHARE_NOTE, xalign=0, wrap=True, max_width_chars=34)
        note.add_css_class("hint")
        def pick(kind: str) -> Callable[[], None]:
            return lambda: self._share(kind)
        self.share_items = [item(label, pick(kind)) for kind, label in model.SHARE_KINDS]
        self.share_pop = menu(note, *self.share_items)
        self.shared_page_btn = item("Open the page", self._shared_page)
        self.shared_items = [self.shared_page_btn, item("Open the folder", self._shared_folder),
                             item("Copy the path", self._shared_copy)]
        self.shared_pop = menu(*self.shared_items)

    def _build_transcript(self) -> Gtk.Box:
        self.words_state = Gtk.Label(label="", xalign=0, hexpand=True, ellipsize=Pango.EllipsizeMode.END)
        self.words_state.add_css_class("sub")
        self.transcribe_btn = self._button("Transcribe", self._transcribe, "small")
        self.wstop_btn = self._button("Stop", self._transcribe_stop, "small")
        self.wcopy_btn = self._button("Copy", self._transcript_copy, "small")
        self.wopen_btn = self._button("Open as Text", self._transcript_open, "small")
        top = Gtk.Box(spacing=8)
        for w in (self.words_state, self.transcribe_btn, self.wstop_btn, self.wcopy_btn, self.wopen_btn):
            top.append(w)

        self.speakers_box = Gtk.Box(spacing=6)
        self.speakers_row = Gtk.Box(spacing=8)
        lab = Gtk.Label(label="Speakers", xalign=0)
        lab.add_css_class("hint")
        self.speakers_row.append(lab)
        self.speakers_row.append(self.speakers_box)
        self.speakers_row.set_visible(False)

        self.lines = Gtk.ListBox(selection_mode=Gtk.SelectionMode.NONE, activate_on_single_click=True)
        self.lines.add_css_class("recs")
        self.lines_empty = Gtk.Label(label="")
        self.lines_empty.add_css_class("empty")
        self.lines.set_placeholder(self.lines_empty)
        self.lines.connect("row-activated", self._on_line)
        self.lines_scroll = Gtk.ScrolledWindow(child=self.lines, vexpand=True, hscrollbar_policy=Gtk.PolicyType.NEVER)
        self.lines_scroll.set_min_content_height(100)
        well = Gtk.Frame(child=self.lines_scroll, vexpand=True)
        well.add_css_class("well")

        self.auto_words_chk = self._check("Write down each new recording", self._on_auto_words)
        self.lang_dd = self._dropdown(self._on_language)
        self.lang_dd.set_hexpand(False)
        bottom = Gtk.Box(spacing=10)
        bottom.append(self.auto_words_chk)
        bottom.append(Gtk.Box(hexpand=True))
        bottom.append(Gtk.Label(label="Spoken in"))
        bottom.append(self.lang_dd)

        # renaming a speaker
        self.speaker_entry = Gtk.Entry(width_chars=28, max_length=80)
        self.speaker_entry.connect("activate", lambda _e: self._speaker_apply())
        self.remember_chk = Gtk.CheckButton(label="Remember this voice")
        self.remember_chk.set_tooltip_text("The next recordings call this voice by this name.\n"
                                           "What a voice sounds like is kept on this computer only "
                                           "(~/.local/share/tapebox/voices.json).")
        self.forget_btn = self._button("Forget this voice", self._speaker_forget, "small")
        ok = self._button("Rename", self._speaker_apply, "small")
        line = Gtk.Box(spacing=8)
        line.append(self.speaker_entry)
        line.append(ok)
        pbox = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6)
        pbox.add_css_class("menu")
        pbox.append(line)
        pbox.append(self.remember_chk)
        pbox.append(self.forget_btn)
        self.speaker_pop = Gtk.Popover(child=pbox)
        # (on the row, not on the box of buttons: that one is emptied each time a transcript is shown)
        self.speaker_pop.set_parent(self.speakers_row)

        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8, vexpand=True)
        for w in (top, self.speakers_row, well, bottom):
            box.append(w)
        # the live transcript keeps its newest line in view as the list grows. (These signals come while GTK lays
        # the list out, where a scroll would not move what is drawn: it waits for an idle moment; and when the
        # list shows again, moved to another column or page)
        self.follow_soon = 0
        adj = self.lines_scroll.get_vadjustment()
        for sig in ("changed", "notify::upper", "notify::page-size"):
            adj.connect(sig, lambda *_: self._follow_live())
        self.lines.connect("map", lambda _w: self._follow_live())
        # (always there, empty but while live: the title's bar keeps its full width in a theme that paints it)
        self.words_badge = Gtk.Label(label="", ellipsize=Pango.EllipsizeMode.END)
        self.back_live_btn = self._button("\u25cf Back to live", self._back_to_live, "small")
        self.back_live_btn.set_valign(Gtk.Align.CENTER)
        for side in ("top", "bottom"):   # (inside the group's edge, whatever the theme's title padding)
            getattr(self.back_live_btn, f"set_margin_{side}")(4)
        self.back_live_btn.set_margin_end(8)
        self.back_live_btn.set_visible(False)
        self.back_live_btn.set_tooltip_text("What is said in the recording being made, as it is written down")
        self._show_transcript(None)
        group = self._group("Transcript", box, self.words_badge)
        group.get_first_child().append(self.back_live_btn)   # (in the title's line, at its end)
        return group

    def _build_lanes(self) -> Gtk.Box:
        """three columns: the mix in big lanes, one per channel and the file's own (red: went into the file;
        blue: only heard), fed with the levels whatever the layout, so they have a past when they show"""
        grid = Gtk.Grid(column_spacing=12, row_spacing=8, vexpand=True)
        self.lanes: dict[str, Wave] = {}
        for i, key in enumerate(STRIPS):
            name = Gtk.Label(label=model.TITLES[key], xalign=1, yalign=0.5)
            name.add_css_class("strong")
            name.add_css_class("lane")
            wave = Wave(LANE_H)
            wave.set_vexpand(True)
            well = Gtk.Frame(child=wave, vexpand=True, hexpand=True)
            well.add_css_class("well")
            well.add_css_class("dark")
            grid.attach(name, 0, i, 1, 1)
            grid.attach(well, 1, i, 1, 1)
            self.lanes[key] = wave
        return self._group("Mix", grid)

    def _group(self, title: str, child: Gtk.Widget, badge: Gtk.Label | None = None) -> Gtk.Box:
        """badge: a label beside the title, in its style (the theme may colour .head.badge)"""
        head = Gtk.Label(label=title, xalign=0, hexpand=badge is None)
        head.add_css_class("head")
        child.add_css_class("inner")
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        box.add_css_class("group")
        if badge is None:
            box.append(head)
        else:
            badge.set_xalign(0)
            badge.set_hexpand(True)
            badge.add_css_class("head")
            badge.add_css_class("badge")
            line = Gtk.Box()
            line.append(head)
            line.append(badge)
            box.append(line)
        box.append(child)
        return box

    def _button(self, label: str, cb: Callable[[], Any], extra: str | None = None) -> Gtk.Button:
        b = Gtk.Button(label=label)
        b.add_css_class("ok")
        if extra:
            b.add_css_class(extra)
        b.connect("clicked", lambda _b: cb())
        return b

    def _check(self, label: str, cb: Callable[[], Any]) -> Gtk.CheckButton:
        c = Gtk.CheckButton()
        # (its words wrap: a narrow column is no reason to push the window wider)
        # (natural_wrap_mode NONE: it asks for one line, and wraps only where that is not there)
        c.set_child(Gtk.Label(label=label, wrap=True, wrap_mode=Pango.WrapMode.WORD_CHAR, xalign=0,
                              natural_wrap_mode=Gtk.NaturalWrapMode.NONE))
        c.connect("toggled", lambda _c: None if self.updating else cb())
        return c

    def _dropdown(self, cb: Callable[[], Any], chars: int = 0) -> Gtk.DropDown:
        """a list to pick from; chars: the closed list shows that many characters (long names are cut
        there, the open list shows them whole)"""
        dd = Gtk.DropDown.new_from_strings([""])
        dd.set_valign(Gtk.Align.CENTER)   # (its row may grow taller: a check's words wrapped)
        if chars:
            def make(cut: bool) -> Gtk.SignalListItemFactory:
                def setup(_f: Any, item: Any) -> None:
                    lab = Gtk.Label(xalign=0)
                    if cut:
                        lab.set_ellipsize(Pango.EllipsizeMode.END)
                        lab.set_width_chars(chars)
                        lab.set_max_width_chars(chars)
                    item.set_child(lab)

                def bind(_f: Any, item: Any) -> None:
                    item.get_child().set_label(item.get_item().get_string())
                f = Gtk.SignalListItemFactory()
                f.connect("setup", setup)
                f.connect("bind", bind)
                return f
            dd.set_factory(make(True))
            dd.set_list_factory(make(False))
        dd.connect("notify::selected", lambda _d, _p: None if self.updating else cb())
        return dd

    def _mic_closed_factory(self) -> None:
        """the closed microphone list reads "Microphone: <label> ▾", the label cut in the middle when it is long
        (the arrow is ours: the theme hides the list's own); the open list keeps the plain names"""
        def setup(_f: Any, item: Any) -> None:
            box = Gtk.Box(spacing=0)
            box.append(Gtk.Label(label="Microphone: "))
            lab = Gtk.Label(xalign=0, hexpand=True, ellipsize=Pango.EllipsizeMode.MIDDLE, max_width_chars=40)
            box.append(lab)
            box.append(Gtk.Label(label=" \u25be"))
            self.mic_closed = lab          # (one closed button: the latest label is the one on screen)
            item.set_child(box)

        def bind(_f: Any, item: Any) -> None:
            if self.mic_closed is not None:
                self.mic_closed.set_label(self.mic_text)
        f = Gtk.SignalListItemFactory()
        f.connect("setup", setup)
        f.connect("bind", bind)
        self.mic_dd.set_factory(f)
        # (without a list factory of its own the open list would use this one, and take over mic_closed)
        plain = Gtk.SignalListItemFactory()
        plain.connect("setup", lambda _f, item: item.set_child(Gtk.Label(xalign=0)))
        plain.connect("bind", lambda _f, item: item.get_child().set_label(item.get_item().get_string()))
        self.mic_dd.set_list_factory(plain)

    def _fill(self, dd: Gtk.DropDown, labels: list[str], selected: int) -> None:
        """(always under self.updating) the list's lines and the chosen one"""
        dd.set_model(Gtk.StringList.new(labels))
        if 0 <= selected < len(labels):
            dd.set_selected(selected)

    def present(self) -> None:
        self.win.present()

    # ---- the engine ---------------------------------------------------------------------
    def _on_link(self, up: bool, why: str) -> None:
        self.connected = up
        self.down_why = "" if up else (why or self.down_why)
        if not up:
            for strip in self.strips.values():
                strip.meter.reset()
            self.mic_watch.feed(False, 0.0, 0.0)     # no levels, no evidence: the warning goes
            self.deaf_label.set_opacity(0.0)
            if why:
                log(why)
        self._apply()

    def _on_message(self, kind: str, what: model.State | model.Levels) -> None:
        if isinstance(what, model.Levels):
            self._on_levels(what)
            return
        st = what
        if kind == "re":
            self.rec_seconds = st.seconds
            if not st.ok:
                self._say(model.tidy(st.msg, st.folder) or f"The engine refused: {st.what}")
            elif st.msg and st.what in ("start", "stop", "toggle"):
                self._say(model.tidy(st.msg, st.folder))
        elif st.msg:
            self._say(model.tidy(st.msg, st.folder))
        self.st = st
        self._apply()

    def _on_levels(self, lv: model.Levels) -> None:
        now = time.monotonic()
        st = self.st
        for key in model.CHANNELS:
            left, right = lv.inputs[key]
            gain = self.vol[key]
            off = gain <= model.VOL_MIN
            self.strips[key].meter.feed(model.DB_FLOOR if off else left + gain, model.DB_FLOOR if off else right + gain,
                                        now)
        master = self.strips["master"].meter
        master.feed(lv.out[0], lv.out[1], now)
        master.set_reduction(lv.reduction)
        fill = model.meter_fill(max(lv.out))
        recording = st.state == "recording"
        self.wave.push(fill, recording)
        for key in model.CHANNELS:
            gain = self.vol[key]
            on = gain > model.VOL_MIN and not st.channels[key].mute
            self.lanes[key].push(model.meter_fill(max(lv.inputs[key]) + gain) if on else 0.0, recording and on)
        self.lanes["master"].push(fill, recording)
        self.logo.set_level(fill)
        mic = lv.inputs["mic"]
        self.deaf_label.set_opacity(1.0 if self.mic_watch.feed(st.state == "recording", max(mic), now) else 0.0)
        if st.recording:
            whole = int(lv.seconds) != int(self.rec_seconds)
            self.rec_seconds = lv.seconds
            if whole:
                self.time_label.set_text(model.clock(lv.seconds))

    def _send_soon(self, key: str, value: str) -> None:
        self.to_send[key] = value
        if not self.send_timer:
            self._send_now()
            self.send_timer = GLib.timeout_add(SEND_EVERY_MS, self._send_tick)

    def _send_now(self) -> None:
        for key, value in self.to_send.items():
            self.link.send("set", key, value)
        self.to_send.clear()

    def _send_tick(self) -> bool:
        if self.to_send:
            self._send_now()
            return True
        self.send_timer = 0
        return False

    def _say(self, text: str, error: bool = False) -> None:
        self.said, self.said_at = text, time.monotonic()
        self.message.set_text(text or KEYS_HINT)
        self.message.set_tooltip_text(text or None)   # (all of it, when the bar cuts it)
        if error and text:
            self.message.add_css_class("warn")
        else:
            self.message.remove_css_class("warn")
        self._emit()

    # ---- what the user does: the recorder --------------------------------------------------
    def _record(self) -> None:
        if not self.connected or self.st.recording:
            return
        name = self.name_entry.get_text().strip()
        self.link.send("start", name) if name else self.link.send("start")

    def _pause(self) -> None:
        self.link.send("resume" if self.st.state == "paused" else "pause")

    def _toggle_recording(self) -> None:
        if not self.connected:
            return
        if self.st.recording:
            self.link.send("stop")
        else:
            self._record()

    def _on_format(self) -> None:
        i = self.format_dd.get_selected()
        if self.fmt_key and 0 <= i < len(self.fmt_key):
            self.touched["format"] = time.monotonic()
            self.link.send("set", "format", self.fmt_key[i])

    def _on_stems(self) -> None:
        self.touched["stems"] = time.monotonic()
        self.link.send("set", "stems", "on" if self.stems_chk.get_active() else "off")

    def _change_folder(self) -> None:
        if self.choosing:
            return
        dialog = Gtk.FileDialog(title="Where the recordings go", modal=True)
        start = self.st.folder
        while start and not os.path.isdir(start):
            start = os.path.dirname(start) if os.path.dirname(start) != start else ""
        if start:
            dialog.set_initial_folder(Gio.File.new_for_path(start))

        def chosen(d: Any, res: Any) -> None:
            self.choosing = False
            try:
                f = d.select_folder_finish(res)
            except GLib.Error:
                self._emit()
                return                   # closed without a choice
            path = f.get_path() if f is not None else None
            if path:
                self.link.send("set", "folder", path)
            self._emit()
        self.choosing = True
        dialog.select_folder(self.win, None, chosen)
        self._emit()

    def _open_folder(self) -> None:
        folder = self.st.folder
        if folder:
            try:
                os.makedirs(folder, exist_ok=True)
            except OSError as e:
                self._say(f"Cannot make {folder}: {e.strerror}")
                return
            spawn.spawn(["gio", "open", folder])

    # ---- what the user does: the mixer -----------------------------------------------------
    def _on_fader(self, key: str) -> None:
        strip = self.strips[key]
        db = model.snap_db(model.fader_to_db(strip.fader.get_value()))
        self.vol[key] = db
        self.touched[f"{key}.volume"] = time.monotonic()
        strip.readout.set_label(model.db_text(db))
        self._send_soon(f"{key}.volume", "off" if db <= model.VOL_MIN else f"{db:.1f}")

    def _reset_fader(self, key: str) -> None:
        self.strips[key].fader.set_value(model.db_to_fader(0.0))

    def _on_mute(self, key: str, on: bool) -> None:
        self.touched[f"{key}.mute"] = time.monotonic()
        self.strips[key].meter.set_muted(on)
        self.link.send("set", f"{key}.mute", "on" if on else "off")

    def _on_limiter(self) -> None:
        self.touched["limiter"] = time.monotonic()
        self.link.send("set", "limiter", "on" if self.limiter_chk.get_active() else "off")

    def _on_mic(self) -> None:
        i = self.mic_dd.get_selected()
        if self.mic_key and 0 <= i < len(self.mic_key):
            self.touched["mic.source"] = time.monotonic()
            self.link.send("set", "mic.source", self.mic_key[i][0])

    def _on_auto(self) -> None:
        self.touched["call.auto"] = time.monotonic()
        self.link.send("set", "call.auto", "on" if self.auto_chk.get_active() else "off")

    def _fill_apps(self) -> None:
        st = self.st
        key = (st.call_auto, *((a.id, a.label, a.channel, a.on_mic, a.pinned, a.streams > 0) for a in st.apps))
        if key == self.apps_key:
            return
        self.apps_key = key
        while (child := self.apps_box.get_first_child()) is not None:
            self.apps_box.remove(child)
        for a in st.apps:
            note = " (uses the microphone)" if a.on_mic else "" if a.streams > 0 else " (not playing)"
            chk = Gtk.CheckButton(label=a.label + note, active=a.pinned or a.channel == "call")
            automatic = st.call_auto and a.on_mic and not a.pinned
            if automatic:
                chk.set_sensitive(False)
                chk.set_tooltip_text("In the call because it uses the microphone")
            chk.connect("toggled", lambda c, app=a.id: self.link.send("pin" if c.get_active() else "unpin", app))
            self.apps_box.append(chk)
        self.apps_none.set_visible(not st.apps)

    # ---- showing ------------------------------------------------------------------------
    def _held(self, key: str) -> bool:
        """the user moved this control a moment ago: what the engine says about it waits"""
        return time.monotonic() - self.touched.get(key, -10.0) < HOLD

    def _apply(self) -> None:
        st, up = self.st, self.connected
        rec, paused = up and st.state == "recording", up and st.state == "paused"
        if not (up and st.recording):
            self.rec_seconds = 0.0
        self.updating = True
        try:
            for name, on in (("on", rec), ("paused", paused)):
                for w in (self.lamp, self.record_btn):   # (a theme may light Record while it records)
                    if on:
                        w.add_css_class(name)
                    else:
                        w.remove_css_class(name)
            self.logo.set_state("recording" if rec else "paused" if paused else "idle")
            self.resources.set_state(st, up)
            self.state_label.set_text(model.state_text(st, up) if up or not self.down_why
                                      else "The engine does not start")
            self.time_label.set_text(model.clock(self.rec_seconds if up and st.recording else 0.0))
            if up and st.recording:
                self.file_label.set_text(os.path.basename(st.file))
            elif not up and self.down_why:
                self.file_label.set_text(self.down_why)
            else:
                self.file_label.set_text(f"Last: {os.path.basename(st.last)}" if st.last else "")
            idle = up and not st.recording
            self.record_btn.set_label("Stop" if up and st.recording else "Record")
            self.record_btn.set_sensitive(up)
            self.name_entry.set_sensitive(idle)
            self.pause_btn.set_label("Resume" if paused else "Pause")
            self.pause_btn.set_sensitive(up and st.recording)

            if st.formats != self.fmt_key or not self._held("format"):
                if st.formats != self.fmt_key:
                    self.fmt_key = st.formats
                    self._fill(self.format_dd, [model.format_label(f) for f in st.formats],
                               st.formats.index(st.format) if st.format in st.formats else 0)
                elif st.format in st.formats and self.format_dd.get_selected() != st.formats.index(st.format):
                    self.format_dd.set_selected(st.formats.index(st.format))
            self.format_dd.set_sensitive(idle)
            if not self._held("stems"):
                self.stems_chk.set_active(st.stems)
            self.stems_chk.set_sensitive(idle)
            self.folder_label.set_text(model.short_path(st.folder, self.home))
            self.folder_label.set_tooltip_text(st.folder or None)
            self.change_btn.set_sensitive(idle)
            self.open_btn.set_sensitive(bool(st.folder))

            for key, strip in self.strips.items():
                db = st.master if key == "master" else st.channels[key].volume
                if not self._held(f"{key}.volume"):
                    self.vol[key] = db
                    want = model.db_to_fader(db)
                    if abs(strip.fader.get_value() - want) > 0.002:
                        strip.fader.set_value(want)
                    strip.readout.set_label(model.db_text(db))
                if strip.mute is not None and not self._held(f"{key}.mute"):
                    muted = st.channels[key].mute
                    strip.mute.set_active(muted)
                    strip.meter.set_muted(muted)
                note = model.strip_note(st, key) if up else ""
                strip.note.set_text(note)
                strip.note.set_tooltip_text(model.MIC_ASLEEP_TIP if note == model.MIC_ASLEEP else None)
                for w in (strip.fader, strip.readout, strip.mute):
                    if w is not None:
                        w.set_sensitive(up)

            choices = model.mic_choices(st)
            mkey = tuple(choices)
            values = [c[0] for c in choices]
            if mkey != self.mic_key:
                self.mic_key = mkey
                self._fill(self.mic_dd, [c[1] for c in choices],
                           values.index(st.mic_source) if st.mic_source in values else 0)
            elif not self._held("mic.source") and st.mic_source in values:
                if self.mic_dd.get_selected() != values.index(st.mic_source):
                    self.mic_dd.set_selected(values.index(st.mic_source))
            self.mic_dd.set_sensitive(up)
            self.mic_text = model.mic_label_text(st)
            if self.mic_closed is not None:
                self.mic_closed.set_label(self.mic_text)
            if not self._held("call.auto"):
                self.auto_chk.set_active(st.call_auto)
            self._fill_apps()
            self.apps_btn.set_sensitive(up)
            if not self._held("limiter"):
                self.limiter_chk.set_active(st.limiter)
            self.limiter_chk.set_sensitive(up)

            facts = []
            if up and st.rate:
                facts.append(f"{st.rate / 1000:g} kHz")
            if up and st.dropped:
                facts.append(f"{st.dropped} lost")
            free = model.free_text(st.folder) if st.folder else ""
            if free:
                facts.append(free)
            self.facts.set_text("  ·  ".join(facts))
            self.facts.set_visible(bool(facts))
        finally:
            self.updating = False

        if st.error and st.error != getattr(self, "_error_said", ""):
            self._say(model.tidy(st.error, st.folder))
        self._error_said = st.error
        now_recording = up and st.recording
        if self.was_recording and not now_recording and up and st.last:
            self.select_next = st.last     # the recording that just ended: show it
            self.name_entry.set_text("")
        # the list is read again when what it shows can have changed: another folder, a recording that began or
        # ended (or went on in a new file); the folder's own changes come through the monitor
        stale = (self.rec_key is None or st.folder != self.folder_shown or now_recording != self.was_recording
                 or st.file != self.file_shown)
        self.was_recording = now_recording
        self.file_shown = st.file
        if st.folder != self.folder_shown:
            self._watch_folder(st.folder)
        if stale:
            self._refresh_recordings()
        self._apply_transcribe()
        self._sync_live_row()           # (its clock, and the row itself when the engine came or went)
        self._emit()

    # ---- the recordings -------------------------------------------------------------------
    def _apply_transcribe(self) -> None:
        """(from _apply) the engine's two transcription settings"""
        st = self.st
        self.updating = True
        try:
            if not self._held("transcribe"):
                self.auto_words_chk.set_active(st.transcribe)
            codes = tuple(c for c, _n in model.LANGUAGES)
            if self.lang_key is None:
                self.lang_key = codes
                self._fill(self.lang_dd, [n for _c, n in model.LANGUAGES], 0)
            if not self._held("transcribe.language"):
                want = codes.index(st.language) if st.language in codes else 0
                if self.lang_dd.get_selected() != want:
                    self.lang_dd.set_selected(want)
        finally:
            self.updating = False
        self.auto_words_chk.set_sensitive(self.connected)
        self.lang_dd.set_sensitive(self.connected)

    def _watch_folder(self, folder: str) -> None:
        self.folder_shown = folder
        if self.monitor is not None:
            self.monitor.cancel()
            self.monitor = None
        if not folder:
            return
        try:
            self.monitor = Gio.File.new_for_path(folder).monitor_directory(Gio.FileMonitorFlags.WATCH_MOVES, None)
        except GLib.Error as e:
            log(f"cannot watch {folder}: {e.message}")
            return
        self.monitor.connect("changed", self._on_folder_event)

    def _on_folder_event(self, _mon: Any, file: Any, _other: Any, _event: Any) -> None:
        # the file being written changes all the time and is not in the list: not news
        if self.st.recording and file is not None and file.get_path() in model.writing_paths(self.st.file):
            return
        self._refresh_soon()

    def _refresh_soon(self) -> None:
        if not self.refresh_timer:
            self.refresh_timer = GLib.timeout_add(250, self._refresh_later)

    def _refresh_later(self) -> bool:
        self.refresh_timer = 0
        self._refresh_recordings()
        return False

    def _key_of(self, path: str) -> tuple[str, float, int] | None:
        try:
            info = os.stat(path)
        except OSError:
            return None
        return path, info.st_mtime, info.st_size

    def _row_text(self, rec: model.Recording) -> str:
        parts = []
        seconds = self.lengths.get((rec.path, rec.mtime, rec.size))
        if seconds is not None:
            parts.append(model.short_clock(seconds))
        parts.append(rec.ext.upper())
        parts.append(model.size_text(rec.size))
        if rec.tracks:
            parts.append(f"{len(rec.tracks)} channel files")
        if rec.transcript:
            parts.append("written down")
        return "  ·  ".join(parts)

    def _refresh_recordings(self) -> None:
        st = self.st
        skip = model.writing_paths(st.file) if st.recording else ()
        recs = model.recordings(st.folder, skip)[:MAX_ROWS] if st.folder else []
        key = [(r.path, r.mtime, r.size, r.tracks, r.transcript, r.transcript_mtime) for r in recs]
        if key != self.rec_key:
            self.rec_key = key
            self.updating = True
            try:
                for old in self.rows:           # (not remove_all: that takes the "No recordings yet." line too)
                    self.list.remove(old.row)
                self.rows = []
                for rec in recs:
                    self.rows.append(self._make_row(rec))
                    self.list.append(self.rows[-1].row)
            finally:
                self.updating = False
            self._ask_lengths()
            want = self.select_next if any(r.rec.path == self.select_next for r in self.rows) else self.selected
            if want == self.select_next:
                self.select_next = ""
            row = next((r for r in self.rows if r.rec.path == want), None)
            self.by_code = True
            try:
                if row is not None:
                    self.list.select_row(row.row)
                else:
                    self.list.unselect_all()
            finally:
                self.by_code = False
            self._show_selected(row.rec if row is not None else None)
        elif self.select_next and any(r.rec.path == self.select_next for r in self.rows):
            row = next(r for r in self.rows if r.rec.path == self.select_next)
            self.select_next = ""
            self.by_code = True
            try:
                self.list.select_row(row.row)   # (row-selected shows it)
            finally:
                self.by_code = False
        self._sync_live_row()

    def _live_shown(self) -> bool:
        """the box shows the recording being made (and not a recording picked in the list during it)"""
        return model.transcript_subject(self._engine_state(), self.st.file, self.selected, self.picked_during)[1]

    def _sync_live_row(self) -> None:
        """While a recording is made, the list's first row is that recording (it is not a file in the folder yet: the
        scan leaves it out). Selecting it shows what is said in it, live; picking another row shows that one. The row
        is the selected one whenever the live view is shown, so the list always says what the box shows."""
        making = self._engine_state() != "idle" and bool(self.st.file)
        if making and self.live_row is None:
            name = Gtk.Label(label=model.LIVE_ROW_TITLE, xalign=0)
            name.add_css_class("name")
            self.live_sub = Gtk.Label(label="", xalign=0)
            self.live_sub.add_css_class("sub")
            words = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=1, hexpand=True)
            words.append(name)
            words.append(self.live_sub)
            dot = Gtk.Label(label="\u25cf", valign=Gtk.Align.CENTER)
            dot.add_css_class("sub")
            line = Gtk.Box(spacing=10)
            line.append(dot)
            line.append(words)
            self.live_row = Gtk.ListBoxRow(child=line)
            self.live_row.set_tooltip_text("What is said in the recording being made, as it is written down")
            self.updating = True
            try:
                self.list.insert(self.live_row, 0)
            finally:
                self.updating = False
        elif not making and self.live_row is not None:
            self.updating = True
            try:
                self.list.remove(self.live_row)
            finally:
                self.updating = False
            self.live_row, self.live_sub = None, None
        if self.live_row is None:
            return
        if self.live_sub is not None:
            self.live_sub.set_text(model.live_row_sub(self.st.seconds))
        if self._live_shown() and self.list.get_selected_row() is not self.live_row:
            self.by_code = True
            try:
                self.list.select_row(self.live_row)    # (row-selected shows it: nothing of the files is selected)
            finally:
                self.by_code = False

    def _make_row(self, rec: model.Recording) -> Row:
        name = Gtk.Label(label=rec.name, xalign=0, ellipsize=Pango.EllipsizeMode.MIDDLE)
        name.add_css_class("name")
        sub = Gtk.Label(label=self._row_text(rec), xalign=0, ellipsize=Pango.EllipsizeMode.END)
        sub.add_css_class("sub")
        words = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=1, hexpand=True)
        words.append(name)
        words.append(sub)
        when = Gtk.Label(label=model.when_text(rec.mtime), xalign=1, valign=Gtk.Align.START)
        when.add_css_class("sub")
        line = Gtk.Box(spacing=10)
        line.append(words)
        line.append(when)
        row = Gtk.ListBoxRow(child=line)
        drag = Gtk.DragSource(actions=Gdk.DragAction.COPY)
        drag.connect("prepare", lambda _s, _x, _y, p=rec.path: file_provider([p]))
        row.add_controller(drag)
        return Row(rec, row, sub)

    def _ask_lengths(self) -> None:
        want = [(r.rec.path, r.rec.mtime, r.rec.size) for r in self.rows]
        todo = [k for k in want if k not in self.lengths and k not in self.asking][:64]
        if not todo:
            return
        self.asking.update(todo)

        def done(_code: int, out: str) -> None:
            self.asking.difference_update(todo)
            self.lengths.update(model.lengths_said(out, todo))
            for r in self.rows:
                r.sub.set_text(self._row_text(r.rec))
            if self.selected:
                cur = next((r.rec for r in self.rows if r.rec.path == self.selected), None)
                if cur is not None and self.listen == cur.path:
                    self.player.load(cur.path, max(0.0, self.lengths.get((cur.path, cur.mtime, cur.size), 0.0)))
            self._ask_lengths()         # the next batch, when there are more
        self._spawn(["info", *(k[0] for k in todo)], done)

    def _spawn(self, args: list[str], done: Callable[[int, str], None]) -> Any:
        try:
            proc = Gio.Subprocess.new([self.bin, *args],
                                      Gio.SubprocessFlags.STDOUT_PIPE | Gio.SubprocessFlags.STDERR_MERGE)
        except GLib.Error as e:
            done(127, f"cannot run {self.bin}: {e.message}")
            return None

        def finished(p: Any, res: Any) -> None:
            try:
                _ok, out, _err = p.communicate_utf8_finish(res)
            except GLib.Error as e:
                done(127, e.message)
                return
            done(p.get_exit_status() if p.get_if_exited() else 128, out or "")
        proc.communicate_utf8_async(None, None, finished)
        return proc

    def _on_row_selected(self, _list: Any, row: Any) -> None:
        if self.updating:
            return
        rec = next((r.rec for r in self.rows if r.row is row), None) if row is not None else None
        if row is not None and row is self.live_row:    # the recording being made: its live view
            if not self.by_code:
                self.picked_during = ""
        elif not self.by_code:   # the user's pick: during a recording it, not the live transcript, is shown
            self.picked_during = model.picked_during(self._engine_state(), self.st.file)
        self._show_selected(rec)

    def _current(self) -> model.Recording | None:
        return next((r.rec for r in self.rows if r.rec.path == self.selected), None)

    def _show_selected(self, rec: model.Recording | None) -> None:
        """the lower half follows the selected recording (None: nothing selected)"""
        changed = (rec.path if rec else "") != self.selected
        self.selected = rec.path if rec else ""
        paths = [rec.path, *rec.tracks] if rec else []
        tkey = tuple(paths)
        if tkey != self.tracks_key:
            self.tracks_key = tkey
            self.listen_paths = paths
            self.updating = True
            try:
                labels = ["The whole recording"] + [model.track_title(rec, t) for t in rec.tracks] if rec else [""]
                keep = paths.index(self.listen) if self.listen in paths and not changed else 0
                self._fill(self.tracks_dd, labels, keep)
            finally:
                self.updating = False
            self.tracks_row.set_visible(len(paths) > 1)
        if rec is None:
            self._listen_to("")
        elif changed or self.listen not in paths:
            self._listen_to(rec.path)
        else:
            self._show_peaks(self.listen)      # the file may have changed on disk
        for w in (self.play_btn, self.pstop_btn, self.rename_btn, self.delete_btn):
            w.set_sensitive(rec is not None)
        self._share_button()
        self._copy_choices()
        self._show_transcript(rec)
        self._on_player()

    def _on_track(self) -> None:
        i = self.tracks_dd.get_selected()
        if 0 <= i < len(self.listen_paths):
            self._listen_to(self.listen_paths[i])
            self._copy_choices()

    def _listen_to(self, path: str) -> None:
        self.listen = path
        if not path:
            self.player.load("")
            self.scrub.set_peaks(None, "")
            self.scrub.set_position(None)
            return
        key = self._key_of(path)
        self.player.load(path, max(0.0, self.lengths.get(key, 0.0)) if key else 0.0)
        self._show_peaks(path)

    def _show_peaks(self, path: str) -> None:
        key = self._key_of(path)
        if key is None:
            self.scrub.set_peaks(None, "This file is gone")
            return
        if key in self.peaks:
            self.scrub.set_peaks(self.peaks[key])
            return
        if self.peaks_for == path and self.peaks_proc is not None:
            return
        if self.peaks_proc is not None:
            self.peaks_proc.force_exit()        # the picture of a file nobody looks at any more
        self.peaks_for = path
        self.scrub.set_peaks(None, "Drawing...")

        def done(code: int, out: str) -> None:
            if self.peaks_for != path:
                return                          # an older question
            self.peaks_proc = None
            self.peaks_for = ""
            values: list[float] | None = None
            if code == 0:
                try:
                    d = json.loads(out.strip().splitlines()[-1])
                    values = [float(v) for v in d["peaks"]]
                    if key is not None and float(d.get("seconds", 0.0)) > 0:
                        self.lengths[key] = float(d["seconds"])
                except (ValueError, KeyError, IndexError, TypeError):
                    values = None
            if values is None:
                if self.listen == path:
                    # a file made in the last seconds may be one still being written (the folder can say so
                    # before the engine does): no alarm for it, the next look draws it
                    try:
                        age = time.time() - os.stat(path).st_mtime
                    except OSError:
                        age = -1.0
                    young = 0.0 <= age < 3.0
                    self.scrub.set_peaks(None, "Getting ready..." if young else "This file cannot be read")
                    if young:   # asked again once it is older: a broken file then says so

                        def again() -> bool:
                            if self.listen == path and self.peaks_for == "":
                                self._show_peaks(path)
                            return False
                        GLib.timeout_add(3500, again)
                return
            if key is not None:
                if len(self.peaks) >= 48:
                    self.peaks.pop(next(iter(self.peaks)))
                self.peaks[key] = values
            if self.listen == path:
                self.scrub.set_peaks(values)
                self._on_player()
        self.peaks_proc = self._spawn(["peaks", path, str(PEAK_BINS)], done)

    def _copy_choices(self) -> None:
        ext = os.path.splitext(self.listen)[1][1:].lower() if self.listen else ""
        key = tuple(f for f in COPY_FORMATS if f != ext)
        if key != self.copy_key:
            self.copy_key = key
            self.updating = True
            try:
                self._fill(self.copy_dd, [f.upper() for f in key], 0)
            finally:
                self.updating = False
        self.copy_btn.set_sensitive(bool(self.listen) and not self.copying)
        self.copy_dd.set_sensitive(bool(self.listen) and not self.copying)

    # ---- the transcript ---------------------------------------------------------------------
    def _engine_state(self) -> str:
        return self.st.state if self.connected else "idle"

    def _transcript_file(self, rec: model.Recording | None) -> tuple[str, bool, str]:
        """(the transcript file to show, live or not, the recording it is of): the selected recording's; while a
        recording is made and a transcriber follows it, its live transcript until the user picks a recording
        during it (model.transcript_subject); after it, the live one until the full pass has written its own"""
        subject, making = model.transcript_subject(self._engine_state(), self.st.file, rec.path if rec else "",
                                                   self.picked_during)
        final = rec.transcript if rec and rec.transcript and rec.path == subject else ""
        sc = self.scribe
        followed = bool(sc and sc.recording == subject and (sc.state in ("live", "working") or self.scribe_fail))
        path, live = model.transcript_source(subject, making, final, followed,
                                             model.live_json_for(subject) if subject else "")
        if not path and making and rec is not None and rec.path != subject:
            # nothing follows the recording being made: the selected one's own transcript, as before it began
            return rec.transcript or "", False, rec.path
        return path, live, subject

    def _show_transcript(self, rec: model.Recording | None, force: bool = False) -> None:
        """the lower right follows the selected recording's transcript, or the live one (read again when its file
        changed: a stat each time, the file only then)"""
        path, live, subject = self._transcript_file(rec)
        try:
            info = os.stat(path) if path else None
        except OSError:
            info = None
        key = (path, info.st_mtime_ns if info else 0, info.st_size if info else -1, live)
        sel = rec.path if rec else ""
        if not force and key == self.transcript_key and sel == getattr(self, "_words_for", None) \
                and subject == getattr(self, "_words_of", None):
            self._show_scribe()
            return
        new_view = live != self.tr_live or subject != getattr(self, "_words_of", None)
        self.transcript_key = key
        self._words_for, self._words_of = sel, subject
        self.tr_live = live
        # (a live file caught half written reads as nothing: it is read again at its next write)
        self.transcript = model.load_transcript(path) if info is not None else None
        t = self.transcript
        self.updating = True
        try:
            for row, _line in self.line_rows:
                self.lines.remove(row)
            self.line_rows = []
            child = self.speakers_box.get_first_child()
            while child is not None:
                nxt = child.get_next_sibling()
                self.speakers_box.remove(child)
                child = nxt
            if t is not None:
                # one row per line with its time, the name where the speaker changes (live and final alike;
                # live keeps the newest lines when there are too many)
                rows = model.transcript_rows(t)
                rows = rows[-MAX_LINES:] if live else rows[:MAX_LINES]
                if rows and not rows[0][1] and len(t.speakers) > 1:
                    rows[0] = (rows[0][0], t.name_of(rows[0][0].speaker))
                for line, name in rows:
                    head = f"[{model.short_clock(line.start)}]" + (f" {name}:" if name else "")
                    lab = Gtk.Label(xalign=0, wrap=True, wrap_mode=Pango.WrapMode.WORD_CHAR, selectable=False)
                    if not name and len(t.speakers) > 1:
                        lab.set_margin_start(CONTINUED_INDENT)   # the same voice goes on: no name again
                    lab.set_markup(f"<b>{GLib.markup_escape_text(head)}</b> {GLib.markup_escape_text(line.text)}")
                    lab.add_css_class("name")
                    if live:
                        lab.set_opacity(LIVE_DIM)   # what is said so far, dim (the full pass replaces it)
                    row = Gtk.ListBoxRow(child=lab)
                    row.set_tooltip_text(model.LIVE_WAIT if live else "Play from here")
                    self.lines.append(row)
                    self.line_rows.append((row, line))
                for sp in t.speakers:
                    b = Gtk.Button(label=f"{sp.name}  {model.short_clock(sp.seconds)}")
                    b.add_css_class("ok")
                    b.add_css_class("small")
                    b.set_tooltip_text(model.LIVE_WAIT if live else
                                       "Rename this speaker" + (" (a remembered voice)" if sp.known else ""))
                    b.connect("clicked", lambda btn, i=sp.id: self._speaker_open(i, btn))
                    self.speakers_box.append(b)
            # (live: the speakers are not the selected recording's, and cannot be renamed yet)
            self.speakers_row.set_visible(t is not None and len(t.speakers) > 0 and not live)
        finally:
            self.updating = False
        if live and new_view:
            self.lines_scroll.get_vadjustment().set_value(0.0)   # (then _follow_live takes it to the end)
        self._show_scribe()

    def _follow_live(self) -> None:
        """the live transcript: its newest line stays in view, as at the end of a log"""
        if self.tr_live and not self.follow_soon:
            self.follow_soon = GLib.idle_add(self._follow_now)

    def _follow_now(self) -> bool:
        self.follow_soon = 0
        adj = self.lines_scroll.get_vadjustment()
        end = adj.get_upper() - adj.get_page_size()
        if self.tr_live and adj.get_value() < end:
            adj.set_value(end)
        return False

    def _show_scribe(self) -> None:
        """the state line, the title's badge and the buttons, from the transcript and what the transcriber says"""
        rec = self._current()
        sc = self.scribe if self.scribe and self.scribe.state in ("working", "live") else None
        busy_here = bool(rec and sc and sc.recording == rec.path and sc.state == "working")
        waiting_here = bool(rec and rec.path in self.transcribing and not busy_here)
        t = self.transcript
        live = self.tr_live
        working = "finishing\u2026" if self.finishing else "Writing down..."
        self.words_state.set_tooltip_text(None)
        if live:
            name = os.path.splitext(os.path.basename(getattr(self, "_words_of", "")))[0]
            text = name if t is None or not t.lines else f"{name}: {model.transcript_summary(t)}"
            if sc and sc.state == "working" and sc.recording == getattr(self, "_words_of", ""):
                text = f"{working} {sc.percent}%"     # (the full pass after the live one)
        elif rec is None:
            text = "Select a recording to see what is said in it."
        elif busy_here:
            text = f"{working} {sc.percent if sc else 0}%"
        elif waiting_here:
            text = "Waiting for the transcription before it..." if sc else "Starting..."
        elif t is not None:
            text = model.transcript_summary(t)
            self.words_state.set_tooltip_text(f"Written down {t.made} with {t.model}" if t.made else None)
        elif rec.transcript:
            text = "This transcript cannot be read."
        else:
            text = "Not written down yet."
        if sc and not busy_here and not live and sc.state == "working" and rec is not None:
            other = os.path.splitext(os.path.basename(sc.recording))[0]
            text += f"  ({'finishing' if self.finishing else 'writing down'} {other}: {sc.percent}%)"
        self.words_state.set_text(text)
        if live:
            self.words_state.set_tooltip_text(model.LIVE_WAIT)
        self.words_badge.set_text(model.live_badge(self.live_behind) if live else "")
        self.back_live_btn.set_visible(not live and self._live_there())
        self.lines_empty.set_text(model.LIVE_EMPTY if live else "" if rec is None
                                  else "Nothing written down yet: Transcribe does it, on this computer."
                                  if t is None else "Nobody speaks in this recording.")
        self.transcribe_btn.set_label("Again" if t is not None and not live else "Transcribe")
        on_live_row = self.live_row is not None and self._live_shown()
        self.transcribe_btn.set_sensitive(on_live_row or (rec is not None and not busy_here and not waiting_here and not live))
        self.transcribe_btn.set_tooltip_text("Write this recording down when you stop it" if on_live_row else None)
        self.wstop_btn.set_visible(busy_here or waiting_here)
        for b in (self.wcopy_btn, self.wopen_btn):
            b.set_sensitive(t is not None and not live)
            b.set_tooltip_text(model.LIVE_WAIT if live else None)

    def _live_there(self) -> bool:
        """a recording is made and its live transcript is there (the user picked another one during it)"""
        file = self.st.file
        return (self._engine_state() != "idle" and bool(file) and self.picked_during == file
                and os.path.exists(model.live_json_for(file)))

    def _back_to_live(self) -> None:
        """live counts as selected again: the list's selection goes (a click on any row, the same one too, is a
        pick again)"""
        self.picked_during = ""
        self.by_code = True
        try:
            self.list.unselect_all()
        finally:
            self.by_code = False
        self._show_selected(None)
        self._sync_live_row()           # (the live row is the selected one)
        self._emit()

    def _live_wait(self) -> bool:
        """the transcript shown is still being written: nothing to copy, open, rename or play yet (said)"""
        if self.tr_live:
            self._say(model.LIVE_WAIT)
        return self.tr_live

    def _poll_scribe(self) -> None:
        """what the transcriber says (RUN_DIR/scribe.json), each half second; the live transcript with it (a stat,
        and a read only when the file changed)"""
        now = time.monotonic()
        if now - self.scribe_checked < 0.5:
            return
        self.scribe_checked = now
        sc = model.scribe_read()
        was = (self.live_behind, self.finishing, self.tr_live)
        at_work = sc is not None and sc.state in ("live", "working")
        failing = bool(sc and self.scribe_seen and sc.state == "failed" and model.scribe_alive(sc.pid))
        ended = ""
        if at_work and sc is not None:
            self.scribe_seen = True
            self.scribe_fail = ""      # (a failed live pass the full pass took over from: not an error)
            self.live_behind = model.live_behind(sc)
            self.finishing = sc.state == "working" and os.path.exists(model.live_json_for(sc.recording))
        elif failing and sc is not None:
            # the live pass failed and the same process goes on with the full pass: "failed" stands in the file
            # for a moment before "working" replaces it. Told only if the process leaves without doing better
            self.scribe_fail = sc.msg or "the transcriber stopped"
            self.live_behind, self.finishing = -1, False
        else:
            if self.scribe_seen and sc is None and self.scribe_fail:
                ended = self.scribe_fail
            self.scribe_seen = False
            self.scribe_fail = ""
            self.live_behind, self.finishing = -1, False
        key = (sc.pid, sc.state, sc.percent, sc.recording, sc.msg) if sc else None
        changed = key != self.scribe_key
        self.scribe_key = key
        self.scribe = sc
        if ended:
            self._say("Cannot write it down: " + ended, True)
            self._refresh_recordings()
        if changed and sc and sc.state in ("done", "failed", "stopped") and not failing:
            self.transcribing.discard(sc.recording)
            if sc.state == "failed" and sc.msg:
                self._say("Cannot write it down: " + sc.msg, True)
            self._refresh_recordings()
        # new lines; a live file that appeared (the transcriber writes its first one a while after the start);
        # the live view that is over
        if self.tr_live or self.finishing or was[1] or at_work or self.st.recording:
            self._show_transcript(self._current())
        if changed or was != (self.live_behind, self.finishing, self.tr_live):
            self._show_scribe()
            self._emit()

    def _confirm(self, message: str, detail: str, ok: str, on_yes: Callable[[], None]) -> None:
        """asks before something that replaces work; on_yes runs only when the user says so"""
        dialog = Gtk.AlertDialog(message=message, detail=detail, buttons=["Cancel", ok], cancel_button=0,
                                 default_button=0, modal=True)

        def answered(d: Any, res: Any) -> None:
            try:
                choice = d.choose_finish(res)
            except GLib.Error:
                return                          # dismissed
            if choice == 1:
                on_yes()
        dialog.choose(self.win, None, answered)

    def _transcribe_live(self) -> None:
        """Transcribe on the row of the recording being made: never another recording. It is not a file to read yet:
        the engine writes it down when it ends if "transcribe" is on then, so that is made sure of, and said"""
        sc = self.scribe
        follower = bool(sc and sc.recording == self.st.file and sc.state == "live")
        turn_on, text = model.live_transcribe_note(self.st.transcribe, follower)
        if turn_on:
            self.auto_words_chk.set_active(True)    # (as ticking it: the engine is told, _on_auto_words)
        self._say(text)

    def _transcribe(self) -> None:
        if self._live_shown():
            self._transcribe_live()
            return
        rec = self._current()
        if rec is None or rec.path in self.transcribing:
            return
        if rec.transcript:      # it has one: written down again replaces the text and the names given to the voices
            path = rec.path
            self._confirm(model.AGAIN_TITLE.format(name=rec.name), model.AGAIN_DETAIL, "Write it down again",
                          lambda: self._transcribe_run(path))
            return
        self._transcribe_run(rec.path)

    def _transcribe_run(self, path: str) -> None:
        rec = next((r.rec for r in self.rows if r.rec.path == path), None)
        if rec is None or path in self.transcribing:
            return
        self.transcribing.add(path)
        args = ["transcribe", path]
        if self.st.language and self.st.language != "auto":
            args += ["--language", self.st.language]
        self._say(f"Writing down {rec.name}...")

        def done(code: int, out: str) -> None:
            self.transcribing.discard(path)
            self.scribe_procs.pop(path, None)
            if code == 0:
                self._say(f"Written down: {os.path.basename(os.path.splitext(path)[0])}")
            elif code != 130:
                self._say("Cannot write it down: " + (model.scribe_said(out) or f"error {code}"), True)
            self.scribe_checked = 0.0
            self._refresh_recordings()
            self._show_scribe()
        proc = self._spawn(args, done)
        if proc is not None:
            self.scribe_procs[path] = proc
        self._show_scribe()

    def _transcribe_stop(self) -> None:
        """stops the transcription of the selected recording, never another one"""
        rec = self._current()
        if rec is None:
            return
        proc = self.scribe_procs.get(rec.path)
        sc = self.scribe
        if proc is not None:
            proc.send_signal(signal.SIGTERM)
        elif sc and sc.state == "working" and sc.recording == rec.path and sc.pid > 0:
            try:                                # started elsewhere (by the engine): the pid it wrote
                os.kill(sc.pid, signal.SIGTERM)
            except OSError:
                pass
        else:
            return
        self._say("Stopped writing down.")

    def _transcript_copy(self) -> None:
        rec = self._current()
        if self._live_wait() or rec is None or self.transcript is None:
            return
        try:
            with open(model.transcript_paths(rec)[1], encoding="utf-8") as f:
                text = f.read()
        except OSError as e:
            self._say(f"Cannot read the transcript: {e.strerror}")
            return
        self.win.get_clipboard().set(text)
        self._say("The transcript is on the clipboard.")

    def _transcript_open(self) -> None:
        rec = self._current()
        if not self._live_wait() and rec is not None and self.transcript is not None:
            spawn.spawn(["gio", "open", model.transcript_paths(rec)[1]])

    def _on_line(self, _list: Any, row: Any) -> None:
        if self._live_wait():
            return
        line = next((ln for r, ln in self.line_rows if r is row), None)
        rec = self._current()
        if line is None or rec is None:
            return
        if self.listen != rec.path:
            self._listen_to(rec.path)
            self.updating = True
            try:
                self.tracks_dd.set_selected(0)
            finally:
                self.updating = False
        key = self._key_of(rec.path)
        length = self.lengths.get(key, 0.0) if key else 0.0
        if length <= 0:
            length = self.player.where()[1]
        if length <= 0:
            return
        # a moment before the line: the first word whole
        self.player.seek(max(0.0, line.start - 0.3) / length)
        if self.player.state != "playing":
            self.player.play()
        self._on_player()

    def _on_auto_words(self) -> None:
        self.touched["transcribe"] = time.monotonic()
        self.link.send("set", "transcribe", "on" if self.auto_words_chk.get_active() else "off")

    def _on_language(self) -> None:
        i = self.lang_dd.get_selected()
        if 0 <= i < len(model.LANGUAGES):
            self.touched["transcribe.language"] = time.monotonic()
            self.link.send("set", "transcribe.language", model.LANGUAGES[i][0])

    def _speaker_open(self, speaker_id: str, button: Gtk.Widget | None = None) -> None:
        if self._live_wait():
            return
        t = self.transcript
        sp = next((s for s in t.speakers if s.id == speaker_id), None) if t else None
        if sp is None:
            return
        self.speaker_for = speaker_id
        self.speaker_rec = self.selected        # the recording whose speaker this is
        self.speaker_entry.set_text(sp.name)
        self.remember_chk.set_active(False)
        self.remember_chk.set_sensitive(sp.has_voice)
        self.forget_btn.set_visible(sp.known)
        if button is not None:                  # under the speaker's own button
            ok, r = button.compute_bounds(self.speakers_row)
            if ok:
                rect = Gdk.Rectangle()
                rect.x, rect.y = round(r.get_x()), round(r.get_y())
                rect.width, rect.height = round(r.get_width()), round(r.get_height())
                self.speaker_pop.set_pointing_to(rect)
        self.speaker_pop.popup()
        self.speaker_entry.grab_focus()

    def _speaker_apply(self) -> None:
        name = " ".join(self.speaker_entry.get_text().split())
        self.speaker_pop.popdown()
        if not self.speaker_for or not name:
            return
        rec = self._target(self.speaker_rec)
        if rec is None:
            return
        args = ["transcribe", "--name", rec.path, self.speaker_for, name]
        if self.remember_chk.get_active() and self.remember_chk.get_sensitive():
            args.append("--remember")

        def done(code: int, out: str) -> None:
            if code == 0:
                self._say(f"Renamed to {name}" + (", and the voice remembered" if "--remember" in args else ""))
            else:
                self._say("Cannot rename: " + (model.scribe_said(out) or f"error {code}"))
            self._refresh_recordings()
            self._show_transcript(self._current(), force=True)
        self._spawn(args, done)

    def _speaker_forget(self) -> None:
        t = self.transcript
        sp = next((s for s in t.speakers if s.id == self.speaker_for), None) if t else None
        self.speaker_pop.popdown()
        if sp is None:
            return

        def done(code: int, out: str) -> None:
            self._say(f"Forgot the voice of {sp.name}" if code == 0 else "Cannot forget: " + (model.scribe_said(out) or f"error {code}"))
        self._spawn(["transcribe", "--forget", sp.name], done)

    # ---- playing --------------------------------------------------------------------------
    def _on_player(self) -> None:
        self.play_btn.set_label("Pause" if self.player.state == "playing" else "Play")
        self._show_position()
        self._emit()

    def _show_position(self) -> None:
        if not self.listen:
            self.pos_label.set_text("")
            return
        pos, length = self.player.where()
        if length <= 0:
            key = self._key_of(self.listen)
            length = max(0.0, self.lengths.get(key, 0.0)) if key else 0.0
        self.pos_label.set_text(f"{model.short_clock(pos)} / {model.short_clock(length)}" if length > 0 else "")
        stopped_at_start = self.player.state == "stopped" and pos <= 0.0
        self.scrub.set_position(None if stopped_at_start or length <= 0 else pos / length)

    def _on_seek(self, fraction: float, final: bool) -> None:
        now = time.monotonic()
        if final or now - self.seek_sent > 0.08:
            self.seek_sent = now
            self.player.seek(fraction)

    def _tick(self) -> bool:
        self._poll_scribe()
        if self.player.state == "playing":
            self._show_position()
        if self.said and time.monotonic() - self.said_at > SAY_FOR:
            self._say("")
        return True

    # ---- rename, delete, copy -----------------------------------------------------------------
    def _rename_open(self) -> None:
        rec = self._current()
        if rec is None:
            return
        self.rename_for = rec.path        # the recording it was opened for, whatever is selected by the time of Apply
        self.rename_entry.set_text(rec.name)
        self.rename_why.set_visible(False)
        self.rename_pop.popup()
        self.rename_entry.grab_focus()

    def _target(self, path: str) -> model.Recording | None:
        """the recording an action was opened for; None (said, and the list refreshed) when it is gone"""
        rec = next((r.rec for r in self.rows if r.rec.path == path), None) if path else None
        if rec is None or not os.path.lexists(rec.path):
            self._say(model.GONE)
            self._refresh_recordings()
            return None
        return rec

    def _rename_apply(self) -> None:
        rec = self._target(self.rename_for)
        if rec is None:
            self.rename_pop.popdown()
            return
        moves, why = model.rename_plan(rec, self.rename_entry.get_text())
        if why:
            self.rename_why.set_text(why)
            self.rename_why.set_visible(True)
            return
        self.rename_pop.popdown()
        if not moves:
            return
        self.player.stop()
        done: list[tuple[str, str]] = []
        try:
            for src, dst in moves:
                move_noreplace(src, dst)
                done.append((src, dst))
        except OSError as e:
            for src, dst in reversed(done):     # all or nothing: put back what was moved
                try:
                    move_noreplace(dst, src)
                except OSError:
                    pass
            self._say(f"Cannot rename: {e.strerror or e}")
            self._refresh_recordings()
            return
        new_name = os.path.splitext(os.path.basename(moves[0][1]))[0]
        if self.selected == rec.path:      # (the user may have picked another recording meanwhile)
            self.selected = moves[0][1]
        self.listen = ""
        self._say(f"Renamed to {new_name}")
        self._refresh_recordings()

    def _delete(self) -> None:
        if not self.selected:
            return
        rec = self._target(self.selected)
        if rec is None:
            return
        self.player.stop()
        self.player.load("")
        index = next((i for i, r in enumerate(self.rows) if r.rec.path == rec.path), 0)
        failed = ""
        # its own transcript only, and last: when the recording cannot go to the trash, its transcript stays
        extra = [p for p in model.transcript_paths(rec) if os.path.lexists(p)] if rec.transcript else []
        for path in (*rec.tracks, rec.path, *extra):
            try:
                Gio.File.new_for_path(path).trash(None)
            except GLib.Error as e:
                failed = e.message
                break
        if failed:
            self._say(f"Cannot move {rec.name} to the trash: {failed}")
        else:
            self._say(f"Moved to the trash: {rec.name}")
            after = [r.rec.path for r in self.rows if r.rec.path != rec.path]
            self.selected = after[min(index, len(after) - 1)] if after else ""
        self._refresh_recordings()

    def _copy(self) -> None:
        if not self.listen or self.copying or not self.copy_key:
            return
        i = self.copy_dd.get_selected()
        if not 0 <= i < len(self.copy_key):
            return
        src, dst = self.listen, model.copy_target(self.listen, self.copy_key[i])
        self.copying = True
        self._copy_choices()
        self._say(f"Saving a copy as {os.path.basename(dst)}...")

        def done(code: int, out: str) -> None:
            self.copying = False
            self._copy_choices()
            if code == 0:
                self._say(f"Saved a copy: {os.path.basename(dst)}")
            else:
                lines = [ln.strip() for ln in out.splitlines() if ln.strip()]
                why = lines[-1] if lines else f"error {code}"
                self._say("Cannot save the copy: " + (why[len("tapebox: "):] if why.startswith("tapebox: ") else why))
            self._refresh_recordings()
        self._spawn(["convert", src, dst], done)

    # ---- share ------------------------------------------------------------------------------
    def _share_button(self) -> None:
        """Share... while a recording is selected; Stop sharing while the files are being made"""
        running = self.share_proc is not None
        self.share_btn.set_label("Stop sharing" if running else "Share\u2026")
        self.share_btn.set_sensitive(running or self._current() is not None)

    def _share_click(self) -> None:
        if self.share_proc is not None:
            # (TERM to our child only: it removes its half-made files and ends with 128 + the signal)
            self.share_stopping = True
            self.share_proc.send_signal(signal.SIGTERM)
            self._say("Stopping the share files...")
            return
        if self._current() is not None:
            self.shared_pop.popdown()
            self.share_pop.popup()

    def _share(self, kind: str) -> None:
        self.share_pop.popdown()
        if self.share_proc is not None:
            self._say("Already making share files.")
            return
        rec = self._target(self.selected)
        if rec is None:
            return
        self.share_stopping = False
        self.shared = model.Shared("", False)
        self._say(f"Making share files for {rec.name}...")

        def done(code: int, out: str) -> None:
            self.share_proc = None
            stopping, self.share_stopping = self.share_stopping, False
            self._share_button()
            if stopping:
                self._say("Stopped making share files.")
            else:
                self.shared = model.share_result(code, out)
                self._say(self.shared.text, self.shared.error)
                if self.shared.path:
                    self._offer_shared()
            self._refresh_recordings()
        self.share_proc = self._spawn(model.share_args(rec.path, kind), done)
        self._share_button()

    def _offer_shared(self, tries: int = 20) -> bool:
        """the next step under the button, unless another popover is open; one column: on the Recordings page
        (shown for it), once the button is laid out there"""
        if self._popover_open() and not self.shared_pop.get_visible():
            return False
        if self.layout == layout.ONE and self.stack.get_visible_child_name() != "recordings":
            self.stack.set_visible_child_name("recordings")
        if not self.share_btn.get_mapped():
            if tries > 0:
                GLib.timeout_add(50, self._offer_shared, tries - 1)
            return False
        self.shared_page_btn.set_visible(bool(self.shared.page))
        self.shared_pop.popup()
        self._emit()
        return False

    def _popover_open(self) -> bool:
        return any(p.get_visible() for p in (self.share_pop, self.shared_pop, self.rename_pop, self.speaker_pop,
                                             self.apps_pop))

    def _shared_page(self) -> None:
        self.shared_pop.popdown()
        if not self.shared.page or not os.path.exists(self.shared.page):
            self._say("The page is gone.", True)
            return
        spawn.spawn(["gio", "open", self.shared.page])

    def _shared_folder(self) -> None:
        self.shared_pop.popdown()
        folder = os.path.dirname(self.shared.path)
        if folder:
            spawn.spawn(["gio", "open", folder])

    def _shared_copy(self) -> None:
        self.shared_pop.popdown()
        if self.shared.path:
            self.win.get_clipboard().set(self.shared.path)
            self._say("Path sent to the clipboard.")

    # ---- test hooks ---------------------------------------------------------------------
    def _emit(self) -> None:
        if not self.test:
            return
        st = self.st
        cur = self._current()
        state = {
            "connected": self.connected, "state": st.state if self.connected else "", "format": st.format,
            "stems": st.stems, "limiter": st.limiter, "master": st.master, "folder": st.folder,
            "mic": {"volume": st.channels["mic"].volume, "mute": st.channels["mic"].mute, "source": st.mic_source,
                    "present": st.mic_present, "note": self.strips["mic"].note.get_text()},
            "call": {"volume": st.channels["call"].volume, "mute": st.channels["call"].mute, "auto": st.call_auto},
            "other": {"volume": st.channels["other"].volume, "mute": st.channels["other"].mute},
            "apps": [[a.id, a.label, a.channel, a.pinned] for a in st.apps],
            "recordings": [r.rec.name for r in self.rows], "selected": cur.name if cur else None,
            "tracks": len(cur.tracks) if cur else 0, "listen": os.path.basename(self.listen),
            "picture": bool(self.scrub.peaks), "player": self.player.state, "message": self.said,
            "dialog": self.choosing, "layout": self.layout,
            "transcribe": st.transcribe, "language": st.language,
            "words": self.words_state.get_text(),
            "transcript": [[ln.speaker, ln.text] for ln in self.transcript.lines] if self.transcript else None,
            "speakers": [[s.id, s.name, s.known] for s in self.transcript.speakers] if self.transcript else [],
            "live": self.tr_live, "badge": self.words_badge.get_text(), "back_to_live": self.back_live_btn.get_visible(), "error": self.message.has_css_class("warn"),
            "share": {"running": self.share_proc is not None, "label": self.share_btn.get_label(),
                      "page": self.shared.page, "path": self.shared.path, "offered": self.shared_pop.get_visible()},
        }
        line = json.dumps({"tapebox": state}, sort_keys=True)
        if line != self.last_json:
            self.last_json = line
            print(line, flush=True)

    def dump_rects(self) -> None:
        widgets: list[tuple[str, Any]] = [
            ("record", self.record_btn), ("pause", self.pause_btn), ("deaf", self.deaf_label),
            ("name", self.name_entry), ("format", self.format_dd), ("stems", self.stems_chk),
            ("change", self.change_btn), ("open", self.open_btn), ("wave", self.wave),
            ("mic_dd", self.mic_dd), ("apps", self.apps_btn), ("limiter", self.limiter_chk),
            ("list", self.list), ("tracks", self.tracks_dd), ("scrub", self.scrub), ("play", self.play_btn),
            ("pstop", self.pstop_btn), ("rename", self.rename_btn), ("delete", self.delete_btn),
            ("copy", self.copy_btn), ("copy_dd", self.copy_dd), ("share", self.share_btn), ("auto", self.auto_chk),
            ("rename_entry", self.rename_entry), ("transcribe", self.transcribe_btn), ("wstop", self.wstop_btn),
            ("wcopy", self.wcopy_btn), ("wopen", self.wopen_btn), ("auto_words", self.auto_words_chk),
            ("lang", self.lang_dd), ("lines", self.lines), ("speaker_entry", self.speaker_entry),
            ("remember", self.remember_chk), ("forget", self.forget_btn), ("logo", self.logo),
            ("resources", self.resources)]
        for key, strip in self.strips.items():
            widgets += [(f"fader_{key}", strip.fader), (f"readout_{key}", strip.readout),
                        (f"meter_{key}", strip.meter)]
            if strip.mute is not None:
                widgets.append((f"mute_{key}", strip.mute))
        widgets += [(f"rec{i}", r.row) for i, r in enumerate(self.rows)]
        widgets += [(f"line{i}", r) for i, (r, _ln) in enumerate(self.line_rows[:40])]
        child, i = self.speakers_box.get_first_child(), 0
        while child is not None:
            widgets.append((f"speaker{i}", child))
            child, i = child.get_next_sibling(), i + 1
        child, i = self.apps_box.get_first_child(), 0
        while child is not None:
            widgets.append((f"app{i}", child))
            child, i = child.get_next_sibling(), i + 1
        rects: dict[str, list[int]] = {}
        for name, w in widgets:
            if not w.get_mapped():
                continue
            ok, r = w.compute_bounds(self.win)
            if ok:
                rects[name] = [round(r.get_x()), round(r.get_y()), round(r.get_width()), round(r.get_height())]
        print(json.dumps({"rects": rects}), flush=True)

    # ---- keys, closing --------------------------------------------------------------------
    def _on_key(self, _ctl: Any, keyval: int, _code: int, state: Any) -> bool:
        ctrl = bool(state & Gdk.ModifierType.CONTROL_MASK)
        focus = self.win.get_focus()
        w, in_popover, typing = focus, False, isinstance(focus, (Gtk.Text, Gtk.Entry))
        while w is not None:
            if isinstance(w, Gtk.Popover):
                in_popover = True
                break
            w = w.get_parent()
        if ctrl and keyval in (Gdk.KEY_q, Gdk.KEY_Q):
            self.win.close()
            return True
        if keyval == Gdk.KEY_Escape:
            if in_popover:
                return False             # Escape closes the open list first
            self.win.close()
            return True
        if state & Gdk.ModifierType.ALT_MASK and self.layout == layout.ONE \
                and Gdk.KEY_1 <= keyval < Gdk.KEY_1 + len(layout.PAGES):
            self.stack.set_visible_child_name(layout.PAGES[keyval - Gdk.KEY_1][0])
            return True
        if ctrl and keyval in (Gdk.KEY_r, Gdk.KEY_R):
            self._toggle_recording()
            return True
        if typing or in_popover:
            return False
        if keyval == Gdk.KEY_F2 and self.selected:
            self._rename_open()
            return True
        if keyval in (Gdk.KEY_Delete, Gdk.KEY_KP_Delete) and self.selected and self.list.get_focus_child() is not None:
            self._delete()
            return True
        return False

    def _on_close(self, _win: Any) -> bool:
        self.player.close()
        self.link.close()
        if self.monitor is not None:
            self.monitor.cancel()
        if self.peaks_proc is not None:
            self.peaks_proc.force_exit()
        if self.share_proc is not None:
            self.share_proc.send_signal(signal.SIGTERM)   # (its half-made files go with it)
        return False


def file_provider(paths: list[str]) -> Gdk.ContentProvider:
    """files to drag out (or to copy): what a file manager or a chat takes as dropped files"""
    files = Gdk.FileList.new_from_list([Gio.File.new_for_path(p) for p in paths])
    return Gdk.ContentProvider.new_for_value(GObject.Value(Gdk.FileList, files))


def run(test: bool, theme_spec: str | None = None) -> int:
    GLib.set_application_name(TITLE)
    app = Gtk.Application(application_id=APP_ID, flags=Gio.ApplicationFlags.DEFAULT_FLAGS)
    holder: list[Tapebox] = []

    def activate(a: Gtk.Application) -> None:
        if holder:
            holder[0].present()
            return
        load_css(theme_spec)
        holder.append(Tapebox(a, test))

    app.connect("activate", activate)
    if theme_spec and app.register(None) and app.get_is_remote():
        # the running window keeps its look: say so, the second launch only raises it
        print("tapebox: a window is already open (it keeps its theme; close it to change the theme)", file=sys.stderr)

    def on_usr1(*_args: object) -> bool:
        if holder:
            holder[0].dump_rects()
        return True  # GLib.SOURCE_CONTINUE

    if test:
        GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, signal.SIGUSR1, on_usr1)
    for sig in (signal.SIGINT, signal.SIGTERM):
        GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, sig, lambda *_: (app.quit(), GLib.SOURCE_REMOVE)[1])
    code = app.run([])
    return code if isinstance(code, int) else 0
