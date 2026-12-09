# tapebox

A call recorder for Linux (PipeWire). You hit record, it grabs your mic and the call, and when you stop
you get the audio, a transcript with who said what, and a page you can send to people who missed it.

I built it because I wanted to record my meetings on Linux without sending the audio to some random
cloud, and nothing did mic + call + transcript + "send it to the team" in one go. Everything runs on
your machine.

## What it looks like

The terminal UI (`tapebox ui`):

![tapebox ui: a call recorded in the terminal, with the turning cassette logo, the mix and the mixer's level meters](docs/tui.gif)

The GTK window (`tapebox gui`), same recorder, adapts to whatever size you give it:

![tapebox gui: a call recorded in the glass-themed window, the cassette turning, the mix in lanes, then the window narrowed to two columns and widened again](docs/gui.gif)

Live transcription, the text shows up while you talk (sped up 2.5x here, smallest model on CPU):

![live transcription: lines marked live appear during a two-person call, then the final transcript with Me and Call](docs/live.gif)

`tapebox share`, one HTML file with the audio and the transcript, click a line to jump there. It's light
(about 17 MB for an hour of meeting), opens on any device with a browser (phone too), no app, no account,
no internet needed. Just send the file:

![tapebox share: the page made from a recording, playing, the transcript line lighting up, a click on a later line jumping to it](docs/share.gif)

(The voices in these are public domain LibriVox readings plus a fake demo meeting. `docs/shoot/` remakes
the GIFs in a headless session.)

## What it does

- **3 channels, 3 faders**: your mic, the call, and everything else (music, games... muted by default so
  a call recording stays a call recording).
- **The call is grabbed from the app itself**, not from your speakers. By default "the call" is any app
  that's using a mic right now (Discord, Meet in a browser, a game with voice chat). You can also pin apps.
- **One file out**: FLAC, WAV, Opus or MP3, through a limiter so it doesn't clip. Optionally one extra
  file per channel if you want to edit later.
- **Transcription, local**: Whisper (whisper.cpp) on your GPU if you have one, else CPU. It can run
  live while you record and then does a proper pass when you stop.
- **Who said what**: it tells the voices apart, even several people on the same call track. Rename a
  voice once and it remembers it next time.
- **Share**: an offline HTML page, an MP4 with subtitles burned in, and SRT/VTT.
- **Two UIs + CLI**: terminal UI, GTK 4 window, plain commands for key binds, and a waybar module. They
  all talk to the same engine so you can have them all open at once.

Real test: a 57 min meeting with 4 people on Google Meet, transcribed in a few minutes on an RTX 5060 Ti,
all 4 voices split right, sent to everyone as one 16 MB HTML file.

## Install

Arch: I keep a small signed repo with my packages. Trust the key once and add it to pacman:

```
curl -fsSLO https://raw.githubusercontent.com/comus3/arch-repo/main/comus3.gpg
gpg --show-keys comus3.gpg      # should show 4BDE3930551EC3D27840CE0A7702B773B70EA306
sudo pacman-key --add comus3.gpg
sudo pacman-key --lsign-key 4BDE3930551EC3D27840CE0A7702B773B70EA306
```

Then add this to `/etc/pacman.conf`:

```
[comus3]
Server = https://raw.githubusercontent.com/comus3/arch-repo/main/$arch
```

```
sudo pacman -Sy tapebox
tapebox-models        # downloads the speech models once (1.7 GB)
```

Updates come with `pacman -Syu`. Rather build it yourself? `cd packaging && makepkg -si`.

From source:

```
make                  # needs gcc, pkg-config, libpipewire, libsndfile
                      # + whisper.cpp, libsamplerate, onnxruntime for the transcription
make install PREFIX=/usr/local
scripts/tapebox-models
```

The GTK window is optional: it needs `python-gobject`, `gtk4` and GStreamer (`gst-plugins-base`,
`gst-plugins-good`). `ffmpeg` is only needed for the MP4. Everything else works without them.

## Using it

```
tapebox                 opens the UI (terminal UI in a terminal, GTK window from a launcher)
tapebox start [NAME]    record
tapebox stop            stop, prints the file
tapebox toggle          start or stop, put this on a key
tapebox pause | resume
tapebox status          what's recording, what's plugged where
tapebox transcribe FILE
tapebox share FILE
```

Bind `tapebox toggle --notify` to a key and you can start/stop a recording from anywhere. Hyprland:
`bind = SUPER ALT, A, exec, tapebox toggle --notify`. Sway: `bindsym Mod4+Mod1+a exec tapebox toggle --notify`.
There's a labwc example in `examples/`.

Recordings go to `~/Music/Tapebox`. Every command has `--help`.

### Terminal UI keys

```
r record/stop      p pause        n name the next recording     f format     s one file per channel
Tab next panel     ←→ fader       m mute     M pick the mic     a pin apps to the call
↑↓ pick a recording     Enter play     R rename     Del trash     c convert
t transcribe (asks first if it has one)   T transcribe every new recording   g language
N rename a voice   S share        ? help     q quit (recording keeps going)
```

Mouse works too: click buttons, drag faders, click the waveform to seek.

While you record, the first row of the list is the recording being made ("* Recording now", with its length).
It is selected by itself and shows the live transcript; click another row to read that recording, click the
first row (or press Up above the newest) to come back. `t` on that row never touches another recording: it turns
"transcribe" on if it was off, so the recording is written down when you stop (live text starts with the next
recording: the live follower only starts with a recording). `t` on a recording that already has a transcript asks
before it writes it again (the text and the names you gave are replaced).

### GTK window

`tapebox gui`, or Tapebox in your app menu. Two themes: `--theme glass` (default, dark and see-through)
and `--theme ice` (light, square). Or bring your own CSS: `--theme my.css` (see `gui/tapeboxgui/themes/`).

## Transcription

```
tapebox transcribe "Recording 2026-12-08 14.00.00.flac"
tapebox set transcribe on              # transcribe every recording automatically (and live)
tapebox set transcribe.language fr     # or auto
```

You get `NAME.transcript.txt` (to read) and `NAME.transcript.json` next to the recording. Nothing leaves
your computer.

- **Model**: Whisper large-v3-turbo by default. On the GPU it's fast (57 min in a few minutes on a 5060 Ti).
  On CPU it works, just slower.
- **Live**: with `transcribe on` the text shows up about 10-20 s after it's said, then gets replaced by the
  full pass when you stop. On CPU live uses a small model so it keeps up.
- **Who's who**: if you turn on "one file per channel", it knows for sure what's you and what's the call.
  Inside one track (like 3 people on the call) it separates the voices by ear. In my tests that's 94-99% of
  the talking time given to the right person. Cross talk is the hard part.
- **Names**: rename a voice in the UI (N in the terminal, click the speaker in the window) or with
  `tapebox transcribe --name REC call-1 Jeremy --remember`. With `--remember` it'll recognize that voice in
  later recordings (it stores numbers, not audio, in `~/.local/share/tapebox/voices.json`).
- **Tip**: `--prompt "Jeremy, Tapebox"` helps it spell names right.

## Sharing

```
tapebox share "Recording 2026-12-08 14.00.00.flac"
tapebox share REC --from 12:30 --to 18:00      # only a part
```

- **`NAME.html`**: one file, audio inside, transcript that follows along, click a line to jump. Light, about
  17 MB for an hour, so it goes through mail, Slack, Teams, Drive, whatever. Opens offline in any browser, on a
  laptop or a phone, nothing to install. Just send the file.
- **`NAME.mp4`**: a video with the subtitles burned in, for chats. Needs ffmpeg. Discord's free limit is
  10 MB (about 20 min), so use `--from`/`--to` for long calls.
- **`NAME.srt` / `NAME.vtt`**: plain subtitles.

`--html`, `--video`, `--subtitles` to pick, `--out DIR` to put them somewhere else, `--open` to open the
page right after.

## Settings

`~/.config/tapebox/settings.conf`, but just use `tapebox set NAME VALUE` (works mid-recording too):

| Setting | Values | |
|---|---|---|
| `mic.volume`, `call.volume`, `other.volume`, `master.volume` | -60 to 12 dB | the faders |
| `mic.mute`, `call.mute`, `other.mute` | on / off / toggle | muted = not recorded at all |
| `mic.source` | `default`, `none`, a node name | which mic |
| `call.auto` | on / off | apps using a mic count as the call |
| `call.apps` | app ids | always the call (`tapebox pin APP`) |
| `limiter` | on / off | keeps the mix from clipping |
| `format` | flac, wav, opus, mp3 | |
| `stems` | on / off | one extra file per channel |
| `folder` | a path | where recordings go |
| `ignore` | globs | nodes or apps to never record |
| `transcribe`, `transcribe.language` | on / off, auto / fr / en... | |

## How it works (short version)

- One small engine (`tapebox engine`) sits on PipeWire as a node with inputs for mic, call and other. It
  watches the audio graph and plugs the right apps in itself, like a patch bay. It starts when you need it
  and quits a few seconds after you're done.
- Everything comes into one node, so mic and call stay in sync, no drift.
- It doesn't turn your mic on just to show a meter. The mic is only opened when you record (or when a call
  already has it open).
- Bluetooth headsets switch to headset mode while recording and back after.
- Recording never waits on the disk. If the sample rate changes mid-call (BT headset joins), it keeps going
  in `Name part 2`.
- Stopping the engine (logout, SIGTERM) finishes the file first. A power cut still leaves a readable WAV.

Programs can talk to it on `$XDG_RUNTIME_DIR/tapebox/engine.sock`: text in, one JSON line out (`status`,
`start NAME`, `stop`, `watch` for live levels...). `tapebox bar` is a ready-made waybar module, see
`examples/waybar.jsonc`.

## Tests

`make check`. Strict C17, every warning is an error, `-fanalyzer`, ASan + UBSan. The end-to-end tests spin
up their own private PipeWire with fake mics and fake apps playing known tones, and check every recording
tone by tone. They never touch your real audio. The transcription tests use real speech (public domain
LibriVox) with the smallest model.

## Not in here

Editing (use an audio editor), video, anything without PipeWire. And recording people usually needs their
OK, that part's on you.

This is my personal tool that I'm sharing as is. PRs welcome, no support promises.

GPL-3.0-or-later.
