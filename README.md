# tapebox

An audio recorder for calls on Linux (PipeWire). It records three things at once, each on its own
fader:

- **Microphone**: you (the default microphone, or one you name).
- **Call**: what the call app plays, taken from the app itself, not from the speakers. By default
  "the call" is every program that is listening to a microphone right now (Discord, a browser in a
  call, a game with voice chat...); apps can also be pinned as the call for good.
- **Other sounds**: everything else that plays (music, games, videos). Muted until you ask for it,
  so a call recording is a call recording.

The mix goes through a master fader and a look-ahead limiter into one file (FLAC, WAV, Ogg Opus or
MP3); optionally every channel is also written to a file of its own, as it came in before the faders,
for editing later.

**The terminal UI** (`tapebox ui`): name the next recording, Record, the levels of the microphone and
the call, Tab through the mixer strips, Stop, and the file is in the list.

![tapebox ui: a call recorded in the terminal, with the turning cassette logo, the mix and the mixer's level meters](docs/tui.gif)

**The window** (`tapebox gui`, GTK 4): the same recorder. Narrowed while it records, it goes from three
columns to two.

![tapebox gui: a call recorded in the glass-themed window, the cassette turning, the mix in lanes, then the window narrowed to two columns and widened again](docs/gui.gif)

**Live transcription**: the text comes in while you record (here Whisper's smallest model, on the
processor; the waits are played 2.5 times faster), and the full pass replaces it at Stop.

![live transcription: lines marked live appear during a two-person call, then the final transcript with Me and Call](docs/live.gif)

**`tapebox share`**: one web page for someone who was not there, with the audio inside, the transcript
following the voice, and a click on a line to jump there.

![tapebox share: the page made from a recording, playing, the transcript line lighting up, a click on a later line jumping to it](docs/share.gif)

The voices in these clips are public-domain LibriVox readings and a synthetic demo meeting
(`tests/data`). `docs/shoot/` films them again, in a headless session of their own.

    tapebox                        the window: the terminal UI in a terminal, else the graphical one
    tapebox start [NAME]           record (the engine starts by itself)
    tapebox stop                   finish the file and print its name
    tapebox toggle                 start, or stop: one key does both
    tapebox pause | resume         the paused time is not in the file
    tapebox status [--json]        what runs, the mixer, who is plugged into what
    tapebox set NAME VALUE         a setting (below), applied at once, also during a recording
    tapebox pin APP | unpin APP    an app that always counts as the call (ids: see status --json)
    tapebox watch                  the engine's events, one JSON line each (levels 25 times a second)
    tapebox watch quiet            the same without the levels; does not keep the engine (for status bars)
    tapebox ui                     the terminal window (below)
    tapebox gui [--theme ...]      the graphical window (below)
    tapebox bar                    a status bar module (waybar): one JSON line per change, never starts the engine
    tapebox info FILE...           length, rate and channels of finished files (JSON lines)
    tapebox peaks FILE [BINS]      a waveform: the loudest sample of each slice (JSON)
    tapebox convert FROM TO        a copy in the format TO's extension names (never over a file)
    tapebox share FILE [--html] [--video] [--subtitles] [--from T] [--to T] [--out DIR] [--open] [--json]
                                   what to send to someone who was not there (below)
    tapebox quit [force]           stop the engine (refused during a recording without force)

`--notify` after a command shows its answer as a desktop notification (for key binds), `--json` prints
the engine's raw answer. `--help` (or `-h`) after any command prints the list of commands and does
nothing else. Personal tooling published as it is: patches are welcome, there is no
support promise.

## How it works

One process, the **engine** (`tapebox engine`, started on demand, gone five seconds after the last
command or window left it and no recording runs), is a node on PipeWire with six input ports
(`mic_FL`, `mic_FR`, `call_FL`, ..., `other_FR`). It watches the sound graph and plugs the right
outputs into them itself, the way a patch bay would:

- the chosen microphone into `mic` (a mono microphone on both sides);
- every app stream into `call` or `other`, following the rules above, and again whenever a stream
  appears, disappears, or its program starts or stops using a microphone. A call that begins during
  a recording is plugged in when it begins;
- loopbacks and filter chains (`node.link-group`), level meters (`stream.monitor`), streams that ask
  to be left out (the property `tapebox.ignore = true`: a player of recordings sets it, so that what
  it plays never lands in a new recording) and whatever the `ignore` setting names are left alone.

Because everything arrives in one node, PipeWire keeps the three inputs on one clock: no drift
between your voice and the call. The links go away with the engine, and no session-manager policy is
involved. App volumes apply (what an app plays quietly is recorded quietly), the speaker volume does
not.

Nothing is plugged in while nobody listens: the inputs are connected only during a recording or while
a client holds a `watch` (a mixer window showing meters). And a window showing meters is never what
switches a microphone on: while nobody records, the microphone is plugged in only as long as an app
has it open anyway (a call), so its meter moves during a call and stands still otherwise. A recording
opens it, and lets go of it when it ends. (A passive link would not do this: once the recorder runs
for the sound of any app, PipeWire wakes everything that feeds it.)

Bluetooth headsets switch to their headset profile while Tapebox records from their microphone
(music quality drops meanwhile): a small capture stream of the engine's own, `tapebox-mic-wake`,
sits on the headset's microphone while it is plugged in, which is what the session manager waits
for to switch; the headset goes back to its music profile a little after.

The file's time is the clock's time: paused time is left out, and time in which the sound system
did not run the node (nothing connected, a hiccup) is written as silence, so a recording is as long
as the call was. When the sound system changes its sample rate during a recording (a Bluetooth
headset joins), the recording goes on in a new file, `Name part 2`; a file holds one rate.

All the files of a recording line up frame for frame: the limiter looks 5 ms ahead, so the mix is
that much late, and the channel files are held back by the same amount.

Recording runs in the real-time thread and never waits for the disk: blocks go into queues that a
writer thread empties. If the disk cannot follow for about ten seconds, whole blocks are dropped and
counted (`status` says how much was lost). A WAV keeps its header current, so a recording cut short
by a power loss is still a readable file; the other formats are streams and need no such care.
Asked to stop (SIGTERM, logout), the engine finishes the file first.

## Settings

`~/.config/tapebox/settings.conf` (`TAPEBOX_SETTINGS` for another path), `name=value` lines, written
by `tapebox set`:

| Name | Values | |
|---|---|---|
| `mic.volume`, `call.volume`, `other.volume`, `master.volume` | -60 to 12 (dB), `off` | the faders; -60 is silence |
| `mic.mute`, `call.mute`, `other.mute` | on, off, toggle | a muted channel is not recorded anywhere, its own file included |
| `mic.source` | `default`, `none`, a node name | the microphone (`pactl list short sources` lists names) |
| `call.auto` | on, off | programs listening to a microphone are the call |
| `call.apps` | comma list of app ids | always the call (`pin` / `unpin` edit it) |
| `limiter` | on, off | hold the mix under -1 dBFS without clipping it |
| `format` | flac, wav, opus, mp3 | FLAC and WAV are 16 bit; Opus about 96 kbit/s, MP3 a high VBR quality |
| `stems` | on, off | one more file per channel: `Name (Microphone).flac`, `(Call)`, `(Other sounds)` |
| `folder` | a full path | where recordings go (default `~/Music/Tapebox`, or `TAPEBOX_DIR`) |
| `ignore` | comma list of globs | node names or app ids never recorded (default: `TAPEBOX_IGNORE`) |

Recordings are named `Recording 2026-12-07 22.10.03.flac` unless `start` gets a name; a taken name
gets ` (2)`. The environment: `TAPEBOX_DIR`, `TAPEBOX_IGNORE` (defaults for the two settings),
`TAPEBOX_SETTINGS`, `TAPEBOX_RUN_DIR` (the socket and the engine's log; default
`$XDG_RUNTIME_DIR/tapebox`), `TAPEBOX_LIVE_STALL` (seconds, 60 by default, 1 to 86400: how long the
live transcriber waits with nothing recorded before it takes a silent engine for a crashed one),
`TAPEBOX_LIVE_KEEP` (seconds, 300 by default, 1 to 86400: how much of the live copy stays on the disk;
what is older is freed as the call goes on, so a 2-hour call takes about 20 MB there, not 460 MB).

An app's id is its program name (`application.process.binary`), else its application name. Electron
apps all call themselves "Chromium": tapebox shows the name found in their command line instead
(their profile folder: Vesktop, Signal...), while the id stays the program name.

## For programs: the socket

`$XDG_RUNTIME_DIR/tapebox/engine.sock`, lines of text in, one JSON object per line out. Every
request (`status`, `start NAME`, `stop`, `toggle`, `pause`, `resume`, `set NAME VALUE`, `pin APP`,
`unpin APP`, `watch`, `ping`, `quit`) gets one answer, the whole state with `"re"` (the request),
`"ok"` and `"msg"`. After `watch` the connection also receives `{"ev":"state",...}` whenever the
state changes and `{"ev":"lv","t":SECONDS,"mic":[L,R],"call":[L,R],"other":[L,R],"out":[L,R],"gr":DB}`
25 times a second: peaks in dBFS (-120 = silence), the inputs before their faders, `out` what is
written, `gr` the limiter's gain. A window that draws meters is a client like any other.
`watch quiet` gets the answer and the state events only: no level lines, it does not plug the inputs
in and it does not keep the engine (the engine leaves after its linger, the quiet connection is closed).

## Terminal UI

`tapebox ui` (or `tapebox-ui` directly) opens a window in the terminal: a dark glass look with a recorder
deck (a cassette and the buttons [Record]/[Stop] and [Pause]/[Resume]), four mixer strips (microphone, call,
other, recording) with live stereo level meters, the list of recordings with a waveform player, and the
transcript. It talks to the engine over the socket: it starts it when the window opens and brings it back after
a crash, but an engine you stopped (`tapebox quit`) stays stopped until you ask for something (r). Linux with
PipeWire only; the terminal needs 256 colors, mouse reporting and UTF-8.

    r / Ctrl+R record or stop     p pause or resume     n name of the next recording
    f next format                 s channel files       F folder (Tab completes)    o open the folder
    Tab next strip                Left/Right fader 0.5 dB (Shift: 3 dB)   0 fader to 0 dB
    m mute      l limiter         M microphone picker (or click "Microphone: ..." on the MIC strip)   a apps (pin to the call)
    Up/Down select a recording    Enter play/pause      Space pause   Left/Right seek 5 s
    R or F2 rename                Delete to the trash (press twice)       c copy in another format
    L channel to listen to        t transcribe          x stop          y copy the text
    S share (page, video, subtitles; S again while it runs stops it)
    O open the .txt               T transcribe each new recording         g language
    N or click a speaker: rename  1 2 3 4 tabs (small terminals)         ? help
    q or Esc quit (a recording goes on)   Ctrl+C quits from anywhere   Ctrl+L redraw

While recording, a microphone that stays below -60 dBFS for 5 seconds is called out in the deck and on the
message line ("The microphone hears nothing: press M to pick another") until sound arrives.

The window fits any size a tiling window manager gives it: one column when narrow, one row of deck, mixer and
mix when short, three columns with a big mix and a spinning cassette logo when large, a small card when tiny,
and a resource panel (CPU and memory of the engine, the window and the transcriber, disk rate, time left) where
there is room. The logo is animated at 30 frames a second, focused or not (a tiled window is still on screen);
about 1 % of one core.

The mouse works everywhere: click buttons and rows, drag or scroll on a fader, click in the waveform to seek.
Programs are found through `TAPEBOX_BIN`, else next to the binary, else in `PATH`. Trash needs `gio`,
the folder `xdg-open`, the clipboard `wl-copy` or `xclip` (otherwise the text goes out as OSC 52).

## Graphical window

`tapebox gui` (or `tapebox-gui`, or Tapebox in the applications menu) opens the same recorder as a GTK 4
window: the deck with one Record/Stop button and Pause, the microphone picker, the four mixer strips with
meters, the list of recordings with a waveform player and Share (a web page, a video, subtitles: as
`tapebox share`), the transcript with its speakers (live while a call is recorded, as in the terminal UI), a
resource panel and the spinning cassette. It follows its size like the terminal UI: one column with pages (Alt+1..4) when
narrow, two columns, three with the mix in lanes when large. It talks to the same engine, so the window,
the terminal UI, a bar module and the commands can all be open at once.

    tapebox gui --theme glass      the default: dark translucent panels in the terminal UI's colours
    tapebox gui --theme ice        a light bevelled look, square corners
    tapebox gui --theme FILE.css   your own: GTK CSS that defines the tb_* colours (see tapeboxgui/themes/)

`TAPEBOX_GUI_THEME` does the same as `--theme` (the argument wins). A theme file that is missing or does
not parse falls back to glass, and says why on stderr.

`tapebox` without a command picks the window by where it was started: in a terminal, the terminal UI;
from a desktop (a launcher, a key bind: no terminal, `WAYLAND_DISPLAY` or `DISPLAY` set), the graphical
window when it is installed; otherwise it prints the list of commands. `tapebox ui` and `tapebox gui`
choose one.

The window is optional: it needs Python 3 with PyGObject and GTK 4 (`python-gobject`, `gtk4`), and
GStreamer for playback (`gst-plugins-base`; `gst-plugins-good` keeps what it plays out of new
recordings). Everything else works without them. `make install` puts it in `PREFIX/lib/tapebox/gui`,
with `tapebox-gui`, a desktop entry and an icon (`io.github.comus3.Tapebox`).

The window has no key of its own: `tapebox toggle` starts and stops a recording, so bind it to a key in
your desktop. For example, Hyprland: `bind = SUPER ALT, A, exec, tapebox toggle --notify`; Sway:
`bindsym Mod4+Mod1+a exec tapebox toggle --notify` (`examples/labwc-keybinds.xml` has the labwc one).

## A bar module

`tapebox bar` prints one JSON line (`text`, `alt`, `class`, `tooltip`) whenever what a status bar shows
changes: class `idle` / `recording` (`● 3:12`, counting) / `paused` (`⏸ 3:12`), and `error` for 10 seconds
when a recording ended badly. It watches the engine quietly: it never starts it, never keeps it alive, and
reconnects by itself when the engine comes back. A waybar module (see `examples/waybar.jsonc`):
`"custom/tapebox": {"exec": "tapebox bar", "return-type": "json", "format": "{text}", "on-click-middle": "tapebox toggle --notify"}`.

## Transcription: what is said, and by whom

    tapebox transcribe "Recording 2026-12-08 14.00.00.flac"
    tapebox set transcribe on            # every finished recording is written down by itself
    tapebox set transcribe.language fr   # what is spoken in them (auto: whatever is heard)

Writes `NAME.transcript.txt` (to read: `[0:05] Me: ...`, one paragraph per turn) and
`NAME.transcript.json` (for programs, and where names are kept) next to the recording. Everything
happens on this computer, nothing is sent anywhere: a separate program, `tapebox-scribe`, so that the
recorder stays small; `tapebox transcribe` starts it in a memory-limited systemd scope
(`TAPEBOX_SCRIBE_MEMORY`, 8G by default), at a low priority, one at a time (a second one waits).
`TAPEBOX_SCRIBE` (an absolute path) runs another program in place of `tapebox-scribe`.

- **Live**: with `transcribe on` the text appears while you record (dimmed, marked "● live"), and the
  full pass replaces it once the recording stops. In `tapebox ui`, pick an older recording during the
  call to see its own transcript; Up at the top of the list brings the live one back. The engine
  hands a 16 kHz copy of the microphone and of the others to a second `tapebox-scribe` (one thread
  less than the full pass, at a low priority), which writes down what was said about 10-20 s after it
  was said (a passage waits for a pause after 8 s of speech; with no pause, it ends after 12 s,
  between two words). On the graphics card it uses the
  configured model; on the processor a light one from the models' folder: base or small when you put
  one there (from huggingface.co/ggerganov/whisper.cpp), else tiny, which `scripts/tapebox-models`
  fetches (rough, but the full pass with the configured model replaces it). With none of them and
  only a heavy model (medium, large), nothing is written down live (the full pass does the work at
  the end; the status says so). When it falls more than two minutes behind it skips ahead and marks
  the gap. A pause is waited out; when the recorder dies, or finishes the recording without a word,
  what it wrote is written down. Transcriptions take turns: the live one holds its turn for the whole
  call, so a `tapebox transcribe` started during a call waits until the call is written down. The
  live files sit in `$XDG_CACHE_HOME/tapebox/live` (else `~/.cache/tapebox/live`), are removed when
  the full pass is done, and left-overs of a crash are swept after a day.
- **Speech**: Whisper large-v3-turbo through whisper.cpp, on the graphics card when one has room
  (CUDA or Vulkan, as ggml has them; else the processor, half its cores). Silences are cut out first
  (Silero VAD): over silence or noise Whisper invents sentences. A long recording goes through in
  20-minute blocks cut at quiet moments. The language is detected once there is enough speech, then
  kept. Lines Whisper is known to make up (subtitle credits) and sentences said in a loop are left out.
  When it writes a passage without punctuation, the block is done again with a few punctuated words
  shown first.
- **Who speaks, by file**: a recording made with "one more file per channel" has the microphone and
  the call apart: "Me" and "Call" (`--me NAME` for another name), exactly, whoever talks over whom.
  The call heard again by the microphone (loudspeakers) is recognised and left out. This is the best
  way to record a call you want written down: switch channel files on.
- **Who speaks, by ear**: inside one file (several people around one microphone, several people in
  the call) the voices are told apart by a speaker model (WeSpeaker ResNet34 through onnxruntime, on
  the processor): each stretch of speech becomes a voice print, the prints are grouped (careful: one
  voice called two is worse than two rare voices called one), and each word goes to the voice heard
  when it was said, a turn ending at a full stop when there is one nearby. `--voices N` when you know
  how many people sat at the microphone, `--voices off` for one voice.
- **Names**: `tapebox transcribe --name REC call-1 Jeremy` renames a speaker (in both files);
  `--remember` also keeps what that voice sounds like (numbers, not sound) in
  `~/.local/share/tapebox/voices.json` (readable by you only), and the next recordings call that voice
  Jeremy by themselves. `--known` lists the remembered voices, `--forget NAME` drops one.
- **Models**: `scripts/tapebox-models` fetches them once (1.7 GB, checked by SHA-256) into
  `TAPEBOX_MODELS` (else `~/.local/share/tapebox/models`). `--model small` (or a path, or
  `TAPEBOX_SCRIBE_MODEL`) for another Whisper model, `--device cpu|gpu`.
- **For programs**: `--events` prints JSON lines (`start`, `progress`, `heard` as sentences come,
  `voices`, `done`, `error`); the one at work also keeps `$XDG_RUNTIME_DIR/tapebox/scribe.json` up to
  date (pid, recording, state, percent), so a window shows transcriptions it did not start.

How good it is, measured on public-domain readings put together into conversations
(`tests/scribe.sh` keeps a small version of this): the words are what large-v3-turbo gives (very good
in French and English, names sometimes misspelled: `--prompt "Jeremy, Tapebox"` helps); speakers by
file 100%; two or three voices in one file 94 to 99% of the speaking time to the right person, six
voices 96%, single voices never split. Real rooms (two people on one laptop microphone, cross talk)
are harder than readings: use channel files when you can.

## Sharing

    tapebox share "Recording 2026-12-08 14.00.00.flac"
    tapebox share REC --from 12:30 --to 18:00 --out ~/Desktop

Makes, next to the recording (or in `--out DIR`), what you can send to somebody who was not in the call:

- **`NAME.html`**: one page that plays the recording with the transcript in step: click a line to
  jump there, the line being said is lit, a waveform to seek in. One file, no network: the audio is
  inside it, nothing is fetched, nothing runs from elsewhere. Opens in any browser.
- **`NAME.mp4`**: a video for chats (a moving waveform, the speakers' names, the subtitles burned in,
  plus a subtitle track you can turn off). It needs `ffmpeg` (optional: with libx264, aac, libass and a
  few common filters); without it, or with one too old, the video is skipped and the rest is made.
  Chats refuse big files (Discord's free limit is 10 MB: about 20 minutes at this size), so for a long
  recording share a part with `--from` / `--to`.
- **`NAME.srt`** and **`NAME.vtt`**: the subtitles, for a video player or an editor.

Without a transcript (`tapebox transcribe`) the page and the video are made without text, and the
subtitles are skipped. `--html`, `--video` and `--subtitles` choose what to make (default: all).
Everything is made on this computer and nothing is uploaded; every file is written whole or not at
all, never over a recording, and replaced when you run the command again.

`--from T` and `--to T` share a part: T is `75`, `1:15`, `1:02:03` or `1:15.5` (seconds from the
start). Only `--from`: to the end; only `--to`: from the start; a `--to` past the end means the end.
The files are named `NAME (1m15s-2m00s).html` (units, and a tenth when a time is not a whole second: `NAME (0m00.5s-0m00.9s).html`; an hour shows as `1h02m03s`), and times in them start at 0:00 at the cut. A part is cut
from the transcript too: a line that straddles the cut keeps its whole text (only its timing is trimmed), so its first words may have been said before the cut.

`--open` opens the page in the browser afterwards. `--json` prints one line:
`{"ok":true,"recording":"...","transcript":true,"made":[{"kind":"html","path":"...","bytes":123}],"skipped":[{"kind":"video","why":"..."}],"notes":[]}`
(on failure `"ok":false` and `"error"` instead of `recording` and `transcript`, still with what was made). Exit codes: 0 everything asked for was made, 2 made, but
something was skipped (no transcript for the subtitles, no ffmpeg for the video), 1 failed.

## Build

    make            # needs gcc, pkg-config, libpipewire, libsndfile
                    # the transcriber too when whisper.cpp + libsamplerate are there (and onnxruntime
                    # for the voices); make SCRIBE= without it, make VOICE= without the voices
    make check      # unit tests, then the end-to-end tests (below)
    make install PREFIX=/usr/local      # or: make install-flat DEST=~/.local/lib/tapebox
    make check-gui  # the graphical window's tests alone (skipped without PyGObject + GTK 4)

Needs glibc 2.29 or newer (posix_spawn with a working directory).

C17, every warning an error, `-fanalyzer`, hardening flags (`strict.mk`); the tests run under ASan
and UBSan. The end-to-end test (`tests/e2e.sh`) starts a PipeWire of its own in a scratch directory
(no devices, no session manager), a fake microphone and fake apps that play known tones, and measures
every recording tone by tone: who was recorded, on which side, how loud, for how long. It cannot
reach your sound system, and is skipped where `pipewire`, `pw-link`, `pw-metadata` or `python3` is
missing. `tests/scribe.sh` writes down real speech (three short LibriVox readings in `tests/data`,
public domain) with Whisper's smallest model on the processor: two voices told apart, the channel
files, a renamed and remembered voice known again, blocks, errors; it says so and passes when the
models are not there.

Opus and MP3 need a libsndfile built with them (1.1 or later); `status --json` lists what this one
can write under `"formats"`.

## Not there

Trimming and editing (use an audio editor on the files), video (see a screen recorder), recording
without PipeWire. Recording other people needs their consent in most places: that part is yours.

GPL-3.0-or-later.
