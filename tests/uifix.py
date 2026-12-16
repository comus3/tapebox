"""uifix: the terminal UI in a pty, on a PipeWire of its own, for what real use found: the recorder buttons,
the microphone choice and the deaf microphone, popups that must always close, a field or popup acting on what
it was opened for, an engine that was stopped or hangs, a folder that goes away, the children the window starts.
  python3 -I tests/uifix.py BUILD_DIR TEST_BIN_DIR    (make check does this; skipped without pipewire/ffmpeg)
Nothing here reaches the user's sound or run directory: every process gets the scratch ones."""
import fcntl
import json
import os
import pty
import re
import select
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import time

BIN, TBIN = sys.argv[1], sys.argv[2]
HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
for need in ("pipewire", "ffmpeg"):
    if not shutil.which(need):
        print(f"uifix: SKIP ({need} is not installed)")
        sys.exit(0)

T = tempfile.mkdtemp(prefix="uifix.")
for d in ("run", "tb", "rec", "home", "bin"):
    os.makedirs(f"{T}/{d}", mode=0o700, exist_ok=True)
env = dict(os.environ)
for v in ("PIPEWIRE_REMOTE", "PIPEWIRE_CONFIG_DIR", "PIPEWIRE_CONFIG_NAME", "DBUS_SESSION_BUS_ADDRESS",
          "WAYLAND_DISPLAY", "DISPLAY", "XDG_CONFIG_HOME", "XDG_CACHE_HOME"):
    env.pop(v, None)
# a tapebox of our own that logs the "peaks" questions, and stand-ins for xdg-open and wl-copy
STUB = f"{T}/bin/tapebox"
open(STUB, "w").write(f'#!/bin/sh\n[ "$1" = peaks ] && echo "$2" >> {T}/peaks.log\n[ "$1" = transcribe ] && echo "$2" >> {T}/transcribe.log\nexec {BIN}/tapebox "$@"\n')
open(f"{T}/bin/xdg-open", "w").write(f'#!/bin/sh\necho start >> {T}/open.log\nsleep 1\necho done >> {T}/open.log\n')
open(f"{T}/bin/wl-copy", "w").write("#!/bin/sh\nexit 1\n")
for f in ("tapebox", "xdg-open", "wl-copy"):
    os.chmod(f"{T}/bin/{f}", 0o755)
env.update(XDG_RUNTIME_DIR=f"{T}/run", PIPEWIRE_RUNTIME_DIR=f"{T}/run", HOME=f"{T}/home",
           TAPEBOX_RUN_DIR=f"{T}/tb", TAPEBOX_SETTINGS=f"{T}/settings.conf", TAPEBOX_DIR=f"{T}/rec",
           TAPEBOX_LINGER_MS="700", TAPEBOX_BIN=STUB, TAPEBOX_UI_TEST="1", TAPEBOX_MODELS=f"{T}/no-models",
           TAPEBOX_VOICES=f"{T}/voices.json", TERM="xterm-256color", PATH=f"{T}/bin:" + env["PATH"],
           # the slow unwinder: a libpipewire built without frame pointers (Debian) would end the stack before the
           # function tests/lsan.supp names
           ASAN_OPTIONS="detect_leaks=1:abort_on_error=0:fast_unwind_on_malloc=0", UBSAN_OPTIONS="print_stacktrace=1",
           LSAN_OPTIONS=f"suppressions={HERE}/tests/lsan.supp:print_suppressions=0")
assert env["XDG_RUNTIME_DIR"] != f"/run/user/{os.getuid()}"
procs = []
fails = 0


def check(name, cond, extra=""):
    global fails
    print(("ok: " if cond else "FAIL: ") + name + ("" if cond or not extra else "  [" + str(extra)[:300] + "]"))
    if not cond:
        fails += 1


def tb(*a):
    r = subprocess.run([f"{BIN}/tapebox", *a], env=env, capture_output=True, text=True, timeout=20)
    return r.stdout + r.stderr


def status():
    try:
        return json.loads(tb("status", "--json"))
    except ValueError:
        return {}


def until(fn, secs, step=0.1):
    end = time.time() + secs
    while time.time() < end:
        v = fn()
        if v:
            return v
        time.sleep(step)
    return fn()


def flac(path, hz=440, secs=2):
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", f"sine=frequency={hz}:duration={secs}",
                    "-ar", "48000", path], check=True)


def fake(name, *args):
    p = subprocess.Popen([f"{TBIN}/tonegen", "--name", name, *args], env=env, stdout=subprocess.PIPE, text=True)
    procs.append(p)
    p.stdout.readline()  # "ready"
    return p


class UI:
    def __init__(self, rows=48, cols=160):
        self.m, s = pty.openpty()
        fcntl.ioctl(s, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
        self.r3, w3 = os.pipe()

        def pre():
            os.dup2(w3, 3)
            os.setsid()
            fcntl.ioctl(0, termios.TIOCSCTTY, 0)
        self.p = subprocess.Popen([f"{BIN}/tapebox-ui"], stdin=s, stdout=s, stderr=s, env=env, preexec_fn=pre,
                                  close_fds=True, pass_fds=(w3, 3))
        os.close(s)
        os.close(w3)
        self.buf = b""
        self.raw = b""
        self.last = ""
        self.frames = 0

    def pump(self, t=0.2):
        end = time.time() + t
        while time.time() < end:
            rl, _, _ = select.select([self.r3, self.m], [], [], 0.05)
            if self.m in rl:
                try:
                    self.raw += os.read(self.m, 65536)
                except OSError:
                    pass
            if self.r3 in rl:
                d = os.read(self.r3, 1 << 20)
                if not d:
                    return
                self.buf += d
                while b"\f" in self.buf:
                    one, self.buf = self.buf.split(b"\f", 1)
                    self.last = one.decode("utf-8", "replace")
                    self.frames += 1

    def rows(self):
        return self.last.split("\n")

    def resize(self, rows, cols):
        fcntl.ioctl(self.m, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))  # the kernel sends SIGWINCH
        self.pump(0.5)

    def fps(self, secs):
        f0 = self.frames
        self.pump(secs)
        return (self.frames - f0) / secs

    def has(self, text):
        return text in self.last

    def wait(self, text, secs=8):
        end = time.time() + secs
        while time.time() < end:
            self.pump(0.1)
            if text in self.last:
                return True
        return text in self.last

    def gone(self, text, secs=8):
        end = time.time() + secs
        while time.time() < end:
            self.pump(0.1)
            if text not in self.last:
                return True
        return text not in self.last

    def send(self, b, wait=0.25):
        os.write(self.m, b if isinstance(b, bytes) else b.encode())
        self.pump(wait)

    def esc(self):
        self.send("\x1b", 0.4)  # a lone Esc is told from a sequence after a short wait

    def find(self, text):
        for y, row in enumerate(self.rows()):
            x = row.find(text)
            if x >= 0:
                return x, y
        return None

    def sel(self):
        """where the selected-row marker of a list is (a panel title "\u25b8 NAME" is not one)"""
        for y, row in enumerate(self.rows()):
            m = re.search("\u25b8 (?![A-Z]{3})", row)
            if m:
                return m.start(), y
        return None

    def click(self, x, y):
        self.send(f"\x1b[<0;{x + 1};{y + 1}M\x1b[<0;{x + 1};{y + 1}m", 0.5)

    def footer(self):
        r = self.rows()
        return r[-1] if r else ""

    def exited(self, secs=5):
        # the terminal is read meanwhile, as a real one does: a frame being written to a full one would hold the exit up
        end = time.time() + secs
        while self.p.poll() is None and time.time() < end:
            self.pump(0.05)
            time.sleep(0.01)
        if self.p.poll() is None:
            self.p.kill()
            self.p.wait()
            return None
        self.pump(0.3)
        return self.p.returncode

    def restored(self):
        return self.raw.endswith(b"\x1b[?25h\x1b[?1049l") or b"\x1b[?1049l" in self.raw[-80:]


pw = subprocess.Popen(["pipewire", "-c", f"{HERE}/tests/pipewire-test.conf"], env=env,
                      stdout=open(f"{T}/pw.log", "w"), stderr=subprocess.STDOUT)
t0 = time.time()
while not os.path.exists(f"{T}/run/pipewire-0") and time.time() - t0 < 5:
    time.sleep(0.05)
uis = []


def new_ui(**kw):
    u = UI(**kw)
    uis.append(u)
    return u


def pid_alive(pid):
    try:
        os.kill(pid, 0)
        return "Z" not in open(f"/proc/{pid}/stat").read().split(")")[1].split()[0]
    except OSError:
        return False


def tidy():
    for u in uis:
        if u.p.poll() is None:
            u.p.kill()
            u.p.wait()
    uis.clear()


try:
    # ---------------------------------------------------------------- focus: Tab / Shift+Tab, and what shows it
    ui = new_ui()
    check("focus: starts", ui.wait("idle", 15))
    foot = lambda: ui.footer().lstrip("\u2570 ").strip()
    check("focus: the deck first", foot().startswith("Deck:") and ui.has("\u25b8 DECK"), foot())
    seen = []
    for _ in range(7):
        ui.send("\t", 0.3)
        seen.append(foot().split(":")[0])
    check("focus: Tab goes deck, four strips, recordings, transcript, deck",
          seen == ["Mixer MIC", "Mixer CALL", "Mixer OTHER", "Mixer RECORDING", "Recordings", "Transcript", "Deck"], seen)
    ui.send("\x1b[Z", 0.3)
    check("focus: Shift+Tab goes back (deck to transcript)", foot().startswith("Transcript:") and ui.has("\u25b8 TRANSCRIPT"), foot())
    ui.send("\x1b[Z", 0.3)
    check("focus: and again (recordings)", foot().startswith("Recordings:") and ui.has("\u25b8 RECORDINGS") and not ui.has("\u25b8 TRANSCRIPT"), foot())
    ui.send("\x03", 0.2)
    ui.exited()
    ui = new_ui(rows=24, cols=80)
    check("focus: tabbed layout starts", ui.wait("idle", 15))
    for _ in range(5):
        ui.send("\t", 0.3)
    check("focus: Tab switches to the tab that holds the focus (recordings)", foot().startswith("Recordings:") and ui.has("\u25b8 RECORDINGS"), ui.footer())
    ui.send("\t", 0.3)
    check("focus: next one is the transcript tab", ui.has("\u25b8 TRANSCRIPT"), ui.footer())
    ui.send("\x1b[Z", 0.3)
    ui.send("\x1b[Z", 0.3)
    check("focus: Shift+Tab back to the mixer tab", foot().startswith("Mixer RECORDING:") and ui.has("\u25b8 MIXER"), ui.footer())
    ui.send("\x03", 0.2)
    ui.exited()
    # ---------------------------------------------------------------- U4: nothing can swallow the keys
    ui = new_ui()
    check("starts", ui.wait("idle", 15))
    ui.send("M")
    check("M opens the microphone popup", ui.has("microphone") and ui.has("System default"))
    ui.send("q")
    check("q closes the popup", not ui.has("System default") and ui.p.poll() is None)
    ui.send("Mq")
    check("M q in one write closes it too", not ui.has("System default") and ui.p.poll() is None)
    ui.send("a")
    check("apps popup", ui.has("every app with a microphone"))
    ui.esc()
    check("Esc closes it", not ui.has("every app with a microphone"))
    ui.send("n")
    ui.send("abc\x03", 0.2)
    check("Ctrl+C inside a field quits", ui.exited() == 0 and ui.restored())
    ui = new_ui()
    check("again", ui.wait("idle", 15))
    ui.send("M")
    ui.send("\x03", 0.2)
    check("Ctrl+C inside a popup quits, terminal restored", ui.exited() == 0 and ui.restored(), ui.raw[-60:])
    ui = new_ui()
    check("third", ui.wait("idle", 15))
    ui.send("?")
    check("help opens", ui.has("Recorder"))
    ui.send("\x03", 0.2)
    check("Ctrl+C inside help quits", ui.exited() == 0)

    # ---------------------------------------------------------------- U1: the recorder buttons, by mouse
    ui = new_ui()
    check("start for buttons", ui.wait("idle", 15))
    check("idle reads as a recorder", ui.has("[● Record]") and ui.has("ready — r to record") and ui.has("[⏸ Pause]"))
    px, py = ui.find("[⏸ Pause]")
    ui.click(px, py)
    check("Pause does nothing while idle", status().get("state") == "idle" and ui.has("[● Record]"))
    rx, ry = ui.find("[● Record]")
    ui.click(rx, ry)
    check("clicking Record records", until(lambda: status().get("state") == "recording", 4))
    check("then it reads Stop, red and says into what", ui.wait("[■ Stop]", 3) and ui.wait("recording 0:", 3) and ui.has(" into "))
    px, py = ui.find("[⏸ Pause]")
    ui.click(px + 1, py)
    check("clicking Pause pauses", until(lambda: status().get("state") == "paused", 3) and ui.wait("[▶ Resume]", 3) and ui.has("paused at"))
    px, py = ui.find("[▶ Resume]")
    ui.click(px, py)
    check("clicking Resume resumes", until(lambda: status().get("state") == "recording", 3))
    sx, sy = ui.find("[■ Stop]")
    ui.click(sx, sy)
    check("clicking Stop stops", until(lambda: status().get("state") == "idle", 4) and ui.wait("[● Record]", 3))
    tidy()

    # ---------------------------------------------------------------- U2 / U3: the microphone
    fake("silent_mic", "--class", "Audio/Source", "--prop", "node.description=Silent Mic", "--out", "MONO:440:0.0")
    fake("loud_mic", "--class", "Audio/Source", "--prop", "node.description=Loud Mic", "--out", "MONO:440:0.2")
    ui = new_ui()
    check("start for the mic", ui.wait("idle", 15))
    check("the strip has a clickable Microphone line", until(lambda: (ui.pump(0.2), ui.has("Microphone: "))[1], 5) and ui.has("▾"))
    x, y = ui.find("Microphone: ")
    ui.click(x + 3, y)
    check("clicking it opens the picker, system default first", ui.has("System default") and ui.has("Silent Mic") and ui.has("Loud Mic"))
    rows = ui.rows()
    first = [r for r in rows if "▸" in r]
    check("the cursor starts on the current one (marked)", any("System default" in r for r in first), first)

    def pick(label):
        ui.send("\x1b[H", 0.2)  # the top
        for _ in range(12):
            if any("▸" in r and label in r for r in ui.rows()):
                break
            ui.send("\x1b[B", 0.12)
        ui.send("\r", 0.5)
    pick("Silent Mic")
    check("Enter selects and says so", "Microphone: Silent Mic" in ui.footer() and until(lambda: status().get("mic", {}).get("source") == "silent_mic", 3))
    check("the strip shows it", until(lambda: (ui.pump(0.2), ui.has("Microphone: Silent Mic"))[1], 3))
    ui.send("r")
    check("recording", until(lambda: status().get("state") == "recording", 4))
    check("a silent microphone is called out in the deck", ui.wait("The microphone hears nothing", 10))
    check("and on the message line", "hears nothing: press M to pick another" in ui.footer(), ui.footer())
    ui.send("M")
    pick("Loud Mic")
    check("sound arrives: the warning goes (deck and message line)", ui.gone("The microphone hears nothing", 6) and "hears nothing" not in ui.footer(), ui.footer())
    ui.send("r")
    check("stopped", until(lambda: status().get("state") == "idle", 4))
    ui.send("M")
    pick("None")
    check("None is offered and works", "Microphone: None" in ui.footer() and until(lambda: status().get("mic", {}).get("source") == "none", 3))
    ui.send("M")
    pick("System default")
    check("back to the default", until(lambda: status().get("mic", {}).get("source") == "default", 3))
    tidy()
    tb("quit")
    until(lambda: not os.path.exists(f"{T}/tb/engine.sock"), 5)

    # ---------------------------------------------------------------- E1: the keyboard tour, as a person would do it
    rec = f"{T}/rec"
    before = set(os.listdir(rec))
    ui = new_ui()
    check("tour: starts with the title and idle", ui.wait("TAPEBOX", 15) and ui.wait("idle", 5))
    ui.send("r")
    check("r records within 3 s", until(lambda: status().get("state") == "recording", 3) and ui.wait("REC", 3))
    ui.send("p")
    check("p pauses", until(lambda: status().get("state") == "paused", 3) and ui.wait("paused at", 3))
    ui.send("r")
    check("r stops: idle again", until(lambda: status().get("state") == "idle", 4) and ui.wait("[\u25cf Record]", 3))
    made = until(lambda: sorted(set(f for f in os.listdir(rec) if f.endswith(".flac")) - before), 4)
    check("one new file, and its name is in the recordings panel", len(made) == 1 and ui.wait(made[0][:12], 4), (made, ui.last[:300]))
    ui.send("\t" * 5)  # deck, the four strips, then the list
    ui.send("\x1b[B", 0.2)
    ui.send("\r", 1.2)
    check("Enter plays: the screen shows the play mark, and the player is not an app of the mixer",
          ui.has("\u25b6") and "Tapebox" not in json.dumps(status().get("apps", [])), ui.last[-300:])
    ui.send("\r", 0.3)  # pause it again
    ui.send("\t" * 5, 0.3)  # list -> player -> deck -> MIC -> CALL -> OTHER
    mute0 = status().get("other", {}).get("mute")
    ui.send("m", 0.5)
    check("m on the OTHER strip flips other.mute", mute0 in (True, False) and until(lambda: status().get("other", {}).get("mute") == (not mute0), 3), status().get("other"))
    ui.send("m", 0.5)
    ui.send("?")
    check("? shows the help", ui.has("Recorder"))
    ui.esc()
    check("Esc closes it", not ui.has("Recorder") and ui.p.poll() is None)
    ui.resize(15, 50)
    check("50x15 shows the bigger card", ui.wait("bigger", 4))
    ui.resize(48, 160)
    check("back at 160x48 the screen is back", ui.wait("RESOURCES", 4) and not ui.has("bigger"))
    ui.send("r")  # a crash mid-recording comes back by itself (an idle one is a stop, see R2)
    check("recording again", until(lambda: status().get("state") == "recording", 4))
    epid = status().get("pid", 0)
    assert isinstance(epid, int) and epid > 1, epid  # never kill(0) or kill(-1): only the engine this test started
    os.kill(epid, signal.SIGKILL)
    check("engine killed: reconnecting, then the state is back within 5 s",
          ui.wait("reconnecting", 5) and until(lambda: (ui.pump(0.2), status().get("state") in ("idle", "recording") and not ui.has("reconnecting"))[1], 5))
    ui.send("q", 0.3)
    check("q exits 0 and the terminal is restored", ui.exited() == 0 and ui.restored() and b"\x1b[?25h" in ui.raw[-80:], ui.raw[-80:])
    ui = new_ui()
    check("tour: second run", ui.wait("idle", 15))
    ui.p.send_signal(signal.SIGTERM)
    check("SIGTERM exits 0 and the terminal is restored", ui.exited() == 0 and ui.restored() and b"\x1b[?25h" in ui.raw[-80:], ui.raw[-80:])
    tidy()
    tb("quit")
    until(lambda: not os.path.exists(f"{T}/tb/engine.sock"), 5)
    for f in os.listdir(rec):
        os.unlink(f"{rec}/{f}")

    # ---------------------------------------------------------------- R1: a field or popup acts on what it was opened for
    rec = f"{T}/rec"
    for n, hz in (("aa", 300), ("bb", 400), ("cc", 500)):
        flac(f"{rec}/{n}.flac", hz)
    now = time.time()
    for i, n in enumerate(("aa", "bb", "cc")):  # newest first: aa, bb, cc
        os.utime(f"{rec}/{n}.flac", (now - i, now - i))
    ui = new_ui()
    check("start for targets", ui.wait("idle", 15) and ui.wait("bb", 5))
    ui.send("\t\t\t\t\t")  # the strips, then the list
    for _ in range(8):
        if ui.sel() and "bb" in ui.rows()[ui.sel()[1]]:
            break
        ui.send("\x1b[B", 0.15)
    check("bb is selected", ui.sel() and "bb" in ui.rows()[ui.sel()[1]])
    ui.send("R")
    check("rename field open", "rename:" in ui.footer())
    # a recording ends meanwhile: the selection must not move under the field
    tb("start")
    time.sleep(1.2)
    out = tb("stop")
    newest = until(lambda: sorted(f for f in os.listdir(rec) if f.startswith("Tapebox") or f.endswith(".flac") and f not in ("aa.flac", "bb.flac", "cc.flac")), 4)
    check("a new recording appeared", bool(newest), os.listdir(rec))
    ui.pump(1.2)
    check("the field is still open on bb", "rename:" in ui.footer() and "bb" in ui.footer())
    ui.send("-x\r", 0.6)
    check("bb was renamed, nothing else", os.path.exists(f"{rec}/bb-x.flac") and not os.path.exists(f"{rec}/bb.flac")
          and os.path.exists(f"{rec}/aa.flac") and os.path.exists(f"{rec}/cc.flac") and all(os.path.exists(f"{rec}/{f}") for f in newest))
    ui.pump(1.0)
    check("the renamed one is what the list shows (it was the last thing done); the new one is in the list",
          "bb-x" in ui.rows()[ui.sel()[1]] and any(newest[0][:12] in r for r in ui.rows()), (newest, [r[:70] for r in ui.rows() if "flac" in r]))
    # delete: the file goes away while the popup is open
    ui.send("\x1b[B", 0.2)
    sel = ui.rows()[ui.sel()[1]]
    target = "cc" if "cc" in sel else "aa" if "aa" in sel else None
    for _ in range(10):
        sel = ui.rows()[ui.sel()[1]]
        if " cc " in sel or "cc  " in sel:
            break
        ui.send("\x1b[B", 0.15)
    check("cc is selected", "cc" in ui.rows()[ui.sel()[1]])
    ui.send("\x1b[3~", 0.4)
    check("delete asks", ui.has("to the trash?"))
    os.unlink(f"{rec}/cc.flac")
    ui.pump(1.5)
    ui.send("\x1b[3~", 0.8)
    check("confirming a vanished recording says so and trashes nothing else",
          "That recording is gone." in ui.footer() and os.path.exists(f"{rec}/aa.flac") and os.path.exists(f"{rec}/bb-x.flac"), ui.footer())
    # rename: the file goes away while the field is open
    for _ in range(10):
        if "aa" in ui.rows()[ui.sel()[1]]:
            break
        ui.send("\x1b[A", 0.15)
    ui.send("R")
    os.unlink(f"{rec}/aa.flac")
    ui.pump(1.5)
    ui.send("\r", 0.6)
    check("renaming a vanished recording says so", "That recording is gone." in ui.footer() and os.path.exists(f"{rec}/bb-x.flac"), ui.footer())
    tidy()
    tb("quit")
    until(lambda: not os.path.exists(f"{T}/tb/engine.sock"), 5)
    for f in os.listdir(rec):
        os.unlink(f"{rec}/{f}")

    # ---------------------------------------------------------------- R3 / R10 / R8 / R4: the files and the children
    flac(f"{rec}/one.flac", 330)
    flac(f"{rec}/two.flac", 440)
    open(f"{rec}/bad.flac", "wb").write(b"fLaC" + b"\0" * 20)
    now = time.time()
    os.utime(f"{rec}/one.flac", (now, now))
    os.utime(f"{rec}/two.flac", (now - 1, now - 1))
    os.utime(f"{rec}/bad.flac", (now - 2, now - 2))
    ui = new_ui()
    check("start for children", ui.wait("idle", 15) and ui.wait("one", 5))
    ui.send("\t\t\t\t\t")
    ui.send("\r", 1.0)  # plays one.flac
    fds = []
    for fd in os.listdir(f"/proc/{ui.p.pid}/fd"):
        try:
            if os.readlink(f"/proc/{ui.p.pid}/fd/{fd}").endswith("one.flac"):
                fds.append(fd)
        except OSError:
            pass
    flags = [int(re.search(r"flags:\s+(\d+)", open(f"/proc/{ui.p.pid}/fdinfo/{fd}").read()).group(1), 8) for fd in fds]
    check("the played file is open, close-on-exec (no child inherits it)", bool(fds) and all(f & 0o2000000 for f in flags), (fds, flags))
    ui.send("\r", 0.3)
    ui.send("o", 0.2)
    ui.send("o", 0.2)
    check("two xdg-opens both finish (the second does not kill the first)",
          until(lambda: os.path.exists(f"{T}/open.log") and open(f"{T}/open.log").read().count("done") == 2, 5), open(f"{T}/open.log").read() if os.path.exists(f"{T}/open.log") else "")
    # a file whose waveform cannot be made is asked for once
    for _ in range(3):
        ui.send("\x1b[B", 0.2)  # to bad.flac
    ui.pump(1.5)
    for _ in range(2):
        ui.send("\x1b[A", 0.2)
        ui.send("\x1b[B", 0.2)
        ui.send("\x1b[B", 0.2)
        ui.send("\x1b[A", 0.2)
    ui.pump(1.0)
    asked = open(f"{T}/peaks.log").read().count("bad.flac") if os.path.exists(f"{T}/peaks.log") else 0
    check("a failed waveform is asked once, not at every visit", asked == 1, asked)
    # the folder is moved away and made again: the watch must come back
    os.rename(rec, rec + ".old")
    os.mkdir(rec, 0o700)
    ui.pump(0.8)
    flac(f"{rec}/fresh.flac", 600)
    check("a file in the folder made again shows up (inotify watch re-added)", ui.wait("fresh", 6), [r[:50] for r in ui.rows() if "RECORDINGS" in r])
    tidy()
    shutil.rmtree(rec + ".old")

    # ---------------------------------------------------------------- R6: a big transcript goes to the clipboard, cut and said so
    base = f"{rec}/talk"
    flac(base + ".flac", 350)
    json.dump({"tapebox_transcript": 1, "recording": "talk.flac", "seconds": 2.0, "language": "en", "language_name": "English",
               "model": "x", "made": "2026-12-08 01:00", "dropped": 0, "echoes": 0,
               "speakers": [{"id": "mic", "name": "Me", "source": "mic", "seconds": 4.0, "known": False}],
               "lines": [{"start": 0.0, "end": 2.0, "speaker": "mic", "text": "hello there"}]}, open(base + ".transcript.json", "w"))
    open(base + ".transcript.txt", "w").write("Me: " + "word " * 20000 + "\n")
    os.utime(base + ".flac", (time.time() + 50, time.time() + 50))
    ui = new_ui()
    check("start for the clipboard", ui.wait("idle", 15) and ui.wait("hello there", 6))
    ui.send("\t\t\t\t\t")
    ui.send("y", 1.5)
    check("OSC 52 got the text, and the cut is said", b"\x1b]52;c;" in ui.raw and "Only the first 60 KB" in ui.footer(), ui.footer())
    tidy()

    # ---------------------------------------------------------------- share: the popup makes the files, then offers them
    base = f"{rec}/meet"
    flac(base + ".flac", 350)
    json.dump({"tapebox_transcript": 1, "recording": "meet.flac", "seconds": 2.0, "language": "en", "language_name": "English",
               "model": "x", "made": "2026-12-08 01:00", "dropped": 0, "echoes": 0,
               "speakers": [{"id": "mic", "name": "Me", "source": "mic", "seconds": 2.0, "known": False}],
               "lines": [{"start": 0.0, "end": 2.0, "speaker": "mic", "text": "hello there"}]}, open(base + ".transcript.json", "w"))
    os.utime(base + ".flac", (time.time() + 100, time.time() + 100))
    ui = new_ui()
    check("start for share", ui.wait("idle", 15) and ui.wait("hello there", 6))
    ui.send("S", 0.5)
    check("S opens the share popup with its note", ui.wait("share", 4) and ui.has("The files hold the audio and the transcript with speaker names.")
          and ui.has("Web page (.html)") and ui.has("All of them"), ui.last[-600:])
    ui.send("\r", 0.3)
    check("the page is made and the footer names it", ui.wait("meet.html", 20), ui.footer())
    page = f"{rec}/meet.html"
    # the page keeps its audio as base64 in a script element, its type in data-mime (not a data: URI)
    html = open(page, encoding="utf-8").read() if os.path.exists(page) else ""
    check("the page holds the audio inside it", 'id="tb-audio"' in html and 'data-mime="audio/ogg; codecs=opus"' in html)
    check("the shared popup offers to open it", ui.wait("Open the page", 4) and ui.has("Open the folder") and ui.has("Copy the path"), ui.last[-600:])
    opened = open(f"{T}/open.log").read().count("start") if os.path.exists(f"{T}/open.log") else 0
    ui.pump(0.4)  # the popup ignores keys for 0.3 s after it opens by itself
    ui.send("\r", 0.3)
    check("Enter opens the page", until(lambda: (ui.pump(0.1), os.path.exists(f"{T}/open.log") and open(f"{T}/open.log").read().count("start") == opened + 1)[1], 5))
    ui.send("S", 0.4)
    ui.send("\x1b[B", 0.2)
    ui.send("\x1b[B", 0.2)
    ui.send("\r", 0.3)
    check("the subtitles item makes the .srt", until(lambda: (ui.pump(0.1), os.path.exists(f"{rec}/meet.srt") and os.path.exists(f"{rec}/meet.vtt"))[1], 20), ui.footer())
    ui.wait("Open the folder", 4)
    ui.send("\x1b", 0.4)  # closes the shared popup (a second Esc would quit the window)
    before = sorted(os.listdir(rec))
    ui.send("S", 0.4)
    check("S again opens the popup", ui.wait("The files hold", 4))
    ui.send("\x1b", 0.5)
    check("Esc closes it and makes nothing", ui.gone("The files hold", 3) and sorted(os.listdir(rec)) == before, ui.last[-300:])
    tidy()
    os.remove(base + ".transcript.json")
    flac(f"{rec}/plain.flac", 330)
    os.utime(f"{rec}/plain.flac", (time.time() + 200, time.time() + 200))
    ui = new_ui()
    check("start for share without a transcript", ui.wait("idle", 15) and ui.wait("plain", 6))
    ui.send("S", 0.5)
    ui.send("\x1b[B", 0.2)
    ui.send("\x1b[B", 0.2)
    ui.send("\r", 0.3)
    check("subtitles without a transcript say to press t", until(lambda: (ui.pump(0.3), "This recording has no transcript yet: press t to write it down." in ui.footer())[1], 20), ui.footer())
    tidy()

    # ---------------------------------------------------------------- R2: a stopped engine stays stopped until asked
    tb("quit")
    until(lambda: not os.path.exists(f"{T}/tb/engine.sock"), 5)
    ui = new_ui()
    # "idle" is on the screen before the engine answers; and a terminal nobody reads would stop the program
    check("start for the engine", ui.wait("idle", 15) and ui.gone("reconnecting", 15))
    ui.pump(1.5)  # a line that held for a moment: a stop, not a failing start
    pid = status().get("pid", 0)
    tb("quit")
    check("the header says the engine stopped", ui.wait("engine stopped", 6) and ui.has("press r to start"))
    ui.pump(4.3)
    check("and it is not started behind the user's back", not os.path.exists(f"{T}/tb/engine.sock") and not pid_alive(pid) and ui.has("engine stopped"))
    ui.send("r")
    check("the next request starts it and records", until(lambda: status().get("state") == "recording", 10))
    check("header is back to recording", ui.wait("REC", 4) and not ui.has("engine stopped"))
    # a crash during a recording is another matter: it comes back by itself
    pid = status().get("pid", 0)
    os.kill(pid, signal.SIGKILL)
    check("a crash mid-recording shows reconnecting", ui.wait("reconnecting", 6))
    check("and the engine comes back by itself", until(lambda: status().get("state") in ("idle", "recording"), 12) and ui.gone("reconnecting", 6))
    tidy()
    tb("quit")
    until(lambda: not os.path.exists(f"{T}/tb/engine.sock"), 5)

    # ---------------------------------------------------------------- L1: the live transcript
    flac(f"{rec}/older.flac", 300)
    json.dump({"tapebox_transcript": 1, "recording": "older.flac", "seconds": 2.0, "language": "en", "language_name": "English",
               "model": "x", "made": "2026-12-08 01:00", "dropped": 0, "echoes": 0,
               "speakers": [{"id": "mic", "name": "Me", "source": "mic", "seconds": 2.0, "known": False}],
               "lines": [{"start": 0.0, "end": 2.0, "speaker": "mic", "text": "the older words"}]}, open(f"{rec}/older.transcript.json", "w"))
    open(f"{rec}/older.transcript.txt", "w").write("Me: the older words\n")
    os.utime(f"{rec}/older.flac", (time.time() - 3600, time.time() - 3600))
    os.utime(f"{rec}/talk.flac", (time.time() - 7200, time.time() - 7200))  # R6 put it in the future: the new one is newest
    ui = new_ui()
    # the header's "○ idle", not the bare word: the resources box says "idle" for the transcriber before the engine
    # (just started, the last one quit) is connected, and an r sent then finds no engine
    check("start for the live transcript", ui.wait("\u25cb idle", 15))
    ui.send("r")
    check("L1 recording", until(lambda: status().get("state") == "recording", 10), (status(), ui.footer()))
    lfile = status().get("file", "")
    lbase = os.path.basename(lfile).rsplit(".", 1)[0]
    ldir = f"{T}/home/.cache/tapebox/live"
    os.makedirs(ldir, mode=0o700, exist_ok=True)

    def transcript(path, text, live):
        doc = {"tapebox_transcript": 1, "recording": lbase + ".flac", "seconds": 2.0, "language": "en", "language_name": "English",
               "model": "x", "made": "2026-12-08 01:00", "dropped": 0, "echoes": 0,
               "speakers": [{"id": "mic-1", "name": "Me", "source": "mic", "seconds": 2.0, "known": False}],
               "lines": [{"start": 0.0, "end": 2.0, "speaker": "mic-1", "text": text}]}
        if live:
            doc["live"] = True
        json.dump(doc, open(path, "w"))

    transcript(f"{ldir}/{lbase}.transcript.live.json", "hello from the live pass", True)
    # the live transcript is shown when the recording being made is the one selected: the newest, at the top
    ui.send("\t\t\t\t\t")  # the strips, then the list
    for _ in range(40):
        if ui.has("\u25cf live"):
            break
        ui.send("\x1b[A", 0.2)
    check("L1 the live badge and the text show", ui.wait("\u25cf live", 6) and ui.wait("hello from the live pass", 3), ui.last[-400:])
    # the box shows the recording being made, which has no final transcript yet: copy, open, rename and play wait
    ui.send("y", 0.5)
    check("L1 copying the live transcript waits", "still being written" in ui.footer(), ui.footer())
    def opens():
        return open(f"{T}/open.log").read().count("start") if os.path.exists(f"{T}/open.log") else 0
    o0 = opens()
    ui.send("O", 1.0)
    check("L1 opening it waits too (no xdg-open)", "still being written" in ui.footer() and opens() == o0, ui.footer())
    ui.send("N", 0.5)
    check("L1 renaming a live speaker waits", "still being written" in ui.footer() and ui.has("\u25cf live"), ui.footer())
    # an older recording selected during the call shows its own transcript, and copy and open work on it
    for _ in range(40):
        if ui.has("the older words"):
            break
        ui.send("\x1b[B", 0.2)
    check("L3 an older recording selected while recording shows its transcript",
          ui.wait("the older words", 3) and not ui.has("\u25cf live") and not ui.has("hello from the live pass"), ui.last[-600:])
    ui.raw = b""
    ui.send("y", 1.0)
    check("L3 copying it works", b"\x1b]52;c;" in ui.raw and "still being written" not in ui.footer(), ui.footer())
    o0 = opens()
    ui.send("O", 1.0)
    check("L3 opening it works", until(lambda: opens() > o0, 3) and "still being written" not in ui.footer(), ui.footer())
    for _ in range(40):
        if ui.has("\u25cf live"):
            break
        ui.send("\x1b[A", 0.2)
    check("L3 the recording being made selected again: live", ui.wait("\u25cf live", 3) and ui.has("hello from the live pass"), ui.last[-600:])
    # ---- L5: the recording being made has a row of its own (it is not a file in the folder yet)
    def transcribe_calls():
        return open(f"{T}/transcribe.log").read().split("\n")[:-1] if os.path.exists(f"{T}/transcribe.log") else []
    check("L5 the list has a row for the recording being made", ui.has("* Recording now") and ui.has("\u25b8 * Recording now"), ui.last[-900:])
    # a click on an old recording shows its transcript; a click on the live row brings the live view back
    pos = ui.find("older")
    check("L5 the older recording has a row", pos is not None and not ui.has("the older words"))
    if pos:
        ui.click(pos[0] + 1, pos[1])
    check("L5 clicking an old recording shows its own transcript", ui.wait("the older words", 3) and not ui.has("\u25cf live"), ui.last[-600:])
    pos = ui.find("* Recording now")
    check("L5 the live row is still there", pos is not None)
    if pos:
        ui.click(pos[0] + 3, pos[1])
    check("L5 clicking the live row shows the live view again", ui.wait("\u25cf live", 3) and ui.has("hello from the live pass") and ui.has("\u25b8 * Recording now"), ui.last[-600:])
    # Down leaves the live row for the newest file, Up comes back
    ui.send("\x1b[B", 0.4)
    check("L5 Down leaves the live row", not ui.has("\u25cf live") and not ui.has("\u25b8 * Recording now"), ui.last[-400:])
    ui.send("\x1b[A", 0.4)
    check("L5 Up comes back to it", ui.has("\u25cf live") and ui.has("\u25b8 * Recording now"))
    # t on the live row never touches another recording: it makes sure this one is written down when it ends
    was_on = status().get("transcribe") is True
    n0 = len(transcribe_calls())
    ui.send("t", 0.8)
    check("L5 t on the live row writes nothing else down", len(transcribe_calls()) == n0 and not ui.has("Writing down"), (transcribe_calls(), ui.footer()))
    check("L5 t on the live row says what happens", ("written down when you stop" in ui.footer()) or ("No live text" in ui.footer()) or ("Live text is being" in ui.footer()), ui.footer())
    check("L5 and the engine will write it down at the end", until(lambda: status().get("transcribe") is True, 3), status())
    check("L5 the live view is still shown", ui.has("\u25cf live") and ui.has("\u25b8 * Recording now"))
    ui.send("t", 0.8)
    check("L5 t again: still nothing started on another recording", len(transcribe_calls()) == n0 and "stop" in ui.footer(), (transcribe_calls(), ui.footer()))
    tb("set", "transcribe", "off")
    # t on an old recording that has a transcript asks first
    pos = ui.find("older")
    if pos:
        ui.click(pos[0] + 1, pos[1])
    check("L5 an old recording with a transcript", ui.wait("the older words", 3))
    ui.send("t", 0.5)
    check("L5 t asks before writing it down again", ui.has("Write \"older\" down again?") and ui.has("The current transcript and the names you gave are replaced.") and len(transcribe_calls()) == n0, ui.last[-700:])
    ui.esc()
    check("L5 Esc cancels: nothing started", not ui.has("down again?") and len(transcribe_calls()) == n0)
    ui.send("t", 0.5)
    ui.send("y", 1.0)
    check("L5 y confirms: that recording is written down", not ui.has("down again?") and transcribe_calls()[n0:] == [f"{rec}/older.flac"], transcribe_calls())
    pos = ui.find("* Recording now")
    if pos:
        ui.click(pos[0] + 3, pos[1])
    ui.send("r")
    check("L1 stopped", until(lambda: status().get("state") == "idle", 6))
    check("L1 nobody writes it down: the badge goes", ui.gone("\u25cf live", 6))
    transcript(f"{rec}/{lbase}.transcript.json", "the final words", False)
    check("L1 the final transcript shows, not live", ui.wait("the final words", 8) and not ui.has("\u25cf live"))
    tidy()
    tb("quit")
    until(lambda: not os.path.exists(f"{T}/tb/engine.sock"), 5)

    # ---------------------------------------------------------------- L4: the file being recorded, and a follower
    # that has written nothing yet. In an empty folder the recording being made is the only file: the window must never
    # read it (its header is not written yet: "Format not recognised"), and while a transcriber follows it the box is
    # live ("listening"), not "no transcript yet: press t".
    empty = f"{T}/rec-empty"
    os.makedirs(empty)
    ui = new_ui()
    check("L4 start", ui.wait("\u25cb idle", 15))
    tb("set", "folder", empty)
    check("L4 an empty folder", ui.wait("no recordings yet", 6), ui.last[-400:])
    # a file that appears in the folder before the engine says it records it (the folder's watch can be quicker):
    # what reads it fails, and that is not an error while the file is that new
    open(f"{empty}/Half.flac", "wb").close()
    ui.pump(2.5)
    check("L4 a file just made is not called unreadable", "cannot be read" not in ui.last, ui.footer())
    os.unlink(f"{empty}/Half.flac")
    check("L4 empty again", ui.wait("no recordings yet", 6))
    peaks0 = open(f"{T}/peaks.log").read().count("\n") if os.path.exists(f"{T}/peaks.log") else 0
    ui.send("r")
    check("L4 recording", until(lambda: status().get("state") == "recording", 10), (status(), ui.footer()))
    efile = status().get("file", "")
    ebase = os.path.basename(efile).rsplit(".", 1)[0]
    ui.pump(3.0)
    asked = open(f"{T}/peaks.log").read().splitlines()[peaks0:] if os.path.exists(f"{T}/peaks.log") else []
    check("L4 the file being recorded is never read", not any(ebase in a for a in asked), asked)
    check("L4 and nothing says it cannot be read", "cannot be read" not in ui.last, ui.footer())
    check("L4 no follower: no transcript yet", ui.has("no transcript yet"), ui.last[-600:])
    # a transcriber that follows it, its models loaded, nothing written down yet: no live file at all
    stub = f"{T}/bin/tapebox-scribe"
    shutil.copy(shutil.which("sleep"), stub)
    follower = subprocess.Popen([stub, "60"])
    procs.append(follower)

    def scribe_says(recorded):
        json.dump({"pid": follower.pid, "recording": efile, "state": "live", "percent": 0, "msg": "",
                   "seconds_done": 0.0, "seconds_recorded": recorded}, open(f"{T}/tb/scribe.json.part", "w"))
        os.replace(f"{T}/tb/scribe.json.part", f"{T}/tb/scribe.json")

    scribe_says(2.0)
    check("L4 a follower that wrote nothing yet: live, listening",
          ui.wait("\u25cf live", 6) and ui.wait("listening\u2026 nothing written down yet", 3) and not ui.has("press t"),
          ui.last[-600:])
    scribe_says(12.0)
    check("L4 and how far behind it is, before its first words", ui.wait("12 s behind", 4), ui.last[-600:])
    check("L4 still nothing read of the file being recorded",
          "cannot be read" not in ui.last and not any(ebase in a for a in open(f"{T}/peaks.log").read().splitlines()[peaks0:]))
    ui.send("r")
    check("L4 stopped", until(lambda: status().get("state") == "idle", 6))
    follower.terminate()
    follower.wait()
    os.unlink(f"{T}/tb/scribe.json")
    check("L4 the follower gone: not live any more", ui.gone("\u25cf live", 6))
    tb("set", "folder", rec)
    tidy()
    tb("quit")
    until(lambda: not os.path.exists(f"{T}/tb/engine.sock"), 5)

    # ---------------------------------------------------------------- 8b: any window shape, logo, resources, frames
    ui = new_ui(rows=48, cols=160)
    check("start for shapes", ui.wait("idle", 15))
    check("large: the logo's wordmark and the resource panel", ui.wait("█████", 3) and ui.wait("RESOURCES", 3))
    check("the engine's CPU and memory are shown",
          until(lambda: (ui.pump(0.3), re.search(r"engine\s.*\d+\.\d% .*[KMG]B", ui.last))[1], 6), ui.last[-400:])
    shots = []
    for cols, rows, want in ((50, 16, "make me bigger"), (100, 40, "MIXER"), (160, 50, "RESOURCES"), (230, 65, "-2s"),
                             (80, 20, "1 Deck"), (120, 26, "OUT"), (70, 45, "TRANSCRIPT"), (150, 45, "RESOURCES")):
        ui.resize(rows, cols)
        fits = lambda: len(ui.rows()) == rows and all(len(r) <= cols for r in ui.rows())
        check(f"{cols}x{rows}: {want} and nothing outside", ui.wait(want, 4) and until(fits, 2), ui.last[:200])
        shots.append(f"==== {cols}x{rows} ====\n{ui.last}\n")
    ui.resize(48, 160)
    ui.wait("RESOURCES", 3)
    check("focused: the logo runs at about 30 frames a second", ui.fps(1.5) >= 12)
    ui.send("\x1b[O", 0.5)  # the terminal looks away (a tiled window stays on screen)
    check("unfocused and idle: frames go on", ui.fps(1.5) >= 12)
    tb("start")
    check("unfocused but recording: frames go on", until(lambda: status().get("state") == "recording", 4) and ui.fps(1.5) >= 12)
    shots.append(f"==== 160x48 recording ====\n{ui.last}\n")
    if os.environ.get("UIFIX_DUMP"):  # the screens as text, for a person to look at
        open(os.environ["UIFIX_DUMP"], "w").write("\n".join(shots))
    tb("stop")
    until(lambda: status().get("state") == "idle", 4)
    ui.send("\x1b[I", 0.3)
    check("focused again: frames still run", ui.fps(1.0) >= 12)
    tidy()
    tb("quit")
    until(lambda: not os.path.exists(f"{T}/tb/engine.sock"), 5)

    # ---------------------------------------------------------------- R7: an engine that never answers
    os.makedirs(f"{T}/hang", mode=0o700)
    srv = socket.socket(socket.AF_UNIX)
    srv.bind(f"{T}/hang/engine.sock")
    srv.listen(8)
    open(f"{T}/hang/engine.lock", "w").close()
    hang_env = dict(env, TAPEBOX_RUN_DIR=f"{T}/hang")
    env_saved = env
    env = hang_env
    ui = new_ui()
    check("a hung engine: the window does not pretend to be connected", ui.wait("reconnecting", 9) or ui.wait("does not answer", 1))
    check("and says why", ui.wait("The engine does not answer", 6) or "does not answer" in ui.footer(), ui.footer())
    cpu0 = sum(map(float, open(f"/proc/{ui.p.pid}/stat").read().split(")")[1].split()[11:13]))
    ui.pump(5.0)
    cpu1 = sum(map(float, open(f"/proc/{ui.p.pid}/stat").read().split(")")[1].split()[11:13]))
    check("it does not spin meanwhile", (cpu1 - cpu0) / os.sysconf("SC_CLK_TCK") < 1.5, cpu1 - cpu0)
    ui.p.send_signal(signal.SIGTERM)
    check("SIGTERM still ends it, terminal restored", ui.exited() == 0 and ui.restored())
    env = env_saved
    srv.close()
finally:
    tidy()
    subprocess.run([f"{BIN}/tapebox", "quit", "force"], env=env, capture_output=True)
    for p in procs:
        p.terminate()
    for p in procs:
        try:
            p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            p.kill()  # our own child only
            p.wait()
    pw.terminate()
    pw.wait()
    shutil.rmtree(T, ignore_errors=True)
print("uifix: all ok" if fails == 0 else f"uifix: {fails} FAILED")
sys.exit(1 if fails else 0)
