#!/usr/bin/env python3
"""Tapebox's window themes: which theme is asked for (--theme, TAPEBOX_GUI_THEME, the default), a name or a
path, and the fallback to glass with the reason (a missing file, an empty one, missing colours, CSS GTK
cannot parse); the shipped themes define every colour the drawn widgets read and parse cleanly; the
gradient and colour mixing; the window's arguments."""
import contextlib
import io
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from tapeboxgui import __main__ as entry  # noqa: E402
from tapeboxgui import theme  # noqa: E402


def no_errors(_css):
    return []


def colours(names, value="#123456"):
    return "".join(f"@define-color {n} {value};\n" for n in names)


GOOD = colours(theme.REQUIRED) + "window.tapebox { color: @tb_text; }\n"


class PickTest(unittest.TestCase):
    def test_argument_wins(self):
        self.assertEqual(theme.pick("ice", {"TAPEBOX_GUI_THEME": "x.css"}), "ice")

    def test_environment(self):
        self.assertEqual(theme.pick(None, {"TAPEBOX_GUI_THEME": "ice"}), "ice")
        self.assertEqual(theme.pick("", {"TAPEBOX_GUI_THEME": " /a/b.css "}), "/a/b.css")

    def test_default(self):
        self.assertEqual(theme.pick(None, {}), "glass")
        self.assertEqual(theme.pick(None, {"TAPEBOX_GUI_THEME": "  "}), "glass")

    def test_name_or_path(self):
        self.assertEqual(theme.path_of("ice"), theme.THEMES / "ice.css")
        self.assertEqual(str(theme.path_of("/tmp/x.css")), "/tmp/x.css")
        self.assertEqual(str(theme.path_of("mine.css")), "mine.css")
        self.assertEqual(theme.path_of("~/t.css"), theme.path_of(os.path.expanduser("~/t.css")))


class LoadTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def write(self, name, text, binary=False):
        p = os.path.join(self.tmp.name, name)
        with open(p, "wb" if binary else "w") as f:
            f.write(text)
        return p

    def glass(self):
        return (theme.THEMES / "glass.css").read_text(encoding="utf-8")

    def test_by_name(self):
        t = theme.load("ice", no_errors)
        self.assertEqual((t.name, t.reason), ("ice", ""))
        self.assertIn("@define-color tb_led_low", t.css)

    def test_by_path(self):
        p = self.write("mine.css", GOOD)
        t = theme.load(p, no_errors)
        self.assertEqual((t.name, t.css, t.reason), (p, GOOD, ""))

    def test_missing_file(self):
        p = os.path.join(self.tmp.name, "nope.css")
        t = theme.load(p, no_errors)
        self.assertEqual((t.name, t.css), ("glass", self.glass()))
        self.assertIn("does not exist", t.reason)
        self.assertIn(p, t.reason)
        t = theme.load("nosuchtheme", no_errors)
        self.assertEqual(t.name, "glass")
        self.assertIn("nosuchtheme", t.reason)

    def test_empty_and_unreadable(self):
        t = theme.load(self.write("e.css", "  \n"), no_errors)
        self.assertEqual((t.name, t.css), ("glass", self.glass()))
        self.assertIn("empty", t.reason)
        t = theme.load(self.write("b.css", b"\xff\xfe\x00", binary=True), no_errors)
        self.assertEqual(t.name, "glass")
        self.assertIn("not UTF-8", t.reason)
        t = theme.load(self.tmp.name + "/", no_errors)   # a directory
        self.assertEqual(t.name, "glass")
        self.assertTrue(t.reason)

    def test_missing_colours(self):
        css = colours([n for n in theme.REQUIRED if n not in ("tb_rec", "tb_grad3")])
        t = theme.load(self.write("m.css", css), no_errors)
        self.assertEqual(t.name, "glass")
        self.assertIn("tb_rec", t.reason)
        self.assertIn("tb_grad3", t.reason)
        # a colour named only in a comment does not count
        t = theme.load(self.write("c.css", GOOD.replace("@define-color tb_rec", "/* @define-color tb_rec */ x")),
                       no_errors)
        self.assertIn("tb_rec", t.reason)
        # the flat look needs all its colours once it defines one
        t = theme.load(self.write("f.css", GOOD + colours(["tb_led_low"])), no_errors)
        self.assertEqual(t.name, "glass")
        self.assertIn("tb_led_high", t.reason)
        t = theme.load(self.write("g.css", GOOD + colours(theme.FLAT)), no_errors)
        self.assertEqual(t.reason, "")

    def test_parser_errors(self):
        t = theme.load(self.write("p.css", GOOD), lambda _c: ["line 3:1-2: Expected a valid selector", "x"])
        self.assertEqual((t.name, t.css), ("glass", self.glass()))
        self.assertIn("does not parse: line 3:1-2: Expected a valid selector (and 1 more)", t.reason)

    def test_damaged_default(self):
        t = theme.load("glass", lambda _c: ["broken"])
        self.assertEqual(t.name, "glass")
        self.assertIn("damaged", t.reason)
        self.assertNotIn("unstyled", t.reason)
        saved = theme.THEMES
        try:
            theme.THEMES = theme.Path(self.tmp.name)   # no glass.css there
            t = theme.load("glass", no_errors)
        finally:
            theme.THEMES = saved
        self.assertEqual(t.css, "")
        self.assertIn("the window runs unstyled", t.reason)


class ShippedTest(unittest.TestCase):
    def test_colours(self):
        for name in ("glass", "ice"):
            css = (theme.THEMES / f"{name}.css").read_text(encoding="utf-8")
            self.assertEqual(theme.problem(css, no_errors), "", name)
        self.assertFalse(theme.defined((theme.THEMES / "glass.css").read_text()) & set(theme.FLAT))
        self.assertTrue(set(theme.FLAT) <= theme.defined((theme.THEMES / "ice.css").read_text()))

    def test_glass_palette(self):
        """the terminal UI's palette (spec)"""
        css = (theme.THEMES / "glass.css").read_text()
        for line in ("tb_grad0 #280a46", "tb_grad1 #6e28c8", "tb_grad2 #be46e6", "tb_grad3 #ff6ec8",
                     "tb_grad4 #78dcff", "tb_dim #463c64", "tb_text #c8bee6", "tb_accent #be78ff",
                     "tb_rec #ff4a36", "tb_heard #6f8fc4"):
            self.assertIn(f"@define-color {line};", css)


DRAWN = ("widgets.py", "window.py", "logo.py", "logowidget.py", "respanel.py", "resources.py")


class LogoColoursTest(unittest.TestCase):
    """the cassette's colours: the theme's own when it has them, else the gradient"""

    def test_fallback(self):
        have = {"tb_grad2": (0.1, 0.2, 0.3, 1.0), "tb_head": (1.0, 1.0, 1.0, 1.0), "tb_grad0": (0.0, 0.0, 0.1, 1.0)}
        self.assertEqual(theme.logo_colour("tb_logo2", have), (0.1, 0.2, 0.3, 1.0))
        self.assertEqual(theme.logo_colour("tb_logo_light", have), (1.0, 1.0, 1.0, 1.0))
        self.assertEqual(theme.logo_colour("tb_logo_window", have), (0.0, 0.0, 0.1, 1.0))
        self.assertEqual(theme.logo_colour("tb_logo4", have), (0.0, 0.0, 0.0, 0.0))   # nothing: transparent

    def test_own(self):
        have = {"tb_logo2": (0.5, 0.5, 0.5, 1.0), "tb_grad2": (0.1, 0.2, 0.3, 1.0)}
        self.assertEqual(theme.logo_colour("tb_logo2", have), (0.5, 0.5, 0.5, 1.0))

    def test_shipped(self):
        """ice has its own cassette (navy, grey bevel); glass uses the gradient with its own window colour"""
        ice = theme.defined((theme.THEMES / "ice.css").read_text())
        self.assertTrue(set(theme.LOGO) <= ice)
        glass = theme.defined((theme.THEMES / "glass.css").read_text())
        self.assertIn("tb_logo_window", glass)
        self.assertIn("tb_logo_light", glass)
        for name in theme.LOGO:
            self.assertIn(theme.LOGO_FALLBACK[name], theme.REQUIRED)


class SourcesTest(unittest.TestCase):
    """the drawn widgets and the window take every colour from the theme"""

    def source(self, name):
        with open(os.path.join(os.path.dirname(theme.__file__), name), encoding="utf-8") as f:
            return f.read()

    def test_no_colour_literals(self):
        import re
        for name in DRAWN:
            src = self.source(name)
            self.assertEqual(re.findall(r"#[0-9a-fA-F]{3,8}\b", src), [], name)
            self.assertEqual(re.findall(r"\brgba?\(", src), [], name)
            self.assertEqual(re.findall(r"\.parse\(", src), [], name)

    def test_names_declared(self):
        import re
        known = set(theme.REQUIRED + theme.FLAT + theme.LOGO)
        used = [u for name in DRAWN for u in re.findall(r"(tb_[a-z0-9_]*)(\{?)", self.source(name))]
        self.assertTrue(used)
        for token, brace in used:
            if brace or token.endswith("_"):   # an f-string's prefix: tb_led_{zone}, tb_grad{i}
                self.assertTrue(any(k.startswith(token) for k in known), token)
            else:
                self.assertIn(token, known)


class GtkParseTest(unittest.TestCase):
    """GTK's own parser (no display needed for a CssProvider)"""

    @classmethod
    def setUpClass(cls):
        try:
            import gi
            gi.require_version("Gtk", "4.0")
            from gi.repository import GLib
        except (ImportError, ValueError):
            raise unittest.SkipTest("PyGObject with GTK 4 is not installed") from None
        # without a display GTK complains once about the icon theme (-gtk-icontheme): not this test's business
        GLib.log_set_handler("Gtk", GLib.LogLevelFlags.LEVEL_CRITICAL, lambda *_a: None)

    def test_shipped_parse(self):
        for name in ("glass", "ice"):
            self.assertEqual(theme.gtk_errors((theme.THEMES / f"{name}.css").read_text()), [], name)

    def test_broken(self):
        errs = theme.gtk_errors(GOOD + "window { colour: red; }\n}}} nonsense {")
        self.assertGreaterEqual(len(errs), 2)
        self.assertIn("No property named", errs[0])
        self.assertTrue(errs[0].startswith("line "))
        with tempfile.NamedTemporaryFile("w", suffix=".css") as f:
            f.write(GOOD + "window { colour: red; }\n")
            f.flush()
            t = theme.load(f.name, theme.gtk_errors)
        self.assertEqual(t.name, "glass")
        self.assertIn("does not parse", t.reason)

    def test_warnings_are_not_errors(self):
        self.assertEqual(theme.gtk_errors(GOOD + "window { color: red; "), [])   # unterminated block: a warning


class ColourTest(unittest.TestCase):
    def test_mix(self):
        self.assertEqual(theme.mix((0, 0, 0, 1), (1, 1, 1, 0), 0.5), (0.5, 0.5, 0.5, 0.5))
        self.assertEqual(theme.mix((0, 0, 0, 1), (1, 1, 1, 1), 7), (1, 1, 1, 1))

    def test_grad(self):
        stops = [(0, 0, 0, 1), (1, 0, 0, 1), (1, 1, 0, 1)]
        self.assertEqual(theme.grad(stops, 0), (0, 0, 0, 1))
        self.assertEqual(theme.grad(stops, 0.25), (0.5, 0, 0, 1))
        self.assertEqual(theme.grad(stops, 1), (1, 1, 0, 1))
        self.assertEqual(theme.grad(stops, 2), (1, 1, 0, 1))
        self.assertEqual(theme.grad(stops[:1], 0.3), stops[0])


class ArgsTest(unittest.TestCase):
    def test_parse(self):
        self.assertEqual(entry.parse([]), "")
        self.assertEqual(entry.parse(["--theme", "ice"]), "ice")
        self.assertEqual(entry.parse(["--theme=/x/y.css"]), "/x/y.css")
        for bad in (["--theme"], ["--theme="], ["--theme", ""], ["ice"], ["--theme", "ice", "x"], ["-h"]):
            self.assertIsNone(entry.parse(bad), bad)

    def test_usage(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(entry.main(["--nope"]), 2)
        self.assertIn("--theme", err.getvalue())

    def test_help_asks_only(self):
        """--help prints the usage and leaves before GTK: exit 0, nothing opened"""
        for args in (["--help"], ["-h"], ["--theme", "ice", "--help"]):
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(entry.main(args), 0)
            self.assertIn("usage: tapebox gui", out.getvalue())


if __name__ == "__main__":
    unittest.main()
