"""The window's layout for its size (pure: no GTK, so the breakpoints are tested without a display).

  layout_for(width, height) -> ONE | TWO | THREE

ONE    narrower than TWO_AT: one column, the recorder, the mixer, the recordings and the transcript as pages
       of a stack with a switcher (a phone-wide tile).
TWO    the two columns: recorder and mixer | recordings, transcript and resources.
THREE  at least THREE_W wide and THREE_H high: the cassette, the recorder and the resources | the mix in big
       lanes, one per channel, and the mixer | the recordings and the transcript.

The size is the window's own (it is tiled: the compositor picks it), never the screen's.

  arrange(layout, width) -> Arrangement   how the sections sit inside a layout:
    strips   the mixer's strips in a row: 4, or 2 (two rows of two) where a column is narrow: one column,
             and two columns below ROOMY (a column of a 700 px window is as narrow as a phone)
    logo     "beside" the clock (two roomy columns), "apart" above the recorder (narrow), "big" apart and
             bigger (three columns)
    narrow   a column as narrow as a phone: the recordings' action buttons in two rows, less padding (the
             theme's .narrow)
"""
from __future__ import annotations

from typing import Literal, NamedTuple

ONE, TWO, THREE = "one", "two", "three"
LAYOUTS = (ONE, TWO, THREE)
TWO_AT = 700          # pixels wide: two columns from here
THREE_W = 1400        # three columns from this width ...
THREE_H = 900         # ... and this height (lower, the big lanes would squeeze the mixer)
HYST = 24             # pixels: a layout is kept this far below its breakpoint (a window dragged around 700 must not flip)
ROOMY = 1000          # two columns this wide have room for the four strips in a row and the cassette by the clock

# the stack's pages in the one-column layout: (name, title)
PAGES = (("recorder", "Recorder"), ("mixer", "Mixer"), ("recordings", "Recordings"), ("transcript", "Transcript"))


def layout_for(width: int, height: int, current: str | None = None) -> str:
    """The layout for a size. With the layout in use (`current`) the way back down has a margin of HYST pixels:
    a three-column window stays so down to THREE_W - HYST by THREE_H - HYST, a two-column one down to
    TWO_AT - HYST. Without it, the pure breakpoints."""
    slack = HYST if current == THREE else 0
    if width >= THREE_W - slack and height >= THREE_H - slack:
        return THREE
    slack = HYST if current in (TWO, THREE) else 0
    return ONE if width < TWO_AT - slack else TWO


Logo = Literal["beside", "apart", "big"]


class Arrangement(NamedTuple):
    strips: int
    logo: Logo
    narrow: bool


def arrange(name: str, width: int, current: Arrangement | None = None) -> Arrangement:
    """(`current`: the arrangement in use, for the same margin at ROOMY)"""
    if name == THREE:
        return Arrangement(4, "big", False)
    slack = HYST if current is not None and current.logo == "beside" else 0
    if name == TWO and width >= ROOMY - slack:
        return Arrangement(4, "beside", False)
    return Arrangement(2, "apart", True)
