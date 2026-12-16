"""Tapebox's window, the part without GTK: what the engine says (parse), what the window asks, the
fader and meter laws, the meters' fall and peak hold, the list of recordings, the texts.

The engine (projects/tapebox) answers and reports in JSON lines: State is one of them read safely
(anything missing or of the wrong type gets a default, nothing here raises on a strange line).
"""
from __future__ import annotations

import json
import math
import os
import pwd
import stat
import time
from dataclasses import dataclass, field
from typing import Any, Callable

CHANNELS = ("mic", "call", "other")
TITLES = {"mic": "Microphone", "call": "Call", "other": "Other sounds", "master": "Recording"}
VOL_MIN, VOL_MAX = -60.0, 12.0
DB_FLOOR = -120.0
EXTENSIONS = (".flac", ".wav", ".opus", ".mp3", ".ogg")
STEM_TAGS = tuple(f" ({TITLES[c]})" for c in CHANNELS)
TRANSCRIPT_JSON = ".transcript.json"
TRANSCRIPT_ENDS = (TRANSCRIPT_JSON, ".transcript.txt")
FORMAT_NAMES = {"flac": "FLAC (lossless)", "wav": "WAV (lossless, big)", "opus": "Opus (small)", "mp3": "MP3 (plays anywhere)"}


def _s(d: dict[str, Any], key: str, default: str = "") -> str:
    v = d.get(key)
    return v if isinstance(v, str) else default


def _f(d: dict[str, Any], key: str, default: float = 0.0) -> float:
    v = d.get(key)
    return float(v) if isinstance(v, (int, float)) and not isinstance(v, bool) else default


def _pid(d: dict[str, Any]) -> int:
    """a process id, 0 when there is none that makes sense"""
    v = _f(d, "pid")
    return int(v) if 1 < v < 1 << 30 else 0


def _b(d: dict[str, Any], key: str, default: bool = False) -> bool:
    v = d.get(key)
    return v if isinstance(v, bool) else default


def _d(d: dict[str, Any], key: str) -> dict[str, Any]:
    v = d.get(key)
    return v if isinstance(v, dict) else {}


def _l(d: dict[str, Any], key: str) -> list[Any]:
    v = d.get(key)
    return v if isinstance(v, list) else []


@dataclass(frozen=True)
class Source:
    name: str
    label: str
    default: bool = False


@dataclass(frozen=True)
class App:
    id: str
    label: str
    channel: str = "other"
    on_mic: bool = False
    pinned: bool = False
    streams: int = 0


@dataclass(frozen=True)
class Channel:
    volume: float = 0.0
    mute: bool = False
    feeding: int = 0


@dataclass(frozen=True)
class State:
    """one answer or state event of the engine"""
    what: str = ""                # the request this answers ("start", "set", ...); "state" for an event
    ok: bool = True               # False: the request was refused
    msg: str = ""
    state: str = "idle"           # idle | recording | paused
    file: str = ""
    last: str = ""
    seconds: float = 0.0
    rate: int = 0
    dropped: int = 0
    pid: int = 0                  # the engine's process
    error: str = ""
    format: str = "flac"
    formats: tuple[str, ...] = ("flac",)
    stems: bool = False
    folder: str = ""
    limiter: bool = True
    master: float = 0.0
    channels: dict[str, Channel] = field(default_factory=lambda: {c: Channel() for c in CHANNELS})
    mic_source: str = "default"   # the setting: default | none | a node name
    mic_name: str = ""            # the node in use
    mic_label: str = ""
    mic_present: bool = False
    call_auto: bool = True
    sources: tuple[Source, ...] = ()
    apps: tuple[App, ...] = ()
    transcribe: bool = False      # each finished recording is written down
    language: str = "auto"        # the language spoken in them

    @property
    def recording(self) -> bool:
        return self.state != "idle"


def parse(line: str) -> tuple[str, State | Levels | None]:
    """("re", State) an answer, ("state", State) a state event, ("lv", Levels) levels, ("", None) junk"""
    try:
        d = json.loads(line)
    except ValueError:
        return "", None
    if not isinstance(d, dict):
        return "", None
    if d.get("ev") == "lv":
        def pair(key: str) -> tuple[float, float]:
            v = d.get(key)
            if isinstance(v, list) and len(v) == 2 and all(isinstance(x, (int, float)) and not isinstance(x, bool) for x in v):
                return float(v[0]), float(v[1])
            return DB_FLOOR, DB_FLOOR
        return "lv", Levels({c: pair(c) for c in CHANNELS}, pair("out"), _f(d, "gr"), _f(d, "t"))
    kind = "re" if "re" in d else "state" if d.get("ev") == "state" else ""
    if not kind:
        return "", None
    chans = {}
    for c in CHANNELS:
        cd = _d(d, c)
        chans[c] = Channel(_f(cd, "volume"), _b(cd, "mute"), int(_f(cd, "feeding")))
    mic = _d(d, "mic")
    sources = tuple(Source(_s(x, "name"), _s(x, "label") or _s(x, "name"), _b(x, "default"))
                    for x in _l(d, "sources") if isinstance(x, dict) and _s(x, "name"))
    apps = tuple(App(_s(x, "id"), _s(x, "label") or _s(x, "id"), _s(x, "channel", "other"), _b(x, "on_mic"),
                     _b(x, "pinned"), int(_f(x, "streams")))
                 for x in _l(d, "apps") if isinstance(x, dict) and _s(x, "id"))
    formats = tuple(x for x in _l(d, "formats") if isinstance(x, str)) or ("flac",)
    return kind, State(what=_s(d, "re") if kind == "re" else "state", ok=_b(d, "ok", True), msg=_s(d, "msg"), state=_s(d, "state", "idle"), file=_s(d, "file"),
                       last=_s(d, "last"), seconds=_f(d, "seconds"), rate=int(_f(d, "rate")),
                       dropped=int(_f(d, "dropped")), pid=_pid(d), error=_s(d, "error"), format=_s(d, "format", "flac"),
                       formats=formats, stems=_b(d, "stems"), folder=_s(d, "folder"), limiter=_b(d, "limiter", True),
                       master=_f(d, "master"), channels=chans, mic_source=_s(mic, "source", "default"),
                       mic_name=_s(mic, "name"), mic_label=_s(mic, "label"), mic_present=_b(mic, "present"),
                       call_auto=_b(_d(d, "call"), "auto", True), sources=sources, apps=apps,
                       transcribe=_b(d, "transcribe"), language=_s(d, "language", "auto") or "auto")


@dataclass(frozen=True)
class Levels:
    """peaks in dBFS: the inputs before their faders, the file's two sides, the limiter's gain, the time"""
    inputs: dict[str, tuple[float, float]]
    out: tuple[float, float]
    reduction: float
    seconds: float


# ---------------------------------------------------------------- faders and meters

# A fader's travel (0 bottom .. 1 top): the bottom tenth runs from off up to -40 dB, then to 0 dB at three
# quarters (where the hand rests), the top quarter is the 12 dB of boost.
_KNEE_LOW, _KNEE_UNITY = 0.10, 0.75


def fader_to_db(pos: float) -> float:
    pos = min(1.0, max(0.0, pos))
    if pos <= 0.005:
        return VOL_MIN
    if pos < _KNEE_LOW:
        return VOL_MIN + (pos / _KNEE_LOW) * (-40.0 - VOL_MIN)
    if pos < _KNEE_UNITY:
        return -40.0 + (pos - _KNEE_LOW) / (_KNEE_UNITY - _KNEE_LOW) * 40.0
    return (pos - _KNEE_UNITY) / (1.0 - _KNEE_UNITY) * VOL_MAX


def db_to_fader(db: float) -> float:
    db = min(VOL_MAX, max(VOL_MIN, db))
    if db <= VOL_MIN:
        return 0.0
    if db < -40.0:
        return (db - VOL_MIN) / (-40.0 - VOL_MIN) * _KNEE_LOW
    if db < 0.0:
        return _KNEE_LOW + (db + 40.0) / 40.0 * (_KNEE_UNITY - _KNEE_LOW)
    return _KNEE_UNITY + db / VOL_MAX * (1.0 - _KNEE_UNITY)


def snap_db(db: float) -> float:
    """what a fader sends: tenths of a decibel, and 0 dB is easy to hit"""
    if abs(db) < 0.35:
        return 0.0
    return round(min(VOL_MAX, max(VOL_MIN, db)), 1)


METER_MIN = -54.0   # the bottom of a meter; its top is 0 dBFS


def meter_fill(db: float) -> float:
    """how much of a meter a level lights, 0..1: 6 dB steps are equal steps"""
    return min(1.0, max(0.0, (db - METER_MIN) / -METER_MIN))


def db_text(db: float) -> str:
    if db <= VOL_MIN:
        return "off"
    if abs(db) < 0.05:
        return "0.0 dB"
    return f"{db:+.1f} dB"


class Ballistics:
    """one meter bar: it jumps up with the sound and falls back at a steady rate; a mark stays at the
    highest point for a moment, then falls too"""
    FALL = 26.0      # dB a second
    HOLD = 1.4       # seconds the mark stays

    def __init__(self) -> None:
        self.level = DB_FLOOR
        self.mark = DB_FLOOR
        self._mark_at = 0.0
        self._at: float | None = None

    def feed(self, db: float, now: float) -> None:
        dt = 0.0 if self._at is None else max(0.0, now - self._at)
        self._at = now
        self.level = max(db, self.level - self.FALL * dt, DB_FLOOR)
        if db >= self.mark:
            self.mark, self._mark_at = db, now
        elif now - self._mark_at > self.HOLD:
            self.mark = max(self.level, self.mark - self.FALL * dt, DB_FLOOR)


class History:
    """the last `size` levels of the mix (0..1 each), for the scrolling picture; each with whether it
    went into a file"""

    def __init__(self, size: int) -> None:
        self.size = size
        self.values: list[tuple[float, bool]] = []

    def push(self, fill: float, recorded: bool) -> None:
        self.values.append((min(1.0, max(0.0, fill)), recorded))
        if len(self.values) > self.size:
            del self.values[:len(self.values) - self.size]


# ---------------------------------------------------------------- texts

def clock(seconds: float) -> str:
    t = max(0, int(seconds))
    return f"{t // 3600}:{t // 60 % 60:02d}:{t % 60:02d}"


def short_clock(seconds: float) -> str:
    t = max(0, int(round(seconds)))
    return f"{t // 3600}:{t // 60 % 60:02d}:{t % 60:02d}" if t >= 3600 else f"{t // 60}:{t % 60:02d}"


def size_text(size: int) -> str:
    if size >= 1 << 30:
        return f"{size / (1 << 30):.1f} GB"
    if size >= 1 << 20:
        return f"{size / (1 << 20):.1f} MB"
    return f"{max(1, size // 1024)} KB"


MONTHS = ("Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec")


def when_text(mtime: float, now: float | None = None) -> str:
    """when a recording was made, in English whatever the system's language (strftime's month names
    follow the locale, which GTK sets)"""
    now = time.time() if now is None else now
    day, today = time.localtime(mtime), time.localtime(now)
    hm = f"{day.tm_hour:02d}:{day.tm_min:02d}"
    if (day.tm_year, day.tm_yday) == (today.tm_year, today.tm_yday):
        return f"Today {hm}"
    yesterday = time.localtime(now - 86400)
    if (day.tm_year, day.tm_yday) == (yesterday.tm_year, yesterday.tm_yday):
        return f"Yesterday {hm}"
    date = f"{day.tm_mday:02d} {MONTHS[day.tm_mon - 1]}"
    return f"{date} {day.tm_year}" if day.tm_year != today.tm_year else f"{date} {hm}"


def state_text(st: State, connected: bool) -> str:
    if not connected:
        return "Starting..."
    if st.state == "recording":
        return "Recording"
    if st.state == "paused":
        return "Paused"
    return "Ready"


def playing_apps(st: State, channel: str) -> list[str]:
    return [a.label for a in st.apps if a.channel == channel and a.streams > 0]


MIC_ASLEEP = "Opens when you record"
MIC_ASLEEP_TIP = ("Looking at the meters does not switch the microphone on.\n"
                  "It is plugged in while you record, and while an app (a call) uses it.")


def strip_note(st: State, channel: str) -> str:
    """the line under a mixer strip: who is plugged into it right now"""
    if channel == "mic":
        if st.mic_source == "none":
            return "No microphone"
        if not st.mic_name:
            return "No default microphone"
        if not st.mic_present:
            return f"{st.mic_label} (not there)"
        # nobody has it open, and this window is not what opens it: its meter stands still, and says why
        if st.state == "idle" and st.channels["mic"].feeding == 0:
            return MIC_ASLEEP
        return st.mic_label
    if channel == "master":
        return "What goes into the file"
    names = playing_apps(st, channel)
    if names:
        return ", ".join(names)
    if channel == "call":
        return "No call right now" if st.call_auto or any(a.pinned for a in st.apps) else "No app chosen"
    return "Nothing else plays"


def format_label(name: str) -> str:
    return FORMAT_NAMES.get(name, name.upper())


def mic_choices(st: State) -> list[tuple[str, str]]:
    """(setting value, text) for the microphone list: the default first, each device, none; the device
    the setting names stays listed while it is unplugged"""
    default = next((s.label for s in st.sources if s.default), "")
    out = [("default", f"System default ({default})" if default else "System default")]
    out += [(s.name, s.label) for s in st.sources]
    if st.mic_source not in ("default", "none") and all(s.name != st.mic_source for s in st.sources):
        out.append((st.mic_source, f"{st.mic_source} (not there)"))
    out.append(("none", "None"))
    return out


def mic_label_text(st: State) -> str:
    """what the microphone control names: the device in use, as the terminal's mixer line (src/uiview_mixer.c)"""
    return st.mic_label or ("System default" if st.mic_source == "default" else "None" if st.mic_source in ("", "none")
                            else st.mic_source)


def mic_button_text(st: State) -> str:
    return f"Microphone: {mic_label_text(st)} \u25be"


MIC_SILENT_DB, MIC_SILENT_FOR = -60.0, 5.0    # as the terminal (src/ui.c): under -60 dBFS for 5 s while recording
MIC_WARNING = "The microphone hears nothing \u2014 pick another"
GONE = "That recording is gone."


class MicWatch:
    """A deaf microphone: while recording, its own level (before the fader) stays under -60 dBFS for 5 s.
    The warning stays until sound comes or the recording ends."""

    def __init__(self) -> None:
        self.quiet_since: float | None = None
        self.deaf = False

    def feed(self, recording: bool, mic_db: float, now: float) -> bool:
        if not recording or mic_db >= MIC_SILENT_DB:
            self.quiet_since, self.deaf = None, False
        else:
            if self.quiet_since is None:
                self.quiet_since = now
            if now - self.quiet_since >= MIC_SILENT_FOR:
                self.deaf = True
        return self.deaf


# ---------------------------------------------------------------- the recordings

@dataclass(frozen=True)
class Recording:
    path: str
    name: str          # without folder and extension
    ext: str           # "flac"
    size: int
    mtime: float
    tracks: tuple[str, ...] = ()   # its per-channel files (paths)
    transcript: str = ""           # its transcript (NAME.transcript.json), "" when it has none
    transcript_mtime: float = 0.0


def stem_base(name: str) -> str | None:
    """the recording a per-channel file belongs to ("Call 1 (Microphone)" -> "Call 1"), or None"""
    for tag in STEM_TAGS:
        if name.endswith(tag) and len(name) > len(tag):
            return name[:-len(tag)]
    return None


def recordings(folder: str, skip: tuple[str, ...] = ()) -> list[Recording]:
    """the sound files of the folder, newest first; per-channel files hang on their recording (and stand
    alone when it is gone); `skip`: paths left out (the file being written)"""
    found: dict[tuple[str, str], tuple[str, int, float]] = {}
    try:
        with os.scandir(folder) as it:
            for e in it:
                base, ext = os.path.splitext(e.name)
                if ext.lower() not in EXTENSIONS or e.name.startswith(".") or e.path in skip:
                    continue
                try:
                    if not e.is_file():
                        continue
                    info = e.stat()
                except OSError:
                    continue
                found[(base, ext)] = (e.path, info.st_size, info.st_mtime)
    except OSError:
        return []
    written: dict[str, tuple[str, float]] = {}
    try:
        with os.scandir(folder) as it:
            for e in it:
                if e.name.endswith(TRANSCRIPT_JSON) and not e.name.startswith("."):
                    try:
                        written[e.name[: -len(TRANSCRIPT_JSON)]] = (e.path, e.stat().st_mtime)
                    except OSError:
                        continue
    except OSError:
        pass
    tracks: dict[tuple[str, str], list[str]] = {}
    for (base, ext), (path, _size, _mtime) in found.items():
        owner = stem_base(base)
        if owner is not None and (owner, ext) in found:
            tracks.setdefault((owner, ext), []).append(path)
    hung = {p for paths in tracks.values() for p in paths}
    shared = {base for (base, _ext), (path, _s, _m) in found.items() if path not in hung}
    shared = {b for b in shared if sum(1 for (b2, _e), (p, _s, _m) in found.items() if b2 == b and p not in hung) > 1}

    def transcript_of(base: str, path: str) -> tuple[str, float]:
        """a transcript is NAME.transcript.json: when NAME.flac and NAME.mp3 (a copy) are both there, it
        belongs to the one it says it was made from"""
        if base not in written:
            return "", 0.0
        if base in shared:
            try:
                with open(written[base][0], encoding="utf-8") as f:
                    made_from = json.load(f).get("recording", "")
            except (OSError, ValueError, AttributeError):
                return "", 0.0
            if made_from != os.path.basename(path):
                return "", 0.0
        return written[base]

    out = [Recording(path, base, ext[1:].lower(), size, mtime, tuple(sorted(tracks.get((base, ext), []))),
                     *transcript_of(base, path))
           for (base, ext), (path, size, mtime) in found.items() if path not in hung]
    out.sort(key=lambda r: (-r.mtime, r.name))
    return out


def lengths_said(out: str, asked: list[tuple[str, float, int]]) -> dict[tuple[str, float, int], float]:
    """what `tapebox info` said about the files asked about (path, changed, size): seconds, or -1.0 for a
    file it could not read. One it said nothing about (the tool did not run, a name it cannot print) gets
    -1.0 too: every file asked about has an answer, so none is asked about again and again."""
    by_path = {k[0]: k for k in asked}
    said = {k: -1.0 for k in asked}
    for ln in out.splitlines():
        try:
            d = json.loads(ln)
        except ValueError:
            continue
        if not isinstance(d, dict) or d.get("file") not in by_path:
            continue
        seconds = d.get("seconds")
        if d.get("ok") is True and isinstance(seconds, (int, float)) and not isinstance(seconds, bool):
            said[by_path[d["file"]]] = float(seconds)
    return said


def writing_paths(file: str) -> tuple[str, ...]:
    """the files a running recording writes: its own and the per-channel ones it may have"""
    if not file:
        return ()
    base, ext = os.path.splitext(file)
    return (file, *(f"{base}{tag}{ext}" for tag in STEM_TAGS))


def rename_plan(rec: Recording, new_name: str) -> tuple[list[tuple[str, str]], str]:
    """([(from, to)...], "") to give a recording (and its per-channel files) a new name, or ([], why not)"""
    name = "".join(ch for ch in new_name if ch >= " " and ch != "\x7f").replace("/", "-").strip().strip(".").strip()
    if not name:
        return [], "A name is needed."
    if len(name.encode()) > 120:
        return [], "That name is too long."
    if name == rec.name:
        return [], ""
    folder = os.path.dirname(rec.path)
    moves = [(rec.path, os.path.join(folder, f"{name}.{rec.ext}"))]
    for t in rec.tracks:
        tbase = os.path.splitext(os.path.basename(t))[0]
        moves.append((t, os.path.join(folder, f"{name}{tbase[len(rec.name):]}.{rec.ext}")))
    for end in TRANSCRIPT_ENDS if rec.transcript else ():   # its transcript goes along (only its own)
        src = os.path.join(folder, rec.name + end)
        if os.path.lexists(src):
            moves.append((src, os.path.join(folder, name + end)))
    for _src, dst in moves:
        if os.path.lexists(dst):
            return [], f"{os.path.basename(dst)} is already there."
    return moves, ""


def copy_target(path: str, fmt: str) -> str:
    """where "Save a Copy" writes: the same name in the other format, numbered when taken"""
    folder, base = os.path.dirname(path), os.path.splitext(os.path.basename(path))[0]
    out = os.path.join(folder, f"{base}.{fmt}")
    n = 2
    while os.path.lexists(out):
        out = os.path.join(folder, f"{base} ({n}).{fmt}")
        n += 1
    return out


def track_title(rec: Recording, path: str) -> str:
    """what a per-channel file holds ("Microphone"), from its name"""
    base = os.path.splitext(os.path.basename(path))[0]
    tag = base[len(rec.name):].strip()
    return tag[1:-1] if tag.startswith("(") and tag.endswith(")") else tag or "Track"


def tidy(msg: str, folder: str) -> str:
    """an engine message for the status bar: file names without the folder, a capital first letter"""
    if folder:
        msg = msg.replace(folder.rstrip("/") + "/", "")
    return msg[:1].upper() + msg[1:]


def short_path(path: str, home: str) -> str:
    home = home.rstrip("/")
    return "~" + path[len(home):] if home and (path == home or path.startswith(home + "/")) else path


def free_text(folder: str) -> str:
    """the room left where the recordings go ("812 GB free"), or "" when it cannot be told"""
    free = free_bytes(folder)
    return f"{size_text(free)} free" if free >= 0 else ""


def free_bytes(folder: str) -> int:
    """the bytes left where the recordings go (the nearest folder that exists on the way), -1 unknown"""
    path = folder
    while path and not os.path.isdir(path):
        parent = os.path.dirname(path)
        if parent == path:
            break
        path = parent
    try:
        v = os.statvfs(path or "/")
    except (OSError, ValueError):   # (a NUL in the path)
        return -1
    return int(v.f_bavail * v.f_frsize)


def socket_path(env: dict[str, str] | None = None) -> str:
    """the engine's socket, by the engine's own rule (projects/tapebox, paths.c)"""
    e = os.environ if env is None else env
    own, run = e.get("TAPEBOX_RUN_DIR", ""), e.get("XDG_RUNTIME_DIR", "")
    if own.startswith("/"):
        return f"{own}/engine.sock"
    if run.startswith("/"):
        return f"{run}/tapebox/engine.sock"
    shared = f"/tmp/tapebox-{os.getuid()}"
    try:
        st = os.lstat(shared)
        if not stat.S_ISDIR(st.st_mode) or st.st_uid != os.getuid():   # somebody else's: never talk to what is in it
            return "/nonexistent/tapebox/engine.sock"
    except OSError:
        pass
    return f"{shared}/engine.sock"


def request(*words: str) -> bytes:
    """one request line; a word never carries a line break"""
    return (" ".join(w.replace("\n", " ").replace("\r", " ") for w in words) + "\n").encode()


# ---- transcripts (tapebox transcribe) -------------------------------------------------------------
LANGUAGES = (("auto", "Any language"), ("en", "English"), ("fr", "French"), ("de", "German"), ("es", "Spanish"),
             ("it", "Italian"), ("nl", "Dutch"), ("pt", "Portuguese"))


@dataclass(frozen=True)
class Speaker:
    id: str            # "mic-1": what the transcriber knows it by
    name: str          # what is shown
    source: str        # mic, call, other, mix
    seconds: float
    known: bool        # the name came from a remembered voice
    has_voice: bool    # the transcript says what the voice sounds like (it can be remembered)


@dataclass(frozen=True)
class Line:
    start: float
    end: float
    speaker: str       # a Speaker.id
    text: str


@dataclass(frozen=True)
class Transcript:
    language: str
    language_name: str
    made: str
    model: str
    speakers: tuple[Speaker, ...]
    lines: tuple[Line, ...]

    def name_of(self, speaker_id: str) -> str:
        return next((s.name for s in self.speakers if s.id == speaker_id), speaker_id)


def transcript_paths(rec: Recording) -> tuple[str, str]:
    """(json, text) of a recording's transcript, there or not"""
    base = os.path.join(os.path.dirname(rec.path), rec.name)
    return base + TRANSCRIPT_ENDS[0], base + TRANSCRIPT_ENDS[1]


def load_transcript(path: str) -> Transcript | None:
    """None when the file is not there or is not a transcript"""
    try:
        with open(path, encoding="utf-8") as f:
            d = json.load(f)
    except (OSError, ValueError):
        return None
    if not isinstance(d, dict) or not isinstance(d.get("tapebox_transcript"), (int, float)):
        return None
    speakers = tuple(Speaker(_s(x, "id"), _s(x, "name") or _s(x, "id"), _s(x, "source"), _f(x, "seconds"),
                             _b(x, "known"), isinstance(x.get("voice"), list) and len(x["voice"]) > 0)
                     for x in _l(d, "speakers") if isinstance(x, dict) and _s(x, "id"))
    lines = tuple(Line(_f(x, "start"), _f(x, "end"), _s(x, "speaker"), _s(x, "text"))
                  for x in _l(d, "lines") if isinstance(x, dict) and _s(x, "text"))
    return Transcript(_s(d, "language"), _s(d, "language_name"), _s(d, "made"), _s(d, "model"), speakers, lines)


def transcript_summary(t: Transcript) -> str:
    """one short line about a transcript, such as: French, 2 speakers"""
    parts = []
    if t.language_name:
        parts.append(t.language_name)
    n = len(t.speakers)
    if not t.lines:
        parts.append("nobody speaks")
    elif n > 1:
        parts.append(f"{n} speakers")
    else:
        parts.append("one voice")
    return ", ".join(parts)


def scribe_status(env: dict[str, str] | None = None) -> dict[str, Any] | None:
    """what the transcriber at work says it is doing (RUN_DIR/scribe.json); None when nothing runs"""
    path = os.path.join(os.path.dirname(socket_path(env)), "scribe.json")
    try:
        with open(path, encoding="utf-8") as f:
            d = json.load(f)
    except (OSError, ValueError):
        return None
    if not isinstance(d, dict):
        return None
    pid = _pid(d)   # (1e300 or Infinity would overflow os.kill)
    alive = False
    if pid > 0:
        try:
            os.kill(pid, 0)
            alive = True
        except PermissionError:
            alive = True
        except OSError:
            alive = False
    d["pid"], d["alive"] = pid, alive   # (the pid made sane for the callers too)
    return d


def scribe_said(out: str) -> str:
    """the transcriber's last word, without its name: why it stopped"""
    lines = [ln.strip() for ln in out.splitlines() if ln.strip()]
    why = lines[-1] if lines else ""
    return why[len("tapebox: "):] if why.startswith("tapebox: ") else why


# ---- the live transcript (a transcriber that follows the recording being made) ---------------------------------
SCRIBE_COMM = "tapebox-scribe"
LIVE_WAIT = "The transcript is still being written: wait for it to finish."
LIVE_EMPTY = "listening… nothing written down yet"
LIVE_ROW_TITLE = "Recording now"     # the list's first row while a recording is made (it is not a file yet)
AGAIN_TITLE = 'Write "{name}" down again?'
AGAIN_DETAIL = "The current transcript and the names you gave are replaced."


def live_row_sub(seconds: float) -> str:
    """the live row's second line: how long the recording is so far"""
    return short_clock(seconds)


def live_transcribe_note(setting_on: bool, follower: bool) -> tuple[bool, str]:
    """(turn "transcribe" on, what to say) for Transcribe on the row of the recording being made. That recording is
    not a file the transcriber may read yet: the engine writes it down when it ends if "transcribe" is on then (it
    reads the setting at the stop), and follows it live only when it was on at the start"""
    if not setting_on:
        return True, ("This recording will be written down when you stop. "
                      "Live text starts with the next recording.")
    if follower:
        return False, "Live text is being written for this recording; it is written down in full when you stop."
    return False, "No live text for this recording; it will be written down when you stop."


@dataclass(frozen=True)
class Scribe:
    """RUN_DIR/scribe.json read as the engine reads it (projects/tapebox, recs.c tb_scribe_read)"""
    recording: str = ""
    state: str = ""               # working | live | done | failed | stopped
    percent: int = 0              # 0..100
    msg: str = ""
    pid: int = 0                  # 0: the file names none that makes sense
    seconds_done: float = 0.0     # live only: how far the transcriber is ...
    seconds_recorded: float = 0.0  # ... and how long the recording is by now


def scribe_alive(pid: int, root: str = "/proc") -> bool:
    """a running tapebox-scribe: a transcriber killed for memory leaves "working" behind, and its pid may be
    someone else's by now"""
    if pid < 1:
        return False
    try:
        with open(f"{root}/{pid}/comm", encoding="utf-8", errors="replace") as f:
            return f.read(64).rstrip("\n") == SCRIBE_COMM
    except OSError:
        return False


def _no_constant(_name: str) -> Any:
    raise ValueError("not JSON")    # (NaN, Infinity: the engine's reader takes no such number)


def scribe_read(env: dict[str, str] | None = None, root: str = "/proc") -> Scribe | None:
    """None when there is no status file, it is not one, or it says "working" / "live" for a process that is not
    a running transcriber; the numbers clamped as the engine does"""
    path = os.path.join(os.path.dirname(socket_path(env)), "scribe.json")
    try:
        with open(path, "rb") as f:
            raw = f.read(4096)
        if len(raw) == 4096:
            return None             # the file is some hundred bytes: this is not it
        d = json.loads(raw.decode("utf-8"), parse_constant=_no_constant)
    except (OSError, ValueError):
        return None
    if not isinstance(d, dict):
        return None
    nums: dict[str, float] = {}
    strs: dict[str, str] = {}
    for key in ("pid", "percent", "seconds_done", "seconds_recorded"):
        v = d.get(key, 0)
        if isinstance(v, bool) or not isinstance(v, (int, float)):
            return None             # (a key of the wrong kind spoils the file, as there)
        try:
            nums[key] = float(v)
        except OverflowError:       # an integer of 309+ digits: no status file, as the engine's reader says
            return None
    for key in ("recording", "state", "msg"):
        v = d.get(key, "")
        if not isinstance(v, str):
            return None
        strs[key] = v
    pct, pid = nums["percent"], nums["pid"]
    state = strs["state"]
    live = state == "live"

    def lag(v: float) -> float:
        return v if live and 0 <= v < 1e9 else 0.0
    sc = Scribe(strs["recording"], state, 0 if pct < 0 else 100 if pct > 100 else int(pct), strs["msg"],
                int(pid) if 1 <= pid <= 2147483647.0 else 0, lag(nums["seconds_done"]), lag(nums["seconds_recorded"]))
    if (live or state == "working") and not scribe_alive(sc.pid, root):
        return None                 # a transcriber that is gone leaves these behind
    return sc


def live_behind(sc: Scribe | None) -> int:
    """seconds the live transcript is behind the recording (rounded, never below 0); -1 when nothing is live"""
    if sc is None or sc.state != "live":
        return -1
    return max(0, math.floor(sc.seconds_recorded - sc.seconds_done + 0.5))


def live_badge(behind: int) -> str:
    """what the transcript's title says while it shows the live transcript"""
    return "● live" + (f" · {behind} s behind" if behind >= 5 else "")


def _home(env: dict[str, str]) -> str:
    home = env.get("HOME", "")
    if home.startswith("/"):
        return home
    try:
        return pwd.getpwuid(os.getuid()).pw_dir or "/"
    except KeyError:
        return "/"


def live_dir(env: dict[str, str] | None = None) -> str:
    """where the live transcripts are kept (projects/tapebox, paths.c tb_live_dir)"""
    e = os.environ if env is None else env
    cache = e.get("XDG_CACHE_HOME", "")
    if cache.startswith("/"):
        return f"{cache}/tapebox/live"
    return f"{_home(dict(e))}/.cache/tapebox/live"


def live_json_for(recording: str, env: dict[str, str] | None = None) -> str:
    """the live transcript of a recording by its path ("" for none): the name without its extension, in live_dir
    (paths.c tb_live_files_for)"""
    base = recording[recording.rfind("/") + 1:]
    dot = base.rfind(".")
    if dot > 0:
        base = base[:dot]
    return f"{live_dir(env)}/{base}.transcript.live.json" if base else ""


def picked_during(state: str, file: str) -> str:
    """what a pick in the list remembers: the recording being made when there is one. Once picked during it, the
    list's recording is what the transcript shows; a new recording (another file) starts on live again"""
    return file if state != "idle" else ""


def transcript_subject(state: str, file: str, selected: str, picked: str) -> tuple[str, bool]:
    """(the recording whose transcript shows, the one being made or not). The recording being made is not in the
    list: it counts as selected until the user picks one during it (as the terminal window, uirecs.c)"""
    making = state != "idle" and bool(file) and (not selected or selected == file or picked != file)
    return (file if making else selected), making


def transcript_source(subject: str, making: bool, final: str, followed: bool, live_json: str,
                      exists: Callable[[str], bool] = os.path.exists) -> tuple[str, bool]:
    """(the transcript file to show, live or not): the subject's own transcript; else, while it is made or a
    transcriber follows it, the live one when it is there; else none"""
    if final:
        return final, False
    if subject and live_json and (making or followed) and exists(live_json):
        return live_json, True
    return "", False


# ---- share (tapebox share PATH --json) -----------------------------------------------------------------------
SHARE_KINDS = (("html", "Web page (.html): player and transcript"), ("video", "Video (.mp4) for chats"),
               ("subtitles", "Subtitles (.srt, .vtt)"), ("all", "All of them"))
SHARE_NOTE = "The files hold the audio and the transcript with speaker names."
NO_TRANSCRIPT = "This recording has no transcript yet: Transcribe it first."


def share_args(path: str, kind: str) -> list[str]:
    """the share command's arguments for one of SHARE_KINDS ("all": no kind named, the command makes them all)"""
    flag = {"html": ["--html"], "video": ["--video"], "subtitles": ["--subtitles"]}.get(kind, [])
    return ["share", path, "--json", *flag]


@dataclass(frozen=True)
class Shared:
    text: str          # the message
    error: bool        # said in the error colour
    page: str = ""     # the web page made, if one was
    path: str = ""     # a file made (the page first): its folder and its path are offered


def share_result(code: int, out: str) -> Shared:
    """what `tapebox share --json` said (exit 0, 2: something skipped, 1: failed) as the window says it"""
    d: dict[str, Any] = {}
    for line in reversed(out.splitlines()):
        if line.startswith("{"):
            try:
                v = json.loads(line)
            except ValueError:
                continue
            if isinstance(v, dict):
                d = v
                break
    error = _s(d, "error")
    if code not in (0, 2) or error:
        why = error or scribe_said("\n".join(ln for ln in out.splitlines() if not ln.startswith("{")))
        return Shared(f"Cannot share: {why}" if why else "Cannot make the share files.", True)
    made: list[str] = []
    page = path = ""
    for m in _l(d, "made"):
        p = _s(m, "path") if isinstance(m, dict) else ""
        if not p:
            continue
        made.append(os.path.basename(p))
        if _s(m, "kind") == "html":
            page = path = p
        elif not path:
            path = p
    no_transcript = False
    skips = []
    for s in _l(d, "skipped"):
        why = _s(s, "why") if isinstance(s, dict) else ""
        if why.startswith("no transcript"):
            no_transcript = True     # said once, in the window's own words (not an error: Transcribe fixes it)
        elif why:
            skips.append(f"Skipped {_s(s, 'kind')}: {why}")
    notes = []
    for n in _l(d, "notes"):
        if not isinstance(n, str) or not n:
            continue
        if n.startswith("no transcript"):
            no_transcript = True
        else:
            notes.append(n)          # all of them: the over-10 MB warning must show
    parts = [("Made " + ", ".join(made)) if made else "Nothing made", *skips, *notes,
             NO_TRANSCRIPT if no_transcript else ""]
    # the error colour for what really went wrong, as the terminal window: a skip other than "no transcript"
    return Shared(" \u00b7 ".join(p for p in parts if p), bool(skips), page, path)


def transcript_rows(t: Transcript) -> list[tuple[Line, str]]:
    """a transcript as it is shown: one row per line, with its time; the speaker's name on the first line of
    each turn ("" on the next ones of the same speaker, and always when only one voice speaks)"""
    many = len(t.speakers) > 1
    rows: list[tuple[Line, str]] = []
    prev: str | None = None
    for ln in t.lines:
        rows.append((ln, t.name_of(ln.speaker) if many and ln.speaker != prev else ""))
        prev = ln.speaker
    return rows
