"""The resource panel: what the engine, this window and the transcriber take (CPU, memory, the last minute
as a sparkline), how fast the recording grows on disk, how long the free space lasts, the stream (frames
dropped, the rate, the format). The numbers follow resources.py (the terminal UI's rules).

  ResourcePanel()   a Gtk.Grid; .set_state(state, connected) with each engine state (the engine's pid,
                    the file being written, the format ...)

It samples once a second while it is mapped (a timeout added on map, removed on unmap; a layout change unmaps and
maps it at once). The engine's pid is the
one its state gives; the transcriber's comes from RUN_DIR/scribe.json and counts only when /proc says that
process is tapebox-scribe. Colours: the sparklines take the theme's gradient (tb_grad0..4, tb_rec over 85 % of
their height), the labels the theme's CSS (.resources .name, .num, .dim, .bad).
"""
from __future__ import annotations

import os
import sys
import time
from typing import Any

import cairo
import gi

gi.require_version("Gtk", "4.0")
from gi.repository import GLib, Gtk, Pango  # noqa: E402

from . import model, resources  # noqa: E402
from .widgets import _palette  # noqa: E402

EVERY_MS = 1000
NUM_CHARS = 18  # a number beside a sparkline: CPU and memory, never cut
HOT = 0.85      # a sparkline is red above this share of its height (the terminal's cpu_colour)


class Spark(Gtk.DrawingArea):  # type: ignore[misc]  # gi is untyped: Gtk.DrawingArea is Any to mypy
    """the last minute of one number: an area under a line, the gradient up its height"""
    __gtype_name__ = "TapeboxSpark"

    def __init__(self) -> None:
        super().__init__(hexpand=True, valign=Gtk.Align.CENTER)
        self.add_css_class("spark")
        self.set_content_width(60)
        self.set_content_height(16)
        self.values: list[float] = []
        self.scale = 1.0
        self.set_draw_func(self._draw)

    def set_values(self, values: list[float], scale: float) -> None:
        self.values = values
        self.scale = scale if scale > 0 else 1.0
        self.queue_draw()

    def _draw(self, _area: Any, cr: cairo.Context[Any], w: int, h: int) -> None:
        pal = _palette(self)
        n = len(self.values)
        if w < 4 or h < 4:
            return
        base = h - 0.5
        cr.set_source_rgba(*pal.grad(0.3, 0.25))
        cr.rectangle(0, base - 0.5, w, 1)
        cr.fill()
        if n < 2:
            return
        step = w / (resources.HIST - 1)
        x0 = w - step * (n - 1)
        pts = [(x0 + i * step, base - min(1.0, max(0.0, v / self.scale)) * (h - 1.5)) for i, v in enumerate(self.values)]
        pat = cairo.LinearGradient(0, base, 0, 0.5)
        for at in (0.0, 0.5, HOT - 0.01):
            c = pal.grad(0.3 + 0.6 * at)
            pat.add_color_stop_rgba(at, c.red, c.green, c.blue, c.alpha)
        rec = pal["tb_rec"]
        pat.add_color_stop_rgba(HOT, rec.red, rec.green, rec.blue, rec.alpha)
        pat.add_color_stop_rgba(1.0, rec.red, rec.green, rec.blue, rec.alpha)
        cr.move_to(pts[0][0], base)
        for x, y in pts:
            cr.line_to(x, y)
        cr.line_to(pts[-1][0], base)
        cr.close_path()
        cr.push_group()
        cr.set_source(pat)
        cr.fill()
        cr.pop_group_to_source()
        cr.paint_with_alpha(0.28)
        cr.move_to(*pts[0])
        for x, y in pts[1:]:
            cr.line_to(x, y)
        cr.set_source(pat)
        cr.set_line_width(1.3)
        cr.set_line_join(cairo.LINE_JOIN_ROUND)
        cr.stroke()


class _Row:
    def __init__(self, grid: Gtk.Grid, y: int, name: str, spark: bool) -> None:
        self.name = Gtk.Label(label=name, xalign=0)
        self.name.add_css_class("name")
        self.spark = Spark() if spark else None
        self.num = Gtk.Label(xalign=1 if spark else 0, ellipsize=Pango.EllipsizeMode.END,
                             hexpand=not spark)
        if spark:   # "100.0 %  1023.9 MB" whole in a narrow window: the sparkline gives way first
            self.num.set_width_chars(NUM_CHARS)
        self.num.add_css_class("num")
        grid.attach(self.name, 0, y, 1, 1)
        if self.spark is not None:
            grid.attach(self.spark, 1, y, 1, 1)
            grid.attach(self.num, 2, y, 1, 1)
        else:
            grid.attach(self.num, 1, y, 2, 1)

    def show(self, text: str, dim: bool = False, bad: bool = False) -> None:
        self.num.set_text(text)
        self.num.set_tooltip_text(text if len(text) > 40 else None)
        for cls, on in (("dim", dim), ("bad", bad)):
            if on:
                self.num.add_css_class(cls)
            else:
                self.num.remove_css_class(cls)


class ResourcePanel(Gtk.Grid):  # type: ignore[misc]  # gi is untyped: Gtk.Grid is Any to mypy
    __gtype_name__ = "TapeboxResources"

    def __init__(self) -> None:
        super().__init__(column_spacing=10, row_spacing=3)
        self.add_css_class("resources")
        self.st = model.State()
        self.up = False
        self.procs = [resources.Proc(), resources.Proc(), resources.Proc()]
        self.disk = resources.Disk()
        self.free = -1
        self.clk_tck = os.sysconf("SC_CLK_TCK") if hasattr(os, "sysconf") else 100
        self.timer = 0
        self.sampled_at = -1e9
        self.rows = [_Row(self, 0, "Engine", True), _Row(self, 1, "Window", True), _Row(self, 2, "Transcriber", True)]
        self.disk_row = _Row(self, 3, "Disk", False)
        self.rate_row = _Row(self, 4, "Write rate", True)
        self.stream_row = _Row(self, 5, "Stream", False)
        self.connect("map", self._on_map)
        self.connect("unmap", self._on_unmap)
        self._show()

    def set_state(self, st: model.State, up: bool) -> None:
        self.st, self.up = st, up

    # ---- once a second while seen
    def _on_map(self, _w: Any) -> None:
        if not self.timer:
            # (a layout change maps it again at once: no second look within the second, the CPU share needs time)
            if time.monotonic() - self.sampled_at >= EVERY_MS / 1000:
                self._sample()
            self.timer = GLib.timeout_add(EVERY_MS, self._sample)

    def _on_unmap(self, _w: Any) -> None:
        if self.timer:
            GLib.source_remove(self.timer)
            self.timer = 0

    def _sample(self) -> bool:
        """(the timeout's callback: it must never raise, or GLib drops the source and the panel stops for good)"""
        self.sampled_at = time.monotonic()
        try:
            self._look()
        except Exception as e:   # (say it, and keep sampling)
            print(f"tapebox-window: the resource panel: {e!r}", file=sys.stderr, flush=True)
        return True

    def _look(self) -> None:
        now = time.monotonic()
        st, up = self.st, self.up
        pids = (st.pid if up else 0, os.getpid(), resources.scribe_pid(model.scribe_status()))
        for p, pid in zip(self.procs, pids, strict=True):
            ok, ticks, rss = resources.read_proc(pid)
            resources.proc_feed(p, pid, ok, ticks, rss, now, self.clk_tck)
        size = -1
        if up and st.recording and st.file:
            try:
                size = os.stat(st.file).st_size
            except (OSError, ValueError):   # (gone, or a NUL in the name)
                size = -1
        resources.disk_feed(self.disk, size >= 0, st.state == "paused", max(0, size), now)
        self.free = model.free_bytes(st.folder) if st.folder else -1
        self._show()

    def _show(self) -> None:
        st = self.st
        for row, p, none in zip(self.rows, self.procs, ("not running", "?", "idle"), strict=True):
            if p.pid <= 0 or not p.alive:
                row.show(none, dim=True)
                if row.spark is not None:
                    row.spark.set_values([], 100.0)
                continue
            rss = model.size_text(p.rss) if p.rss >= 0 else "?"
            row.show(f"{p.cpu:5.1f} %  {rss:>9}")
            if row.spark is not None:   # a core is the full height; more than one stretches it
                row.spark.set_values(list(p.hist), max(100.0, max(p.hist, default=0.0)))
        state = st.state if self.up else "idle"
        text, live = resources.disk_text(self.disk, state, self.free, st.format, st.rate, st.stems, model.size_text)
        self.disk_row.show(text, dim=not live)
        d = self.disk
        if d.writing and d.hist:
            self.rate_row.show(f"{model.size_text(int(d.hist[-1]))}/s")
        else:
            self.rate_row.show("--", dim=True)
        if self.rate_row.spark is not None:
            # never scaled to the quietest minute: the full height is at least the format's usual rate
            floor = resources.typical_bps(st.format, st.rate, st.stems)
            self.rate_row.spark.set_values(list(d.hist) if d.writing else [], max(floor, max(d.hist, default=0.0)))
        if self.up:
            self.stream_row.show(f"dropped {st.dropped} · {resources.stream_text(st.rate, st.format, st.stems)}",
                                 dim=st.dropped == 0, bad=st.dropped > 0)
        else:
            self.stream_row.show("--", dim=True)
