"""Tapebox's drawn widgets.

  Meter(reduction=False)   a stereo LED column with a decibel scale: .feed(left, right, now) in dBFS,
                           .set_muted(bool) (grey: the sound is there but does not go in),
                           .set_reduction(db) (the limiter's bar, the Recording strip only), .reset()
  Wave(height=(64, 64))    the mix as it scrolls by: .push(fill, recorded) 25 times a second
                           (red: went into the file; blue: only heard), .clear(); height: its least and
                           natural height (a lane of the big mix is taller and grows)
  Scrub(on_seek)           a recording's picture with the play position: .set_peaks(list | None, text),
                           .set_position(fraction | None); a click or a drag calls on_seek(fraction, final)

All three draw what they were given, nothing else: no made-up movement. Their colours are the theme's
named colours (theme.py: tb_rec, tb_heard, tb_grad0..4, ...), read from the style context once: LED zones and
plain bars when the theme defines the LED colours, the gradient otherwise.
"""
from __future__ import annotations

import math
from typing import Callable

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
gi.require_version("Graphene", "1.0")
gi.require_version("Pango", "1.0")
from gi.repository import Gdk, Graphene, Gtk, Pango  # noqa: E402

from . import model, theme  # noqa: E402


def _rect(x: float, y: float, w: float, h: float) -> Graphene.Rect:
    return Graphene.Rect().init(x, y, w, h)


def _gdk(c: theme.RGBA) -> Gdk.RGBA:
    out = Gdk.RGBA()
    out.red, out.green, out.blue, out.alpha = c
    return out


def _tup(c: Gdk.RGBA) -> theme.RGBA:
    return (c.red, c.green, c.blue, c.alpha)


OFF_ALPHA = 0.14   # gradient look: an unlit LED is its lit colour, this much


class Palette:
    """the theme's named colours (theme.REQUIRED, theme.FLAT) as the widget's style context sees them;
    flat: the theme defines the LED colours (LED zones, plain bars) instead of the gradient look"""

    def __init__(self, widget: Gtk.Widget) -> None:
        ctx = widget.get_style_context()
        self.colours: dict[str, Gdk.RGBA] = {}
        for name in theme.REQUIRED + theme.FLAT + theme.LOGO:
            found, rgba = ctx.lookup_color(name)
            if found:
                self.colours[name] = rgba
        self.flat = all(n in self.colours for n in theme.FLAT)
        self.stops = [_tup(self[f"tb_grad{i}"]) for i in range(5)]
        self.cache: dict[tuple[str, float, float], Gdk.RGBA] = {}

    def __getitem__(self, name: str) -> Gdk.RGBA:
        c = self.colours.get(name)
        if c is None:   # theme.load() lets no theme without these through: only a damaged built-in one,
            c = Gdk.RGBA()   # and then nothing is drawn (transparent)
        return c

    def grad(self, t: float, alpha: float = 1.0) -> Gdk.RGBA:
        """the gradient at t (0..1), its alpha scaled (t rounded to 1/64: the colours are kept)"""
        t = round(min(1.0, max(0.0, t)) * 64) / 64
        key = ("", t, alpha)
        c = self.cache.get(key)
        if c is None:
            r, g, b, a = theme.grad(self.stops, t)
            c = self.cache[key] = _gdk((r, g, b, a * alpha))
        return c

    def mix(self, a: str, b: str, t: float, alpha: float = 1.0) -> Gdk.RGBA:
        """named colour a → b at t, its alpha scaled"""
        key = (f"{a}|{b}", t, alpha)
        c = self.cache.get(key)
        if c is None:
            r, g, bl, al = theme.mix(_tup(self[a]), _tup(self[b]), t)
            c = self.cache[key] = _gdk((r, g, bl, al * alpha))
        return c


def _palette(widget: Gtk.Widget) -> Palette:
    """the widget's palette, read once (the theme does not change while the window runs)"""
    pal: Palette | None = getattr(widget, "_palette", None)
    if pal is None:
        pal = Palette(widget)
        widget._palette = pal
    return pal


def _sunken(snap: Gtk.Snapshot, pal: Palette, x: float, y: float, w: float, h: float) -> None:
    """a dark well with an edge: tb_well_shadow top and left, tb_well_light bottom and right"""
    dark, light = pal["tb_well_shadow"], pal["tb_well_light"]
    snap.append_color(dark, _rect(x, y, w - 1, 1))
    snap.append_color(dark, _rect(x, y + 1, 1, h - 2))
    snap.append_color(light, _rect(x, y + h - 1, w, 1))
    snap.append_color(light, _rect(x + w - 1, y, 1, h - 1))
    snap.append_color(pal["tb_well"], _rect(x + 1, y + 1, w - 2, h - 2))


class Meter(Gtk.Widget):  # type: ignore[misc]  # gi is untyped: Gtk.Widget is Any to mypy
    __gtype_name__ = "TapeboxMeter"

    TICKS = (0, -6, -12, -24, -36, -48)
    LABELS = 22      # the scale's width, pixels
    BAR = 8
    PITCH = 4        # one LED: 3 pixels and 1 of gap
    CLIP_HOLD = 1.5  # seconds the top LED stays lit after a peak at full scale
    REDUCTION_SPAN = 24.0   # decibels the limiter's bar covers

    def __init__(self, reduction: bool = False) -> None:
        super().__init__()
        self.bars = (model.Ballistics(), model.Ballistics())
        self.clip_until = [0.0, 0.0]
        self.now = 0.0
        self.muted = False
        self.with_reduction = reduction
        self.reduction = 0.0
        self.layouts: dict[int, Pango.Layout] = {}
        self.add_css_class("meter")   # (its scale's font family is the theme's for .meter)
        self.set_vexpand(True)
        self.set_focusable(False)

    # ---- inputs
    def feed(self, left: float, right: float, now: float) -> None:
        self.now = now
        for i, db in enumerate((left, right)):
            self.bars[i].feed(db, now)
            if db >= -0.05:
                self.clip_until[i] = now + self.CLIP_HOLD
        self.queue_draw()

    def set_muted(self, muted: bool) -> None:
        if muted != self.muted:
            self.muted = muted
            self.queue_draw()

    def set_reduction(self, db: float) -> None:
        db = min(0.0, db)
        if db != self.reduction:
            self.reduction = db
            self.queue_draw()

    def reset(self) -> None:
        self.bars = (model.Ballistics(), model.Ballistics())
        self.clip_until = [0.0, 0.0]
        self.reduction = 0.0
        self.queue_draw()

    # ---- size
    def well_width(self) -> int:
        return 2 + 2 + self.BAR + 2 + self.BAR + 2 + ((2 + 4) if self.with_reduction else 0)

    def do_measure(self, orientation: Gtk.Orientation, _for_size: int) -> tuple[int, int, int, int]:
        if orientation == Gtk.Orientation.HORIZONTAL:
            w = self.LABELS + self.well_width()
            return w, w, -1, -1
        return 120, 190, -1, -1

    # ---- drawing
    def _label(self, db: int) -> Pango.Layout:
        lay = self.layouts.get(db)
        if lay is None:
            lay = self.create_pango_layout(str(db) if db else "0")
            font = self.get_pango_context().get_font_description().copy()
            font.set_size(int(7.5 * Pango.SCALE))
            lay.set_font_description(font)
            self.layouts[db] = lay
        return lay

    def do_snapshot(self, snap: Gtk.Snapshot) -> None:
        w, h = self.get_width(), self.get_height()
        if w <= 0 or h < 24:
            return
        pal = _palette(self)
        ink = pal["tb_scale"]
        x0 = float(self.LABELS)
        ww = float(self.well_width())
        _sunken(snap, pal, x0, 0, ww, h)
        top, usable = 3.0, h - 6.0
        n = max(1, int(usable // self.PITCH))
        span = n * self.PITCH
        base = top + span          # the bottom LED's lower edge

        # the scale: a number and a tick at each mark
        for db in self.TICKS:
            y = base - model.meter_fill(float(db)) * span
            lay = self._label(db)
            _ink, logical = lay.get_pixel_extents()
            ty = min(max(0.0, y - logical.height / 2), h - logical.height)
            snap.save()
            p = Graphene.Point()
            p.x, p.y = x0 - 4 - logical.width, ty
            snap.translate(p)
            snap.append_layout(lay, ink)
            snap.restore()
            snap.append_color(ink, _rect(x0 - 3, min(h - 1.0, max(0.0, y - 0.5)), 2, 1))

        for i, bar in enumerate(self.bars):
            bx = x0 + 3 + i * (self.BAR + 2)
            lit = int(round(model.meter_fill(bar.level) * n))
            mark = int(model.meter_fill(bar.mark) * n) - 1 if bar.mark > model.METER_MIN else -1
            clipping = self.now < self.clip_until[i]
            for s in range(n):
                on = s < lit or s == mark
                color = self._led(pal, s, n, on, s == mark and s >= lit, clipping)
                snap.append_color(color, _rect(bx, base - (s + 1) * self.PITCH, self.BAR, self.PITCH - 1))

        if self.with_reduction:
            rx = x0 + 3 + 2 * (self.BAR + 2)
            snap.append_color(pal["tb_muted_off"], _rect(rx, top, 4, span - 1))
            if self.reduction < -0.05:
                rh = min(1.0, -self.reduction / self.REDUCTION_SPAN) * span
                snap.append_color(pal["tb_reduction"], _rect(rx, top, 4, max(2.0, rh)))

    def _led(self, pal: Palette, s: int, n: int, on: bool, held: bool, clipping: bool) -> Gdk.RGBA:
        """LED s of n (0: the bottom one): lit, or the peak held above the lit ones (held)"""
        if self.muted:
            return (pal["tb_muted_mark"] if held else pal["tb_muted"]) if on else pal["tb_muted_off"]
        if s == n - 1 and clipping:
            return pal["tb_clip"]
        if pal.flat:   # LED zones by level
            seg_db = model.METER_MIN + (s + 1) / n * -model.METER_MIN
            zone = "high" if seg_db > -3.0 else "mid" if seg_db > -12.0 else "low"
            return pal[f"tb_led_{zone}" if on else f"tb_led_{zone}_off"]
        t = (s + 0.5) / n   # the gradient up the column, the top LEDs red
        if held:
            return pal["tb_head"]
        if t > 0.92:
            return pal["tb_rec"] if on else pal.mix("tb_rec", "tb_rec", 0.0, OFF_ALPHA)
        return pal.grad(0.25 + 0.75 * t, 1.0 if on else OFF_ALPHA)


class Wave(Gtk.Widget):  # type: ignore[misc]
    __gtype_name__ = "TapeboxWave"

    STEP = 3         # one bar: 2 pixels and 1 of gap
    EVERY = 2        # levels folded into one bar (the loudest wins)

    def __init__(self, height: tuple[int, int] = (64, 64)) -> None:
        super().__init__()
        self.height = height
        self.history = model.History(2400)
        self.acc = 0.0
        self.acc_rec = False
        self.count = 0
        self.set_hexpand(True)
        self.set_focusable(False)

    def push(self, fill: float, recorded: bool) -> None:
        self.acc = max(self.acc, fill)
        self.acc_rec = self.acc_rec or recorded
        self.count += 1
        if self.count >= self.EVERY:
            self.history.push(self.acc, self.acc_rec)
            self.acc, self.acc_rec, self.count = 0.0, False, 0
            self.queue_draw()

    def clear(self) -> None:
        self.history.values.clear()
        self.acc, self.acc_rec, self.count = 0.0, False, 0
        self.queue_draw()

    def do_measure(self, orientation: Gtk.Orientation, _for_size: int) -> tuple[int, int, int, int]:
        if orientation == Gtk.Orientation.HORIZONTAL:
            return 120, 420, -1, -1
        return self.height[0], self.height[1], -1, -1

    def do_snapshot(self, snap: Gtk.Snapshot) -> None:
        w, h = self.get_width(), self.get_height()
        if w <= 0 or h <= 4:
            return
        pal = _palette(self)
        mid = h / 2.0
        snap.append_color(pal["tb_midline"], _rect(0, math.floor(mid), w, 1))
        vals = self.history.values
        shown = min(len(vals), w // self.STEP)
        half = mid - 3
        for k in range(shown):
            fill, recorded = vals[len(vals) - 1 - k]
            if fill <= 0.0:
                continue
            bh = max(1.0, fill * half)
            x = w - (k + 1) * self.STEP
            r = _rect(x, mid - bh, self.STEP - 1, bh * 2)
            if pal.flat:
                snap.append_color(pal["tb_rec"] if recorded else pal["tb_heard"], r)
                continue
            # gradient look: the body red (into the file) or blue (heard only), louder brighter, and
            # tipped with the level's colour on the gradient
            a = round(0.45 + 0.55 * fill, 1)
            snap.append_color(pal.mix("tb_rec", "tb_rec", 0.0, a) if recorded
                              else pal.mix("tb_heard", "tb_dim", 0.3, a), r)
            if bh >= 3:
                tip = pal.grad(0.3 + 0.7 * fill, a if recorded else 0.5 * a)
                snap.append_color(tip, _rect(x, mid - bh, self.STEP - 1, 1.5))
                snap.append_color(tip, _rect(x, mid + bh - 1.5, self.STEP - 1, 1.5))


def _peak_fill(v: float) -> float:
    return model.meter_fill(20.0 * math.log10(v)) if v > 1e-6 else 0.0


class Scrub(Gtk.Widget):  # type: ignore[misc]
    __gtype_name__ = "TapeboxScrub"

    STEP = 3

    def __init__(self, on_seek: Callable[[float, bool], None]) -> None:
        super().__init__()
        self.on_seek = on_seek
        self.peaks: list[float] | None = None
        self.text = ""
        self.position: float | None = None
        self.drag_x = 0.0
        self.set_hexpand(True)
        self.set_focusable(False)
        drag = Gtk.GestureDrag()
        drag.connect("drag-begin", self._begin)
        drag.connect("drag-update", self._update)
        drag.connect("drag-end", self._end)
        self.add_controller(drag)

    def set_peaks(self, peaks: list[float] | None, text: str = "") -> None:
        self.peaks = peaks
        self.text = text
        self.set_cursor_from_name("pointer" if peaks else "default")
        self.queue_draw()

    def set_position(self, frac: float | None) -> None:
        if frac is not None:
            frac = min(1.0, max(0.0, frac))
        if frac != self.position:
            self.position = frac
            self.queue_draw()

    def do_measure(self, orientation: Gtk.Orientation, _for_size: int) -> tuple[int, int, int, int]:
        if orientation == Gtk.Orientation.HORIZONTAL:
            return 120, 360, -1, -1
        return 56, 56, -1, -1

    def bars(self, width: int) -> list[float]:
        """the picture's bars for a width: the loudest of each slice, 0..1"""
        peaks = self.peaks or []
        n = max(1, width // self.STEP)
        out = []
        for k in range(n):
            a = k * len(peaks) // n
            b = max(a + 1, (k + 1) * len(peaks) // n)
            out.append(_peak_fill(max(peaks[a:b], default=0.0)))
        return out

    def do_snapshot(self, snap: Gtk.Snapshot) -> None:
        w, h = self.get_width(), self.get_height()
        if w <= 0 or h <= 4:
            return
        pal = _palette(self)
        mid = h / 2.0
        if not self.peaks:
            if self.text:
                lay = self.create_pango_layout(self.text)
                lay.set_width(int((w - 12) * Pango.SCALE))
                lay.set_alignment(Pango.Alignment.CENTER)
                lay.set_ellipsize(Pango.EllipsizeMode.END)
                _ink, logical = lay.get_pixel_extents()
                snap.save()
                p = Graphene.Point()
                p.x, p.y = 6, (h - logical.height) / 2
                snap.translate(p)
                snap.append_layout(lay, pal["tb_quiet"])
                snap.restore()
            else:
                snap.append_color(pal["tb_midline"], _rect(0, math.floor(mid), w, 1))
            return
        snap.append_color(pal["tb_midline"], _rect(0, math.floor(mid), w, 1))
        head = None if self.position is None else self.position * w
        half = mid - 3
        for k, fill in enumerate(self.bars(w)):
            x = k * self.STEP
            bh = max(1.0, fill * half)
            played = head is not None and x < head
            if pal.flat:
                color = pal["tb_played"] if played else pal["tb_unplayed"]
            else:   # the gradient across what was played, a dim blue after it
                color = pal.grad(0.45 + 0.5 * x / w) if played else pal.mix("tb_dim", "tb_heard", 0.4)
            snap.append_color(color, _rect(x, mid - bh, self.STEP - 1, bh * 2))
        if head is not None:
            snap.append_color(pal["tb_head"], _rect(min(w - 1.0, max(0.0, head - 0.5)), 1, 1, h - 2))

    # ---- the mouse
    def _frac(self, x: float) -> float:
        w = self.get_width()
        return min(1.0, max(0.0, x / w)) if w > 0 else 0.0

    def _begin(self, gesture: Gtk.GestureDrag, x: float, _y: float) -> None:
        if not self.peaks:
            gesture.set_state(Gtk.EventSequenceState.DENIED)
            return
        gesture.set_state(Gtk.EventSequenceState.CLAIMED)
        self.drag_x = x
        self.set_position(self._frac(x))
        self.on_seek(self._frac(x), False)

    def _update(self, _g: Gtk.GestureDrag, dx: float, _dy: float) -> None:
        if self.peaks:
            self.set_position(self._frac(self.drag_x + dx))
            self.on_seek(self._frac(self.drag_x + dx), False)

    def _end(self, _g: Gtk.GestureDrag, dx: float, _dy: float) -> None:
        if self.peaks:
            self.set_position(self._frac(self.drag_x + dx))
            self.on_seek(self._frac(self.drag_x + dx), True)

