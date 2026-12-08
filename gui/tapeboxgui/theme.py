"""The window's themes: a theme is one CSS file, complete on its own.

  glass (the default)   dark translucent violet panels, the terminal UI's gradient
  ice                   a light bevelled look
  /a/path.css           any other file

The theme is picked by `--theme NAME|PATH`, else TAPEBOX_GUI_THEME, else glass. A name is a file in
themes/ next to this module; anything with a "/" or ending in ".css" is a path.

load(spec, errors) never fails: a theme that cannot be read, is empty, misses a colour the drawn widgets
need, or that GTK cannot parse (errors(css) lists the parser's complaints) gives the glass theme instead,
with the reason, to be printed on stderr.

The drawn widgets (the meters, the scrolling mix, a recording's picture) take their colours from the
theme's named colours (`@define-color tb_rec #ff4a36;`), see REQUIRED. A theme that also defines the LED
colours (FLAT) gets flat drawings: LED zones on the meters, plain bars; one that does not gets the
gradient tb_grad0 .. tb_grad4. The cassette logo takes its own gradient and two more colours (LOGO) when the
theme defines them, else the gradient, tb_grad0 and tb_head (logo_colour() picks).

Pure: no GTK here, except in gtk_errors() (imported when called).
"""
from __future__ import annotations

import os
import re
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Mapping

THEMES = Path(__file__).resolve().parent / "themes"
DEFAULT = "glass"
ENV = "TAPEBOX_GUI_THEME"

REQUIRED = ("tb_text", "tb_dim", "tb_accent", "tb_rec", "tb_heard",
            "tb_grad0", "tb_grad1", "tb_grad2", "tb_grad3", "tb_grad4",
            "tb_well", "tb_well_shadow", "tb_well_light", "tb_midline", "tb_muted", "tb_muted_off",
            "tb_muted_mark", "tb_clip", "tb_reduction", "tb_head", "tb_quiet", "tb_scale")
FLAT = ("tb_led_low", "tb_led_low_off", "tb_led_mid", "tb_led_mid_off", "tb_led_high", "tb_led_high_off",
        "tb_played", "tb_unplayed")
# optional: the cassette logo's gradient (dark → light), the dark of its little window, its highlight
LOGO = ("tb_logo0", "tb_logo1", "tb_logo2", "tb_logo3", "tb_logo4", "tb_logo_window", "tb_logo_light")
LOGO_FALLBACK = {"tb_logo0": "tb_grad0", "tb_logo1": "tb_grad1", "tb_logo2": "tb_grad2", "tb_logo3": "tb_grad3",
                 "tb_logo4": "tb_grad4", "tb_logo_window": "tb_grad0", "tb_logo_light": "tb_head"}

_DEFINE = re.compile(r"@define-color\s+([A-Za-z0-9_-]+)\s")
_COMMENT = re.compile(r"/\*.*?\*/", re.S)


@dataclass(frozen=True)
class Theme:
    name: str     # "glass", "ice", or the file's path
    css: str
    reason: str   # "" or why the default replaces the theme asked for


def pick(arg: str | None, env: Mapping[str, str]) -> str:
    """the theme asked for: the --theme argument, else the environment, else the default"""
    if arg:
        return arg
    return env.get(ENV, "").strip() or DEFAULT


def path_of(spec: str) -> Path:
    """a theme name or a file path → the file"""
    if "/" in spec or spec.endswith(".css"):
        return Path(os.path.expanduser(spec))
    return THEMES / f"{spec}.css"


def defined(css: str) -> set[str]:
    """the named colours a style sheet defines (comments left out)"""
    return set(_DEFINE.findall(_COMMENT.sub("", css)))


def problem(css: str, errors: Callable[[str], list[str]]) -> str:
    """what is wrong with a theme's text, or "" """
    if not css.strip():
        return "it is empty"
    names = defined(css)
    missing = [n for n in REQUIRED if n not in names]
    if any(n in names for n in FLAT):
        missing += [n for n in FLAT if n not in names]
    if missing:
        return "it does not define the colour" + ("s " if len(missing) > 1 else " ") + ", ".join(missing)
    errs = errors(css)
    if errs:
        more = f" (and {len(errs) - 1} more)" if len(errs) > 1 else ""
        return f"it does not parse: {errs[0]}{more}"
    return ""


def read(path: Path) -> tuple[str, str]:
    """(text, "") or ("", why it cannot be read)"""
    try:
        return path.read_text(encoding="utf-8"), ""
    except FileNotFoundError:
        return "", f"{path} does not exist"
    except UnicodeDecodeError:
        return "", f"{path} is not UTF-8 text"
    except OSError as e:
        return "", f"{path} cannot be read ({e.strerror or e})"


def load(spec: str, errors: Callable[[str], list[str]]) -> Theme:
    """the theme for spec (a name or a path), or the default one with the reason"""
    path = path_of(spec)
    css, why = read(path)
    if not why:
        bad = problem(css, errors)
        if not bad:
            return Theme(spec if path.parent == THEMES else str(path), css, "")
        why = f"{path}: {bad}"
    if spec == DEFAULT:
        # the built-in theme itself is damaged: nothing better to fall back to, use what is there
        unstyled = "" if css.strip() else "; the window runs unstyled"
        return Theme(DEFAULT, css, f"the {DEFAULT} theme is damaged: {why}{unstyled}")
    fallback, _ = read(path_of(DEFAULT))
    return Theme(DEFAULT, fallback, f"theme {spec!r} not used, {why}; using the {DEFAULT} theme")


RGBA = tuple[float, float, float, float]


def mix(a: RGBA, b: RGBA, t: float) -> RGBA:
    """a → b, t in 0..1"""
    t = min(1.0, max(0.0, t))
    return (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t, a[3] + (b[3] - a[3]) * t)


def grad(stops: list[RGBA], t: float) -> RGBA:
    """the colour at t (0..1) along stops spread evenly (the terminal UI's gradient)"""
    if not stops:
        return (1.0, 1.0, 1.0, 1.0)
    if len(stops) == 1:
        return stops[0]
    t = min(1.0, max(0.0, t)) * (len(stops) - 1)
    i = min(int(t), len(stops) - 2)
    return mix(stops[i], stops[i + 1], t - i)


def logo_colour(name: str, have: Mapping[str, RGBA]) -> RGBA:
    """a LOGO colour from the named colours a theme defines: its own, else its fallback, else transparent"""
    c = have.get(name)
    if c is None:
        c = have.get(LOGO_FALLBACK.get(name, ""))
    return c if c is not None else (0.0, 0.0, 0.0, 0.0)


def gtk_errors(css: str) -> list[str]:
    """GTK's parser errors for a style sheet ("line:col: message"); its warnings (deprecated syntax) are
    not errors"""
    import gi
    gi.require_version("Gtk", "4.0")
    from gi.repository import Gtk

    out: list[str] = []

    def on_error(_p: object, section: object, err: object) -> None:
        if getattr(err, "domain", "") == "gtk-css-parser-warning-quark":
            return
        where = section.to_string() if hasattr(section, "to_string") else "?"
        out.append(f"{where.replace('<data>:', 'line ')}: {getattr(err, 'message', err)}")

    prov = Gtk.CssProvider()
    prov.connect("parsing-error", on_error)
    prov.load_from_string(css)
    return out
