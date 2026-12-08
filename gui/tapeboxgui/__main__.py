"""tapebox gui -- Tapebox's window over the tapebox engine:
records a call (the microphone, what the call app plays, the other sounds) through a mixer.

Run through `tapebox gui` (the .desktop entry's Exec).
--theme glass|ice|FILE.css (or TAPEBOX_GUI_THEME): the look, glass by default (theme.py).
TAPEBOX_GUI_TEST=1 (tests only): one JSON line per state change on stdout.
TAPEBOX_GUI_BIN (tests): the tapebox program instead of `tapebox` on PATH.
"""
import os
import sys

USAGE = "usage: tapebox gui [--theme glass|ice|FILE.css]"


def parse(argv: list[str]) -> str | None:
    """the --theme argument ("" when not given), None when the arguments are wrong"""
    theme = ""
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--theme" and i + 1 < len(argv) and argv[i + 1]:
            theme = argv[i + 1]
            i += 2
        elif a.startswith("--theme=") and len(a) > len("--theme="):
            theme = a[len("--theme="):]
            i += 1
        else:
            return None
    return theme


def main(argv: list[str]) -> int:
    if "--help" in argv or "-h" in argv:
        print(USAGE)
        return 0
    theme = parse(argv)
    if theme is None:
        print(USAGE, file=sys.stderr)
        return 2
    test = os.environ.pop("TAPEBOX_GUI_TEST", "") == "1"
    from . import window  # GTK only past the argument check
    return window.run(test, theme or None)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
