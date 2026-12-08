"""Playing a recording back (GStreamer playbin, sound only).

  Player(on_change, on_error)
    .load(path, seconds)    choose the file (stops what plays); seconds: its length when known
    .play() / .pause() / .toggle() / .stop()
    .seek(fraction)         also while stopped: the next play starts there
    .where()                (position, length) in seconds
    .state                  "stopped" | "playing" | "paused"
    .close()

TAPEBOX_GUI_AUDIO_SINK (tests): a GStreamer sink description instead of the sound card
("fakesink sync=true": plays in real time into nothing).

What plays here must not end up in a new recording (nor show up as an app in the mixer): the stream carries
the property tapebox.ignore, which the recorder's engine leaves out.
"""
from __future__ import annotations

import os
from typing import Any, Callable

import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gio, GLib, Gst  # noqa: E402

Gst.init(None)
NS = 1_000_000_000.0     # Gst.SECOND


STREAM_PROPERTIES = "props,tapebox.ignore=(string)true,media.role=(string)Music"


def own_sink() -> Any:
    """the sound output marked as the recorder's own; None: the default one (then it is one more app)"""
    sink = Gst.ElementFactory.make("pulsesink", None)
    if sink is None:
        return None
    props = Gst.Structure.new_from_string(STREAM_PROPERTIES)
    if props is None:
        return None
    sink.set_property("client-name", "Tapebox")
    sink.set_property("stream-properties", props)
    return sink


class Player:
    def __init__(self, on_change: Callable[[], None], on_error: Callable[[str], None]) -> None:
        self.on_change = on_change
        self.on_error = on_error
        self.path = ""
        self.seconds = 0.0
        self.state = "stopped"
        self.start_at: float | None = None    # a fraction to jump to once the file is open
        self.rest_at = 0.0                    # the fraction shown while stopped
        self.bin: Any = Gst.ElementFactory.make("playbin", None)
        if self.bin is None:
            return
        self.bin.set_property("video-sink", Gst.ElementFactory.make("fakesink", None))   # never a picture window
        sink = os.environ.get("TAPEBOX_GUI_AUDIO_SINK", "")
        if sink:
            try:
                self.bin.set_property("audio-sink", Gst.parse_bin_from_description(sink, True))
            except GLib.Error as e:
                on_error(f"Sound output: {e.message}")
        else:
            out = own_sink()
            if out is not None:
                self.bin.set_property("audio-sink", out)
        bus = self.bin.get_bus()
        bus.add_signal_watch()
        bus.connect("message::eos", self._on_eos)
        bus.connect("message::error", self._on_error)
        bus.connect("message::async-done", self._on_ready)

    def load(self, path: str, seconds: float = 0.0) -> None:
        if path == self.path:
            if seconds > 0:
                self.seconds = seconds
            return
        self._halt()
        self.path, self.seconds = path, seconds
        self.rest_at = 0.0
        self.on_change()

    def play(self) -> None:
        if self.bin is None:
            self.on_error("Playing needs GStreamer's playbin, which is not installed.")
            return
        if not self.path:
            return
        if self.state == "stopped":
            self.bin.set_property("uri", Gio.File.new_for_path(self.path).get_uri())
            self.start_at = self.rest_at if 0.0 < self.rest_at < 0.999 else None
        self.bin.set_state(Gst.State.PLAYING)
        self.state = "playing"
        self.on_change()

    def pause(self) -> None:
        if self.bin is not None and self.state == "playing":
            self.bin.set_state(Gst.State.PAUSED)
            self.state = "paused"
            self.on_change()

    def toggle(self) -> None:
        if self.state == "playing":
            self.pause()
        else:
            self.play()

    def stop(self) -> None:
        if self.state != "stopped" or self.rest_at:
            self._halt()
            self.on_change()

    def _halt(self) -> None:
        if self.bin is not None:
            self.bin.set_state(Gst.State.NULL)
        self.state = "stopped"
        self.start_at = None
        self.rest_at = 0.0

    def length(self) -> float:
        if self.bin is not None and self.state != "stopped":
            ok, ns = self.bin.query_duration(Gst.Format.TIME)
            if ok and ns > 0:
                return float(ns) / NS
        return self.seconds

    def where(self) -> tuple[float, float]:
        length = self.length()
        if self.bin is not None and self.state != "stopped":
            if self.start_at is not None:
                return self.start_at * length, length
            ok, ns = self.bin.query_position(Gst.Format.TIME)
            if ok and ns >= 0:
                pos = float(ns) / NS
                return (min(pos, length) if length > 0 else pos), length
        return self.rest_at * length, length

    def seek(self, fraction: float) -> None:
        fraction = min(1.0, max(0.0, fraction))
        if self.bin is None or self.state == "stopped":
            self.rest_at = fraction
            self.on_change()
            return
        length = self.length()
        if length <= 0:
            self.start_at = fraction      # not open yet: jump once it is
            return
        self.bin.seek_simple(Gst.Format.TIME, Gst.SeekFlags.FLUSH, int(fraction * length * NS))

    def _on_ready(self, _bus: Any, _msg: Any) -> None:
        if self.start_at is not None and self.state != "stopped":
            fraction, self.start_at = self.start_at, None
            length = self.length()
            if length > 0:
                self.bin.seek_simple(Gst.Format.TIME, Gst.SeekFlags.FLUSH, int(fraction * length * NS))

    def _on_eos(self, _bus: Any, _msg: Any) -> None:
        self._halt()
        self.on_change()

    def _on_error(self, _bus: Any, msg: Any) -> None:
        err, _debug = msg.parse_error()
        self._halt()
        self.on_error(f"Cannot play {os.path.basename(self.path)}: {err.message}")
        self.on_change()

    def close(self) -> None:
        if self.bin is not None:
            self.bin.get_bus().remove_signal_watch()
            self.bin.set_state(Gst.State.NULL)
            self.bin = None
        self.state = "stopped"
