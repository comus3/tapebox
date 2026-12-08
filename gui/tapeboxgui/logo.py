"""The spinning cassette: the terminal UI's logo (src/logo.c) drawn with shapes instead of characters.

The model is the terminal's: a cassette of 10 x 6.2 x 1.1 units with two reel windows, a label with its little
window and a foot on one face; turned the same way (pose(): idle it spins slowly and nods, recording it spins
fast, its reels race and its rim goes red, paused it faces you and rocks) and lit the same way (a light from
above, in front: the luminance picks a place on the gradient, as the terminal picks a character and a colour).
Only the drawing differs: the side walls and the walls of the reel windows are quads, one per piece of the
outline, each shaded by its own normal; the faces, the reels and their teeth are polygons; all painted back to
front (a convex box: its walls, then the far half of the windows' walls, the reels, the near half, the face you
see). Below it the TAPEBOX wordmark, 5 x 41 dots, with the travelling wave of colour.

  Logo().frame(w, h, now, state, level, colours) -> Frame: the shapes to paint, in order, every point inside
  (0, 0, w, h); state is "idle", "recording" or "paused", level the mix's loudness 0..1 (the reels' glow).

Shapes of one colour are merged into one (one fill each): the shading is rounded to LEVELS steps. The model is
built once, the sizes once per allocation; a frame only turns and projects some 600 points. Pure: no GTK.
"""
from __future__ import annotations

import math
from dataclasses import dataclass
from functools import lru_cache

from . import theme

RGBA = theme.RGBA
Point = tuple[float, float]
Ring = tuple[Point, ...]

# the cassette (model units), as in src/logo.c
CW, CH, CD = 10.0, 6.2, 1.1
HOLE_R, HOLE_X, HOLE_Y = 0.95, 2.55, 0.55
K2 = 22.0                  # the viewer's distance
REEL_Z = 0.05              # the reels' plane
TWO_PI = 2.0 * math.pi
OUTLINE_N = 96             # pieces of the outline (a superellipse: most of them in the corners)
HOLE_N = 36                # pieces of a reel window's wall
EXT = 0.02                 # a wall piece reaches this far into the next one: no seam between two shades
LEVELS = 48                # shading steps
TILT_MIN, TILT_MAX = 0.2, 0.5   # what every state's nod stays within (pose)
PAD = 1.0                  # pixels kept free at the allocation's edge

# the wordmark's dots (the terminal's block font)
FONT = (
    ("#####", "  #  ", "  #  ", "  #  ", "  #  "),   # T
    (" ### ", "#   #", "#####", "#   #", "#   #"),   # A
    ("#### ", "#   #", "#### ", "#    ", "#    "),   # P
    ("#####", "#    ", "#### ", "#    ", "#####"),   # E
    ("#### ", "#   #", "#### ", "#   #", "#### "),   # B
    (" ### ", "#   #", "#   #", "#   #", " ### "),   # O
    ("#   #", " # # ", "  #  ", " # # ", "#   #"),   # X
)
WORD_W, WORD_H = 41, 5
DOTS = tuple((i * 6 + j, row) for i, letter in enumerate(FONT) for row in range(WORD_H)
             for j in range(5) if letter[row][j] == "#")


def phase(now: float, speed: float) -> float:
    """an angle that stays precise however long the clock has run"""
    return math.fmod(now * speed, TWO_PI)


@dataclass(frozen=True)
class Pose:
    tilt: float   # around x (nodding)
    spin: float   # around y
    reel: float   # the reels' turn


def pose(now: float, state: str) -> Pose:
    """the terminal's motion: idle slow, recording fast, paused facing you and rocking"""
    if not math.isfinite(now):
        now = 0.0
    if state == "recording":
        return Pose(0.35 + 0.1 * math.sin(phase(now, 0.9)), phase(now, 1.6), phase(now, 6.0))
    if state == "paused":
        return Pose(0.35 + 0.05 * math.sin(phase(now, 7.0)), 0.12 * math.sin(phase(now, 5.0)), 0.0)
    return Pose(0.35 + 0.15 * math.sin(phase(now, 0.4)), phase(now, 0.55), phase(now, 0.8))


@dataclass(frozen=True)
class Colours:
    stops: tuple[RGBA, ...]   # the cassette's gradient, dark -> light (the wordmark's too)
    rec: RGBA
    window: RGBA              # the label's little window, unlit
    light: RGBA               # what the label and a recording's reels brighten towards


@dataclass(frozen=True)
class Shape:
    rings: tuple[Ring, ...]    # closed polygons, in pixels
    rgba: RGBA
    even_odd: bool = False     # a ring inside another is a hole (else non-zero: overlaps stay filled)
    clip: bool = False         # painted only inside the face before it (the label, its window, the foot)
    face: bool = False         # a face: the shapes with clip are clipped to it; a soft light from above on it
    line: RGBA | None = None   # its rim, stroked
    line_width: float = 0.0


@dataclass(frozen=True)
class Glow:
    x: float
    y: float
    rx: float
    ry: float
    rgba: RGBA


@dataclass(frozen=True)
class Frame:
    glow: Glow | None
    shapes: tuple[Shape, ...]


# ---------------------------------------------------------------- the model, built once

def _outline(n: int) -> list[Point]:
    """the cassette's outline, counter-clockwise: a superellipse, close to a rounded rectangle"""
    out = []
    for i in range(n):
        a = TWO_PI * i / n
        co, si = math.cos(a), math.sin(a)
        out.append(((CW / 2) * math.copysign(abs(co) ** 0.18, co), (CH / 2) * math.copysign(abs(si) ** 0.18, si)))
    return out


def _circle(cx: float, cy: float, r: float, n: int, start: float = 0.0, reverse: bool = False) -> list[Point]:
    pts = [(cx + r * math.cos(start + TWO_PI * i / n), cy + r * math.sin(start + TWO_PI * i / n)) for i in range(n)]
    return pts[::-1] if reverse else pts


@dataclass(frozen=True)
class _Piece:
    """one quad of a wall, between points i and j of its ring: its middle and normal (z = 0), and how far to
    stretch it past its ends (EXT, as a share of its length)"""
    i: int
    j: int
    mx: float
    my: float
    nx: float
    ny: float
    ext: float


def _pieces(ring: list[Point], inward: bool) -> list[_Piece]:
    out = []
    for i, p in enumerate(ring):
        j = (i + 1) % len(ring)
        q = ring[j]
        tx, ty = q[0] - p[0], q[1] - p[1]
        ln = math.hypot(tx, ty) or 1.0
        tx, ty = tx / ln, ty / ln
        nx, ny = (-ty, tx) if inward else (ty, -tx)
        out.append(_Piece(i, j, (p[0] + q[0]) / 2, (p[1] + q[1]) / 2, nx, ny, EXT / ln))
    return out


OUTLINE = _outline(OUTLINE_N)
WALLS = _pieces(OUTLINE, inward=False)
HOLES = [(-HOLE_X, HOLE_Y), (HOLE_X, HOLE_Y)]
HOLE_RINGS = [_circle(hx, hy, HOLE_R, HOLE_N) for hx, hy in HOLES]
HOLE_WALLS = [_pieces(ring, inward=True) for ring in HOLE_RINGS]
# on the face at +z (the terminal's kind_front): the label, its window, the foot
LABEL = [(-4.4, -0.35), (4.4, -0.35), (4.4, 2.35), (-4.4, 2.35)]
WINDOW = [(-1.3, 0.05), (1.3, 0.05), (1.3, 1.05), (-1.3, 1.05)]
FOOT = [(-3.2, -CH / 2 - 0.1), (3.2, -CH / 2 - 0.1), (4.1, -1.6), (-4.1, -1.6)]   # clipped to the face, as all three
# a reel: a ring, and six teeth inward (the terminal's r > 0.42 || cos(6(a - angle)) > 0.55)
REEL_IN, REEL_OUT, TOOTH_IN = 0.43, 0.78, 0.15
TOOTH_HALF = math.acos(0.55) / 6.0
REEL_N = 36
REEL_RINGS = [(_circle(hx, hy, REEL_OUT, REEL_N), _circle(hx, hy, REEL_IN, REEL_N, reverse=True)) for hx, hy in HOLES]


def _tooth(hx: float, hy: float, a: float) -> list[Point]:
    pts = [(hx + TOOTH_IN * math.cos(a + s * TOOTH_HALF * 0.6), hy + TOOTH_IN * math.sin(a + s * TOOTH_HALF * 0.6))
           for s in (-1, 1)]
    r = REEL_IN + 0.04
    pts += [(hx + r * math.cos(a + s * TOOTH_HALF), hy + r * math.sin(a + s * TOOTH_HALF)) for s in (1, 0, -1)]
    return pts


# ---------------------------------------------------------------- the view

class _View:
    """one pose: turns and projects model points into pixels"""

    def __init__(self, p: Pose, k1: float, cx: float, cy: float) -> None:
        self.reel = p.reel
        self.ca, self.sa = math.cos(p.tilt), math.sin(p.tilt)
        self.cb, self.sb = math.cos(p.spin), math.sin(p.spin)
        self.k1, self.cx, self.cy = k1, cx, cy

    def project(self, pts: list[Point] | tuple[Point, ...], z: float) -> Ring:
        ca, sa, cb, sb, k1, cx, cy = self.ca, self.sa, self.cb, self.sb, self.k1, self.cx, self.cy
        zs, zc = z * sb, z * cb
        out = []
        for x, y in pts:
            z1 = zc - x * sb
            d = k1 / (y * sa + z1 * ca + K2)
            out.append((cx + (x * cb + zs) * d, cy - (y * ca - z1 * sa) * d))
        return tuple(out)

    def facing(self, x: float, y: float, z: float, nx: float, ny: float, nz: float) -> tuple[bool, float]:
        """(the surface at x, y, z with normal n faces the viewer, its luminance -1..1)"""
        ca, sa, cb, sb = self.ca, self.sa, self.cb, self.sb
        x1, z1 = x * cb + z * sb, z * cb - x * sb
        y2, z2 = y * ca - z1 * sa, y * sa + z1 * ca
        nx1, nz1 = nx * cb + nz * sb, nz * cb - nx * sb
        ny2, nz2 = ny * ca - nz1 * sa, ny * sa + nz1 * ca
        return nx1 * x1 + ny2 * y2 + nz2 * (z2 + K2) < 0.0, ny2 * 0.7 - nz2 * 0.7


@lru_cache(maxsize=1)
def bounds() -> tuple[float, float]:
    """how far from the centre, for k1 = 1, the cassette reaches across and up in any pose (the largest of a
    sweep over spins and nods, and 3 % more): the size never changes while it turns"""
    bx = by = 0.0
    pts = OUTLINE[::2]
    for tilt in (TILT_MIN, (TILT_MIN + TILT_MAX) / 2, TILT_MAX):
        for i in range(120):
            v = _View(Pose(tilt, TWO_PI * i / 120, 0.0), 1.0, 0.0, 0.0)
            for z in (-CD / 2, CD / 2):
                for x, y in v.project(pts, z):
                    bx, by = max(bx, abs(x)), max(by, abs(y))
    return bx * 1.03 + EXT, by * 1.03 + EXT


@dataclass(frozen=True)
class Layout:
    k1: float
    cx: float
    cy: float
    dots: tuple[Ring, ...]   # the wordmark's dots (empty: no room for it)
    size: float              # a cassette's width at rest, pixels


def layout(w: int, h: int) -> Layout:
    """where the cassette and the wordmark go in w x h: the wordmark below when there is room for it"""
    bx, by = bounds()
    cell = min((w * 0.92 - 2 * PAD) / WORD_W, h * 0.15 / WORD_H)
    word = cell >= 1.5
    word_h = cell * WORD_H if word else 0.0
    gap = cell * 0.8 if word else 0.0
    box_h = h - word_h - gap
    k1 = max(0.0, min((w / 2 - PAD) / bx, (box_h / 2 - PAD) / by))
    dots: list[Ring] = []
    if word:
        x0 = (w - cell * WORD_W) / 2
        y0 = h - PAD - word_h
        s = cell * 0.86            # a dot, its corners cut: an octagon
        c = s * 0.28
        for gx, row in DOTS:
            x, y = x0 + gx * cell + (cell - s) / 2, y0 + row * cell + (cell - s) / 2
            dots.append(((x + c, y), (x + s - c, y), (x + s, y + c), (x + s, y + s - c), (x + s - c, y + s),
                         (x + c, y + s), (x, y + s - c), (x, y + c)))
    return Layout(k1, w / 2, box_h / 2, tuple(dots), k1 * CW / K2)


class Logo:
    """the frames of one widget; the layout is kept for its size"""

    def __init__(self) -> None:
        self.size = (-1, -1)
        self.lay = layout(1, 1)

    def frame(self, w: int, h: int, now: float, state: str, level: float, col: Colours) -> Frame:
        if (w, h) != self.size:
            self.size, self.lay = (w, h), layout(w, h)
        if not math.isfinite(now):
            now = 0.0
        level = min(1.0, max(0.0, level)) if math.isfinite(level) else 0.0
        lay = self.lay
        shapes: list[Shape] = []
        if lay.k1 > 0.5:
            shapes += cassette(_View(pose(now, state), lay.k1, lay.cx, lay.cy), now, state, level, col)
        shapes += wordmark(lay.dots, now, state, col)
        glow = None
        if lay.k1 > 0.5:
            r = lay.size * 0.62
            tint = col.rec if state == "recording" else _steps(col).get("glow", 0, False)
            alpha = 0.30 + 0.25 * level if state == "recording" else 0.22
            glow = Glow(lay.cx, lay.cy + lay.size * 0.08, r, r * 0.72, (tint[0], tint[1], tint[2], tint[3] * alpha))
        return Frame(glow, tuple(shapes))


# ---------------------------------------------------------------- the shapes

def _shade(stops: list[RGBA], kind: str, t: float, rec: bool, col: Colours) -> RGBA:
    """the terminal's kind_colour: t = (luminance + 1) / 2; and the wordmark's wave, t = the wave 0..1"""
    if kind == "word":
        c = theme.grad(stops, 0.3 + 0.65 * t)
        return theme.mix(c, col.rec, 0.5) if rec else c
    if kind == "label":
        return theme.mix(theme.grad(stops, 0.95), col.light, 0.15 * t)
    if kind == "window":
        return theme.mix(col.window, theme.grad(stops, 0.5), 0.6 * t)
    if kind == "edge" and rec:
        return theme.mix(theme.grad(stops, 0.4 + 0.5 * t), col.rec, 0.55)
    if kind == "foot":   # the body's colour, a shade darker: the step of the foot shows
        return theme.grad(stops, 0.12 + 0.75 * t)
    return theme.grad(stops, 0.15 + 0.75 * t)


class _Steps:
    """the colours of the shading steps of one set of colours, made once each (a frame needs a hundred)"""

    def __init__(self, col: Colours) -> None:
        self.col, self.stops = col, list(col.stops)
        self.made: dict[tuple[str, int, bool], RGBA] = {}

    def get(self, kind: str, lv: int, rec: bool) -> RGBA:
        key = (kind, lv, rec)
        c = self.made.get(key)
        if c is None:
            c = self.made[key] = (theme.grad(self.stops, 0.45) if kind == "glow"
                                  else _shade(self.stops, kind, lv / (LEVELS - 1), rec, self.col))
        return c


@lru_cache(maxsize=8)
def _steps(col: Colours) -> _Steps:
    return _Steps(col)


def _lv(t: float) -> int:
    return int(round(min(1.0, max(0.0, t)) * (LEVELS - 1)))


def _merge(groups: dict[int, list[Ring]], tab: _Steps, kind: str, rec: bool) -> list[Shape]:
    return [Shape(tuple(rings), tab.get(kind, lv, rec)) for lv, rings in sorted(groups.items())]


def cassette(v: _View, now: float, state: str, level: float, col: Colours) -> list[Shape]:
    """the cassette in pose v, back to front"""
    stops = list(col.stops)
    tab = _steps(col)
    rec = state == "recording"
    near_back, lum_back = v.facing(0.0, 0.0, -CD / 2, 0.0, 0.0, -1.0)   # the face at -z
    near_front, lum_front = v.facing(0.0, 0.0, CD / 2, 0.0, 0.0, 1.0)  # the face at +z: the label's
    outline = {z: v.project(OUTLINE, z) for z in (-CD / 2, CD / 2)}
    holes = {z: [v.project(r, z) for r in HOLE_RINGS] for z in (-CD / 2, REEL_Z, CD / 2)}
    # the side walls (a convex box: the ones that face you never overlap)
    shapes = _merge(_walls(v, [(WALLS, outline[-CD / 2], outline[CD / 2])], 0.0), tab, "edge", rec)
    # the reel windows' walls, in two halves either side of the reels: the far half behind them, the near one
    # in front (which side is near: the face you see, or the nearer one edge-on)
    near_z = -CD / 2 if (near_back or (not near_front and lum_back >= lum_front)) else CD / 2
    far_z = -near_z

    def hole_walls(z0: float) -> list[Shape]:
        walls = list(zip(HOLE_WALLS, holes[z0], holes[REEL_Z], strict=True))
        return _merge(_walls(v, walls, (z0 + REEL_Z) / 2), tab, "edge", rec)

    shapes += hole_walls(far_z)
    # the reels: a ring and six teeth, turned by the pose
    reel_rgba = theme.mix(col.rec, col.light, 0.3 * level) if rec else theme.grad(stops, 0.75)
    angle = v.reel
    rings: list[Ring] = []
    for (hx, hy), (outer, inner) in zip(HOLES, REEL_RINGS, strict=True):
        rings.append(v.project(outer, REEL_Z))
        rings.append(v.project(inner, REEL_Z))
        for k in range(6):
            rings.append(v.project(_tooth(hx, hy, angle + k * TWO_PI / 6), REEL_Z))
    shapes.append(Shape(tuple(rings), reel_rgba))
    shapes += hole_walls(near_z)
    # the face you see, its holes cut out; on the label's side the label, its window, the foot
    if near_back or near_front:
        z = -CD / 2 if near_back else CD / 2
        t = ((lum_back if near_back else lum_front) + 1) / 2
        face = (outline[z],) + tuple(holes[z])
        body = tab.get("body", _lv(t), rec)
        rim = tab.get("body", _lv(t + 0.22), rec)
        shapes.append(Shape(face, body, even_odd=True, face=True, line=rim, line_width=max(0.6, v.k1 * 0.004)))
        if near_front:
            for ring, kind in ((FOOT, "foot"), (LABEL, "label"), (WINDOW, "window")):
                shapes.append(Shape((v.project(ring, z),), tab.get(kind, _lv(t), rec), clip=True))
    return shapes


def _walls(v: _View, walls: list[tuple[list[_Piece], Ring, Ring]], zm: float) -> dict[int, list[Ring]]:
    """the quads of walls that face the viewer, by shade: a wall is its pieces and its ring projected at both
    of its ends; zm is the middle's depth (model units)"""
    ca, sa, cb, sb = v.ca, v.sa, v.cb, v.sb
    zs, zc = zm * sb, zm * cb
    groups: dict[int, list[Ring]] = {}
    for pieces, lo, hi in walls:
        _wall(pieces, lo, hi, ca, sa, cb, sb, zs, zc, groups)
    return groups


def _wall(pieces: list[_Piece], lo: Ring, hi: Ring, ca: float, sa: float, cb: float, sb: float, zs: float, zc: float,
          groups: dict[int, list[Ring]]) -> None:
    for p in pieces:
        nx1, nz1 = p.nx * cb, -p.nx * sb   # the normal and the middle, turned (as _View.facing, inlined: hot)
        ny2, nz2 = p.ny * ca - nz1 * sa, p.ny * sa + nz1 * ca
        x1, z1 = p.mx * cb + zs, zc - p.mx * sb
        if nx1 * x1 + ny2 * (p.my * ca - z1 * sa) + nz2 * (p.my * sa + z1 * ca + K2) >= 0.0:
            continue
        lv = int(round(min(1.0, max(0.0, (ny2 * 0.7 - nz2 * 0.7 + 1.0) / 2.0)) * (LEVELS - 1)))
        e = p.ext
        (ax, ay), (bx, by), (cx, cy), (dx, dy) = lo[p.i], lo[p.j], hi[p.j], hi[p.i]
        groups.setdefault(lv, []).append((
            (ax + (ax - bx) * e, ay + (ay - by) * e), (bx + (bx - ax) * e, by + (by - ay) * e),
            (cx + (cx - dx) * e, cy + (cy - dy) * e), (dx + (dx - cx) * e, dy + (dy - cy) * e)))


def wordmark(dots: tuple[Ring, ...], now: float, state: str, col: Colours) -> list[Shape]:
    """TAPEBOX in dots, a wave of colour running through it (faster while recording, and redder)"""
    if not dots:
        return []
    rec = state == "recording"
    sp = phase(now, 4.0 if rec else 1.6)
    groups: dict[int, list[Ring]] = {}
    top = LEVELS - 1
    for (gx, row), dot in zip(DOTS, dots, strict=True):
        groups.setdefault(int(round((0.5 + 0.5 * math.sin(gx * 0.18 - sp + row * 0.3)) * top)), []).append(dot)
    tab = _steps(col)
    return [Shape(tuple(rings), tab.get("word", lv, rec)) for lv, rings in sorted(groups.items())]
