"""Start a program detached from the window: a Gio.Subprocess in a session of its own (`setsid -w`), whose
environment has no PYTHONPATH (the window's package path must not leak into the programs it opens)."""
from gi.repository import Gio


def spawn(argv: list[str]) -> Gio.Subprocess:
    """start argv (raises GLib.Error when it cannot be started)"""
    launcher = Gio.SubprocessLauncher.new(Gio.SubprocessFlags.NONE)
    launcher.unsetenv("PYTHONPATH")
    return launcher.spawnv(["setsid", "-w", "--", *argv])
