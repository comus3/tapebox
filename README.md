# tapebox

[![build and test](https://github.com/comus3/tapebox/actions/workflows/ci.yml/badge.svg)](https://github.com/comus3/tapebox/actions/workflows/ci.yml)

tapebox is a meeting and call recorder and transcriber for Linux. Record a call, then send everyone a single HTML file with the audio and a transcript that
says who said what. They open it, click any line, and hear that moment of the call.

Website: https://comus3.github.io/tapebox/ · [try a page it made](https://comus3.github.io/tapebox/demo/) (the live demo)

Recording in the terminal UI (`tapebox ui`):

![tapebox ui: a call recorded in the terminal, with the turning cassette logo, the mix and the mixer's level meters](docs/tui.gif)

What everyone gets afterwards (`tapebox share`):

![tapebox share: the page made from a recording, playing, the transcript line lighting up, a click on a later line jumping to it](docs/share.gif)

That page is the part I'm proudest of. People who missed the meeting don't need an app, an account or a
link that expires: it's one file of about 17 MB per hour, it plays offline in any browser (phones too),
and it goes through mail, Slack, Teams, Drive or a USB stick. In the page you can search the transcript
(`/`), show only one speaker's lines, and jump around with the waveform or the arrow keys.

I wanted to record my meetings on Linux without sending the audio to some cloud, and nothing did mic +
call + transcript + "send it to the team" in one go. Here the recording, the transcription and the page
all happen on your machine.

From the command line:

```
tapebox start                 # records your mic + the call (Discord, Meet, anything using a mic)
tapebox stop                  # prints the recording's file name
tapebox transcribe REC        # local Whisper, tells the voices apart
tapebox share REC             # REC.html next to the recording (+ an MP4 and subtitles)
```

Or press S in the terminal UI, or Share in the window. With `tapebox set transcribe on` every recording
gets transcribed when you stop. To send only a part, use `--from 12:30 --to 18:00`.

## The recorder

The terminal UI is the one at the top. There's also a GTK window (`tapebox gui`), same recorder, that
adapts to whatever size you give it. Here it is with live transcription, the text shows up while you talk
(sped up 2.5x, smallest model on CPU):

![live transcription: lines marked live appear during a two-person call, then the final transcript with Me and Call](docs/live.gif)

(The voices in these are public domain LibriVox readings plus a fake demo meeting. `docs/shoot/` remakes
the GIFs in a headless session.)

## What it does

- A fader each for your mic, the call, and everything else. "Everything else" (music, games...) is muted
  by default.
- The call audio comes straight from the app instead of your speakers, so the rest of what your PC plays
  goes to the "everything else" fader. By default "the call" is any app using a mic right now (Discord, Meet in a browser, a game
  with voice chat), and you can pin apps too.
- You get one file, FLAC, WAV, Opus or MP3, through a limiter so it doesn't clip. If you want to edit
  later, it can also write one file per channel.
- Transcription runs locally with whisper.cpp, on the GPU if you have one. It can go live while you
  record, then does a proper pass when you stop.
- It tells voices apart, even several people on the same call track. Name a voice once and it
  recognizes it in later recordings.
- Sharing gives you an offline HTML page, an MP4 with burned-in subtitles, or SRT/VTT.
- There's a terminal UI, a GTK 4 window, plain commands for key binds and a waybar module. They all
  talk to the same engine, so you can have them all open at once.

The biggest real test so far: a 57 min Google Meet with 4 people. Transcribing took a few minutes on an
RTX 5060 Ti, all 4 voices were split right, and everyone got the recap as one 16 MB HTML file.

## Install

| System | How | Transcription |
|---|---|---|
| Arch | pacman, my signed repo | yes, CPU or GPU |
| Ubuntu 24.04 and newer | apt, my signed repo | yes, CPU only |
| Debian 13 | apt, my signed repo | yes, CPU only |
| Fedora | from source | build whisper.cpp first (Rawhide has it) |

It needs PipeWire (most desktops already run it) and the packages are for x86_64. The `.deb` needs a CPU with
AVX2, so roughly 2013 or later. Every push is built and tested on Arch, Debian 13, Ubuntu 24.04, Ubuntu 26.04 and
Fedora. I run it on Arch; on the others the tests run on fake mics and fake calls, so if
something is off with your real setup, open an issue.

### Ubuntu and Debian

The packages are signed with my key. Download the key once and check it's the right one:

```
sudo apt install curl gpg
sudo curl -fsSL -o /etc/apt/keyrings/comus3.gpg https://raw.githubusercontent.com/comus3/apt-repo/main/comus3.gpg
gpg --show-keys /etc/apt/keyrings/comus3.gpg      # should show 4BDE3930551EC3D27840CE0A7702B773B70EA306
```

Add the repo. `signed-by` makes apt accept only packages signed with that key from it, and the key counts
for nothing else on your system:

```
echo "deb [arch=amd64 signed-by=/etc/apt/keyrings/comus3.gpg] https://raw.githubusercontent.com/comus3/apt-repo/main ./" | sudo tee /etc/apt/sources.list.d/tapebox.list
```

Install it:

```
sudo apt update
sudo apt install tapebox
tapebox-models                # downloads the speech models once (1.7 GB)
```

Updates come with `sudo apt upgrade`. To remove the repo, delete `/etc/apt/sources.list.d/tapebox.list` and
`/etc/apt/keyrings/comus3.gpg`.

### Arch

Same key. Trust it once and add the repo to pacman:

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
sudo pacman -S ggml-vulkan    # transcription on the GPU: ggml-vulkan (any card) or ggml-cuda (NVIDIA)
tapebox-models                # downloads the speech models once (1.7 GB)
```

Without a GPU package Whisper runs on the CPU. A 20 s clip with large-v3-turbo, model loading included,
on my machine: CUDA 1.6 s, Vulkan 3.1 s (same RTX 5060 Ti), CPU (Ryzen 7 7700X) 10.5 s.

Updates come with `pacman -Syu`. Rather build it yourself? `cd packaging && makepkg -si`.

### From source (Fedora, or any of the others)

```
make                  # needs gcc, pkg-config, libpipewire, libsndfile
                      # + whisper.cpp (1.9.2 or newer), libsamplerate, onnxruntime for the transcription
sudo make install PREFIX=/usr/local
tapebox-models        # only if you built the transcription
```

What to install first:

```
# Debian 13, Ubuntu 24.04 and 26.04
sudo apt install build-essential pkg-config libpipewire-0.3-dev libsndfile1-dev
# Fedora
sudo dnf install gcc make pkgconf-pkg-config pipewire-devel libsndfile-devel
```

That gets you everything except the transcription: none of them package a recent enough whisper.cpp (the
`.deb` above has it built in). Fedora Rawhide does, so there `sudo dnf install whisper-cpp-devel libsamplerate-devel`
before `make` should be enough. I haven't tried it on a real Rawhide yet, tell me in
[#7](https://github.com/comus3/tapebox/issues/7) if you do. Everywhere else, build whisper.cpp first, then run tapebox's `make` again:

```
sudo apt install git cmake libsamplerate0-dev      # Fedora: git cmake gcc-c++ libsamplerate-devel
git clone --depth 1 -b v1.9.6 https://github.com/ggml-org/whisper.cpp
cmake -S whisper.cpp -B whisper.cpp/build -DCMAKE_BUILD_TYPE=Release -DWHISPER_BUILD_TESTS=OFF -DWHISPER_BUILD_EXAMPLES=OFF
cmake --build whisper.cpp/build -j && sudo cmake --install whisper.cpp/build && sudo ldconfig
```

Telling voices apart inside one track also needs onnxruntime (`libonnxruntime-dev` on Debian 13 and
Ubuntu 26.04).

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

While you record, the top row of the list is the recording in progress ("* Recording now"). It's selected
on its own and shows the live transcript. Click another row to read an older recording, and click the top
row (or press Up past the newest) to get back.

Pressing `t` on the top row turns transcription on if it was off, and the recording gets transcribed when
you stop. Live text only starts with the next recording, since it can't join one halfway. On a recording
that already has a transcript, `t` asks first, because it replaces the text and the names you gave.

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

The default model is Whisper large-v3-turbo. On a 5060 Ti a 57 min meeting takes a few minutes; on CPU
it works, just slower.

With `transcribe on`, live text shows up 10-20 s after it's said and gets replaced by the full pass when you
stop. On CPU, live mode uses a small model so it can keep up.

If you turn on "one file per channel", it knows for sure which lines are you and which are the call. Inside
one track (say 3 people on the call) it separates voices by ear: in my tests 94-99% of the talking time went
to the right person. It does worse when people talk over each other.

Rename a voice in the UI (N in the terminal, click the speaker in the window) or with
`tapebox transcribe --name REC call-1 Jeremy --remember`. With `--remember` it recognizes that voice in later
recordings. It stores a voiceprint (a list of numbers, no audio) in `~/.local/share/tapebox/voices.json`.

`--prompt "Jeremy, Tapebox"` helps it spell names right.

## Sharing

```
tapebox share "Recording 2026-12-08 14.00.00.flac"
tapebox share REC --from 12:30 --to 18:00      # only a part
```

- `NAME.html` has the audio inside and a transcript that follows along. At about 17 MB an hour it fits
  through mail, Slack, Teams or Drive.
- `NAME.mp4` is a video with the subtitles burned in, for chats (needs ffmpeg). Discord's free limit is
  10 MB, about 20 min, so cut long calls with `--from`/`--to`.
- `NAME.srt` / `NAME.vtt` are plain subtitles.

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
- Everything comes into that one node, so mic and call can't drift apart.
- The mic only opens when you record, or when a call already has it open. Showing a meter won't turn it on.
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

## License

Copyright (C) 2026 Côme Plantin-Carrenard

GPL-3.0-or-later. See LICENSE.
