"""The window's line to the engine (projects/tapebox).

  Link(prog, on_message, on_link)
    .start()             ask `prog ping` (which starts the engine when none runs), then connect and watch
    .send(*words)        one request line; False while there is no engine
    .close()

  on_message(kind, what)   "re" + State: the answer to a request (State.what names it);
                           "state" + State: something changed; "lv" + Levels: the levels, 25 a second
  on_link(up, why)         the line came up, or went down (why: what the program said, may be empty)

A line that goes down (the engine left, or let us go because we did not read) is tried again, slower
each time. Everything runs on the GLib main loop; nothing here blocks longer than a local connect.
"""
from __future__ import annotations

import socket
from typing import Any, Callable

from gi.repository import Gio, GLib

from . import model

RETRY_MS = (400, 1000, 2000, 4000)


class Link:
    def __init__(self, prog: str, on_message: Callable[[str, model.State | model.Levels], None],
                 on_link: Callable[[bool, str], None]) -> None:
        self.prog = prog
        self.on_message = on_message
        self.on_link = on_link
        self.sock: socket.socket | None = None
        self.in_watch = 0
        self.out_watch = 0
        self.retry = 0
        self.inbuf = b""
        self.outbuf = b""
        self.tries = 0
        self.starting = False
        self.closed = False

    @property
    def up(self) -> bool:
        return self.sock is not None

    def start(self) -> None:
        if self.closed or self.starting or self.sock is not None:
            return
        self.starting = True
        try:
            proc = Gio.Subprocess.new([self.prog, "ping"],
                                      Gio.SubprocessFlags.STDOUT_PIPE | Gio.SubprocessFlags.STDERR_MERGE)
        except GLib.Error as e:
            self.starting = False
            self._down(f"cannot run {self.prog}: {e.message}")
            return
        proc.communicate_utf8_async(None, None, self._pinged)

    def _pinged(self, proc: Any, res: Any) -> None:
        self.starting = False
        if self.closed:
            return
        try:
            _ok, out, _err = proc.communicate_utf8_finish(res)
        except GLib.Error as e:
            self._down(e.message)
            return
        if not proc.get_if_exited() or proc.get_exit_status() != 0:
            lines = [ln.strip() for ln in (out or "").splitlines() if ln.strip()]
            why = lines[-1] if lines else "the engine did not start"
            self._down(why[len("tapebox: "):] if why.startswith("tapebox: ") else why)
            return
        self._connect()

    def _connect(self) -> None:
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM | socket.SOCK_CLOEXEC)
        try:
            sock.settimeout(1.0)
            sock.connect(model.socket_path())
            sock.setblocking(False)
        except OSError as e:
            sock.close()
            self._down(f"no engine: {e.strerror or e}")
            return
        self.sock = sock
        self.inbuf = self.outbuf = b""
        self.in_watch = GLib.io_add_watch(sock.fileno(), GLib.PRIORITY_DEFAULT,
                                          GLib.IOCondition.IN | GLib.IOCondition.HUP | GLib.IOCondition.ERR,
                                          self._readable)
        self.tries = 0
        self.on_link(True, "")
        self.send("watch")

    def _readable(self, _fd: int, cond: Any) -> bool:
        sock = self.sock
        if sock is None:
            return False
        gone = False
        if cond & GLib.IOCondition.IN:
            while True:
                try:
                    data = sock.recv(65536)
                except BlockingIOError:
                    break
                except InterruptedError:
                    continue
                except OSError:
                    gone = True
                    break
                if not data:
                    gone = True
                    break
                self.inbuf += data
        elif cond & (GLib.IOCondition.HUP | GLib.IOCondition.ERR):
            gone = True
        *lines, self.inbuf = self.inbuf.split(b"\n")
        for raw in lines:
            kind, what = model.parse(raw.decode("utf-8", "replace"))
            if what is not None:
                self.on_message(kind, what)
            if self.sock is not sock:   # a handler closed the line
                return False
        if len(self.inbuf) > (1 << 20):
            gone = True                 # megabytes without a line break: not our engine
        if gone:
            self.in_watch = 0           # this source ends with the False below
            self._down("")
            return False
        return True

    def send(self, *words: str) -> bool:
        if self.sock is None:
            return False
        self.outbuf += model.request(*words)
        self._flush()
        return self.sock is not None

    def _flush(self) -> None:
        sock = self.sock
        while sock is not None and self.outbuf:
            try:
                n = sock.send(self.outbuf)
            except BlockingIOError:
                if not self.out_watch:
                    self.out_watch = GLib.io_add_watch(sock.fileno(), GLib.PRIORITY_DEFAULT, GLib.IOCondition.OUT,
                                                       self._writable)
                return
            except InterruptedError:
                continue
            except OSError:
                self._down("")
                return
            self.outbuf = self.outbuf[n:]

    def _writable(self, _fd: int, _cond: Any) -> bool:
        self.out_watch = 0
        self._flush()
        return False

    def _drop(self) -> None:
        for name in ("in_watch", "out_watch", "retry"):
            src = getattr(self, name)
            if src:
                GLib.source_remove(src)
                setattr(self, name, 0)
        if self.sock is not None:
            self.sock.close()
            self.sock = None
        self.inbuf = self.outbuf = b""

    def _down(self, why: str) -> None:
        self._drop()
        if self.closed:
            return
        self.on_link(False, why)
        delay = RETRY_MS[min(self.tries, len(RETRY_MS) - 1)]
        self.tries += 1
        self.retry = GLib.timeout_add(delay, self._again)

    def _again(self) -> bool:
        self.retry = 0
        self.start()
        return False

    def close(self) -> None:
        self.closed = True
        self._drop()
