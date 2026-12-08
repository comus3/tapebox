"""The numbers of the resource panel, by the terminal UI's rules (src/uires.c): CPU and memory of the engine,
of this window and of the transcriber (from the text of /proc/<pid>/stat and /proc/<pid>/statm), the rate the
recording grows on disk, how long the free space lasts.

  Proc            one process: proc_feed(p, pid, ok, ticks, rss, now, clk_tck) once a second; p.cpu (% of one
                  core over the last second), p.rss (bytes, -1 unknown), p.hist (the last minute of cpu)
  Disk            the file being written: disk_feed(d, writing, paused, size, now). The rate is the average over
                  the whole recording and counts only after 3 s and 16 KB (a header or a buffering encoder at
                  the start must not read as "a zero rate, days left"); paused, nothing is counted and the rate
                  stays; a file that shrank is the next recording, measured afresh.
  bps(d, ...)     the rate to count the free space with: the measured one, else what the format usually writes
  disk_text(...)  the disk row: "writing 160 KB/s · 812 GB free · 14 h 3 min left", "paused · ...",
                  "writing · ... · ~9 h left" (an estimate, the first seconds), "812 GB free · 40 h of flac"
  scribe_pid()    the transcriber's pid from RUN_DIR/scribe.json, trusted only when /proc/<pid>/comm says
                  tapebox-scribe (one killed for memory leaves its pid behind, someone else's by now)

Pure but for read_proc() and scribe_pid(), which read /proc (another root for the tests).
"""
from __future__ import annotations

import os
from collections import deque
from dataclasses import dataclass, field
from typing import Any, Callable

HIST = 60                 # samples a sparkline shows: a minute at one a second
WARMUP_S = 3.0
WARMUP_BYTES = 16384
SCRIBE_COMM = "tapebox-scribe"
PAGE = max(1, os.sysconf("SC_PAGE_SIZE")) if hasattr(os, "sysconf") else 4096


def _ring() -> deque[float]:
    return deque(maxlen=HIST)


@dataclass
class Proc:
    pid: int = 0              # 0: no process
    alive: bool = False       # the last look found it
    have: bool = False        # a first sample is there (the CPU share needs two)
    ticks: int = 0            # user + system time at the last sample, clock ticks
    at: float = 0.0
    cpu: float = 0.0          # percent of one core over the last interval
    rss: int = -1             # resident bytes, -1 unknown
    hist: deque[float] = field(default_factory=_ring)


@dataclass
class Disk:
    writing: bool = False
    paused: bool = False
    size: int = 0             # at the last sample
    size_at: float = 0.0
    grown: int = 0            # bytes it grew while recording (not paused)
    active: float = 0.0       # seconds of that
    bps: float = 0.0          # grown / active once that means something; 0: not yet
    hist: deque[float] = field(default_factory=_ring)   # bytes a second per sample while recording


def stat_ticks(text: str) -> int | None:
    """utime + stime from the text of /proc/<pid>/stat (the name in parentheses may hold anything: it ends at
    the last ')')"""
    end = text.rfind(")")
    if end < 0:
        return None
    fields = text[end + 1:].split()
    if len(fields) < 13:      # state .. cmajflt, then utime and stime
        return None
    try:
        ut, st = int(fields[11]), int(fields[12])
    except ValueError:
        return None
    return ut + st if ut >= 0 and st >= 0 else None


def statm_pages(text: str) -> int | None:
    """the resident set from the text of /proc/<pid>/statm, in pages"""
    fields = text.split()
    if len(fields) < 2:
        return None
    try:
        rss = int(fields[1])
    except ValueError:
        return None
    return rss if 0 <= rss <= 1 << 50 else None


def proc_feed(p: Proc, pid: int, ok: bool, ticks: int, rss: int, now: float, clk_tck: int) -> None:
    """one look at a process: ok = its files could be read (ticks and rss are then valid); a new pid starts
    afresh"""
    if pid != p.pid:
        p.pid, p.alive, p.have, p.ticks, p.at, p.cpu, p.rss = pid, False, False, 0, 0.0, 0.0, -1
        p.hist = _ring()
    if pid <= 0 or not ok:
        p.alive = p.have = False
        p.cpu, p.rss = 0.0, -1
        return
    p.alive = True
    p.rss = rss
    if p.have:
        dt = now - p.at
        if dt > 0.0 and ticks >= p.ticks and clk_tck > 0:
            p.cpu = min(1e5, (ticks - p.ticks) / clk_tck / dt * 100.0)
            p.hist.append(p.cpu)
        else:
            p.cpu = 0.0   # the clock stood still or the count went back: no share this time
    p.have = True
    p.ticks = ticks
    p.at = now


def disk_feed(d: Disk, writing: bool, paused: bool, size: int, now: float) -> None:
    """one look at the recording: writing = a file is being written and size is its size now"""
    if not writing:
        d.writing = d.paused = False
        d.bps = 0.0
        return
    if not d.writing or size < d.size:   # a new file: measure from here
        d.writing, d.paused = True, paused
        d.size, d.size_at = size, now
        d.grown, d.active, d.bps = 0, 0.0, 0.0
        return
    dt = now - d.size_at
    if not dt > 0.0:
        return
    resumed = d.paused and not paused
    d.paused = paused
    if resumed:   # the interval spans the pause: it is not recording time, count from here
        d.size, d.size_at = size, now
        return
    if not paused:   # the time since the last look counts as recording when it is recording now
        d.grown += size - d.size
        d.active += dt
        d.hist.append((size - d.size) / dt)
        if d.active >= WARMUP_S and d.grown >= WARMUP_BYTES:
            d.bps = d.grown / d.active
    d.size, d.size_at = size, now


def measured(d: Disk) -> bool:
    return d.writing and d.bps > 0.0


def typical_bps(fmt: str, rate: int, stems: bool) -> float:
    """what a format usually writes, bytes a second, for a stereo mix at rate Hz (channel files: three more)"""
    hz = float(rate) if rate > 0 else 48000.0
    if fmt == "wav":
        per = hz * 2.0 * 2.0          # 16-bit stereo, raw
    elif fmt == "opus":
        per = 12000.0                 # about 48 kbit/s a channel
    elif fmt == "mp3":
        per = 24000.0                 # high VBR, about 192 kbit/s
    else:
        per = 125000.0 * hz / 48000.0  # flac: about 1 Mbit/s for speech and music
    return per * 4.0 if stems else per


def bps(d: Disk, fmt: str, rate: int, stems: bool) -> float:
    return d.bps if measured(d) else typical_bps(fmt, rate, stems)


def time_left(free: int, rate: float) -> float:
    """seconds the free space lasts at rate bytes a second; -1 unknown"""
    if free < 0 or not rate > 0.0:
        return -1.0
    return free / rate


def duration_text(s: float) -> str:
    """ "45 min", "3 h 12 min" (under 48 h), "9 days" (under a year), "over a year", "?" """
    if not s >= 0.0:
        return "?"
    if s >= 365 * 86400:
        return "over a year"
    if s >= 48 * 3600:   # days, not "123 h": always 2 or more
        return f"{int(s / 86400)} days"
    if s >= 3600:
        m = int(s / 60)
        return f"{m // 60} h {m % 60} min"
    return f"{int(s / 60)} min"


def disk_text(d: Disk, state: str, free: int, fmt: str, rate: int, stems: bool,
              size_text: Callable[[int], str]) -> tuple[str, bool]:
    """(the disk row, live: a recording is being written); size_text(bytes) -> "812 GB" """
    left = duration_text(time_left(free, bps(d, fmt, rate, stems)))
    freet = size_text(free) if free >= 0 else "?"
    live = state != "idle" and d.writing
    if live and state == "paused":   # nothing grows: the time left stays as it was
        return f"paused · {freet} free · {left} left", True
    if live and measured(d):
        return f"writing {size_text(int(d.bps))}/s · {freet} free · {left} left", True
    if live:   # the first seconds: the format's usual rate, said as an estimate
        return f"writing · {freet} free · ~{left} left", True
    return f"{freet} free · {left} of {fmt or 'sound'}", False


def stream_text(rate: int, fmt: str, stems: bool) -> str:
    """the rest of the stream row, after "dropped N" """
    parts = [f"{rate / 1000:g} kHz"] if rate > 0 else []
    parts.append((fmt or "?") + (" + channel files" if stems else ""))
    return " · ".join(parts)


def read_proc(pid: int, root: str = "/proc") -> tuple[bool, int, int]:
    """(ok, ticks, rss bytes) of a process from its stat and statm"""
    if pid <= 0:
        return False, 0, -1
    try:
        with open(f"{root}/{pid}/stat", encoding="utf-8", errors="replace") as f:
            ticks = stat_ticks(f.read(4096))
        with open(f"{root}/{pid}/statm", encoding="utf-8", errors="replace") as f:
            pages = statm_pages(f.read(4096))
    except (OSError, ValueError):
        return False, 0, -1
    if ticks is None or pages is None:
        return False, 0, -1
    return True, ticks, pages * PAGE


def scribe_pid(status: dict[str, Any] | None, root: str = "/proc") -> int:
    """the transcriber's pid from what RUN_DIR/scribe.json says, when that process is a transcriber; else 0"""
    if not status:
        return 0
    try:
        pid = int(status.get("pid", 0))
    except (TypeError, ValueError):
        return 0
    if not 1 < pid < 1 << 30:
        return 0
    try:
        with open(f"{root}/{pid}/comm", encoding="utf-8", errors="replace") as f:
            comm = f.read(64).strip()
    except OSError:
        return 0
    return pid if comm == SCRIBE_COMM else 0
