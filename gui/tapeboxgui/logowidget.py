"""The spinning cassette in the window (logo.py makes the shapes, this paints them with Cairo).

  LogoView()   a widget (CSS class "logo": a theme sizes it with min-width / min-height);
               .set_state("idle" | "recording" | "paused"), .set_level(0..1) (the mix's loudness)

It paints into an image of its own, kept while its size stays, and hands that to GTK as a texture: a
Gtk.DrawingArea would record the drawing and have it played back again, at about twice the cost a frame.

It moves while it is mapped, focused or not: a tick callback, added on map and removed on unmap (hidden,
nothing runs; minimised, the window stays mapped on Wayland but the compositor stops its frame clock, so no
frames either). The callback asks for a frame FPS times a second at most; while the engine's levels come in (25 a
second, set_level) it leaves the frames to them: the cassette is drawn in the frames the meters redraw anyway,
not in as many more. Its colours are the theme's named colours: the cassette's own (tb_logo0..4, tb_logo_window, tb_logo_light) when the theme has them, else the gradient
(theme.LOGO), for the wordmark too; tb_rec while recording.
"""
from __future__ import annotations

import sys
from typing import Any

import cairo
import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
gi.require_version("Graphene", "1.0")
from gi.repository import Gdk, GLib, Graphene, Gtk  # noqa: E402

from . import logo, theme  # noqa: E402
from .widgets import _palette, _tup  # noqa: E402

FPS = 30         # frames a second on its own clock, at most
LED = 0.2        # seconds: levels this recent draw the frames instead of the clock
SHEEN = 0.16     # the light across a face, at its top edge (alpha of tb_logo_light)
SHADE = 0.10     # and the dark at its bottom (alpha of tb_logo0)


# cairo's ARGB32 is premultiplied, in the machine's byte order
FORMAT = (Gdk.MemoryFormat.B8G8R8A8_PREMULTIPLIED if sys.byteorder == "little"
          else Gdk.MemoryFormat.A8R8G8B8_PREMULTIPLIED)


class LogoView(Gtk.Widget):  # type: ignore[misc]  # gi is untyped: Gtk.Widget is Any to mypy
    __gtype_name__ = "TapeboxLogo"

    MIN_W, MIN_H = 72, 60   # (a theme's .logo min-width / min-height make it bigger)

    def __init__(self) -> None:
        super().__init__()
        self.add_css_class("logo")
        self.set_focusable(False)
        self.surface: cairo.ImageSurface | None = None
        self.logo = logo.Logo()
        self.state = "idle"
        self.level = 0.0
        self.tick_id = 0
        self.drawn_at = 0.0
        self.fed_at = -1.0
        self.colours: logo.Colours | None = None
        self.connect("map", self._on_map)
        self.connect("unmap", self._on_unmap)

    # ---- inputs
    def set_state(self, state: str) -> None:
        if state != self.state:
            self.state = state
            self.queue_draw()

    def set_level(self, level: float) -> None:
        """the mix's loudness, with each level message: it also asks for the next frame"""
        self.level = level
        self.fed_at = GLib.get_monotonic_time() / 1e6
        if self.tick_id:   # (mapped)
            self.queue_draw()

    # ---- the clock: only while mapped
    def _on_map(self, _w: Any) -> None:
        if not self.tick_id:
            self.tick_id = self.add_tick_callback(self._on_tick)

    def _on_unmap(self, _w: Any) -> None:
        if self.tick_id:
            self.remove_tick_callback(self.tick_id)
            self.tick_id = 0

    def _on_tick(self, _w: Any, clock: Any) -> bool:
        now = clock.get_frame_time() / 1e6   # (the same clock as GLib's monotonic time)
        if now - self.fed_at >= LED and now - self.drawn_at >= 1.0 / FPS - 0.004:
            self.drawn_at = now
            self.queue_draw()
        return bool(GLib.SOURCE_CONTINUE)

    # ---- drawing
    def _colours(self) -> logo.Colours:
        if self.colours is None:
            pal = _palette(self)
            have = {name: _tup(rgba) for name, rgba in pal.colours.items()}
            self.colours = logo.Colours(
                stops=tuple(theme.logo_colour(f"tb_logo{i}", have) for i in range(5)),
                rec=_tup(pal["tb_rec"]),
                window=theme.logo_colour("tb_logo_window", have),
                light=theme.logo_colour("tb_logo_light", have))
        return self.colours

    def do_measure(self, orientation: Gtk.Orientation, _for_size: int) -> tuple[int, int, int, int]:
        size = self.MIN_W if orientation == Gtk.Orientation.HORIZONTAL else self.MIN_H
        return size, size, -1, -1

    def do_snapshot(self, snap: Gtk.Snapshot) -> None:
        w, h, scale = self.get_width(), self.get_height(), max(1, self.get_scale_factor())
        if w < 1 or h < 1:
            return
        pw, ph = w * scale, h * scale
        surf = self.surface
        if surf is None or surf.get_width() != pw or surf.get_height() != ph:
            surf = self.surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, pw, ph)
        cr = cairo.Context(surf)
        cr.set_operator(cairo.OPERATOR_CLEAR)
        cr.paint()
        cr.set_operator(cairo.OPERATOR_OVER)
        cr.scale(scale, scale)
        self._draw(cr, w, h)
        surf.flush()
        tex = Gdk.MemoryTexture.new(pw, ph, FORMAT, GLib.Bytes.new(surf.get_data()), surf.get_stride())
        snap.append_texture(tex, Graphene.Rect().init(0, 0, w, h))

    def _draw(self, cr: cairo.Context[Any], w: int, h: int) -> None:
        clock = self.get_frame_clock()
        now = clock.get_frame_time() / 1e6 if clock is not None else GLib.get_monotonic_time() / 1e6
        col = self._colours()
        frame = self.logo.frame(w, h, now, self.state, self.level, col)
        g = frame.glow
        if g is not None and g.rx > 0 and g.ry > 0:
            cr.save()
            cr.translate(g.x, g.y)
            cr.scale(g.rx, g.ry)
            pat = cairo.RadialGradient(0, 0, 0, 0, 0, 1)
            pat.add_color_stop_rgba(0, *g.rgba)
            pat.add_color_stop_rgba(1, g.rgba[0], g.rgba[1], g.rgba[2], 0.0)
            cr.set_source(pat)
            cr.arc(0, 0, 1, 0, 6.2832)
            cr.fill()
            cr.restore()
        face: logo.Shape | None = None
        for s in frame.shapes:
            clipped = s.clip and face is not None
            if clipped and face is not None:
                cr.save()
                _path(cr, face.rings)
                cr.set_fill_rule(cairo.FILL_RULE_EVEN_ODD)
                cr.clip()
            _path(cr, s.rings)
            cr.set_fill_rule(cairo.FILL_RULE_EVEN_ODD if s.even_odd else cairo.FILL_RULE_WINDING)
            cr.set_source_rgba(*s.rgba)
            if s.face:
                face = s
                cr.fill_preserve()
                self._sheen(cr, s, col)
                if s.line is not None and s.line_width > 0:
                    cr.set_source_rgba(*s.line)
                    cr.set_line_width(s.line_width)
                    cr.set_line_join(cairo.LINE_JOIN_ROUND)
                    cr.stroke()
                cr.new_path()
            else:
                cr.fill()
            if clipped:
                cr.restore()

    def _sheen(self, cr: cairo.Context[Any], s: logo.Shape, col: logo.Colours) -> None:
        """a soft light from above across a face (its path is the current one, kept)"""
        ys = [p[1] for p in s.rings[0]]
        top, bottom = min(ys), max(ys)
        if bottom - top < 1:
            return
        pat = cairo.LinearGradient(0, top, 0, bottom)
        lr, lg, lb, la = col.light
        dr, dg, db, da = col.stops[0]
        pat.add_color_stop_rgba(0.0, lr, lg, lb, la * SHEEN)
        pat.add_color_stop_rgba(0.45, lr, lg, lb, 0.0)
        pat.add_color_stop_rgba(1.0, dr, dg, db, da * SHADE)
        cr.set_source(pat)
        cr.fill_preserve()


def _path(cr: cairo.Context[Any], rings: tuple[logo.Ring, ...]) -> None:
    for ring in rings:
        if not ring:
            continue
        cr.move_to(*ring[0])
        for p in ring[1:]:
            cr.line_to(*p)
        cr.close_path()
