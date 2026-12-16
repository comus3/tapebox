# Notes on the Debian package

State of 16 December 2026, tapebox 1.0.2. `source-package.sh` makes the source package, `ITP.txt` and `RFS.txt`
are the mails to send. Nothing here has been sent to Debian.

## To decide

1. **A mail address.** `control` and `changelog` carry GitHub's no-reply address, which receives nothing. Debian
   needs a Maintainer who can be reached, and the address becomes public for good. `DEBEMAIL=... DEBFULLNAME=...
   source-package.sh` puts the real one in.
2. **The ITP number.** File `ITP.txt` first, then put the number in `changelog` in place of `NNNNNN` (or pass
   `ITP=number`). Until then lintian gives two warnings per binary package about it.
3. **Alone or in the team.** The Debian Deep Learning Team maintains whisper.cpp and onnxruntime. Being in the
   team makes finding a sponsor easier, and would move the packaging to salsa.debian.org and change Maintainer
   to the team. `ITP.txt` asks.
4. **When.** Debian 14 freezes on 15 March 2027 (toolchain and transitions) and 15 April 2027 (soft freeze: no
   package that is not already in testing). A new package also waits in the NEW queue for a manual review, so to be
   in Debian 14 the upload has to happen in January or so.
   https://release.debian.org/testing/freeze_policy.html
5. **Where the packaging lives.** It is in the upstream repository under `packaging/debian`. Some sponsors prefer
   a separate repository on salsa.

## The archive (checked 16 December 2026)

| Package | unstable | testing | pkg-config |
|---|---|---|---|
| libwhisper-dev | 1.9.6+dfsg-2 | 1.9.6+dfsg-2 | `whisper` |
| libggml-dev | 1.2.0-1+b1 | 1.1.1-3 | `ggml` |
| libonnxruntime-dev | 1.23.2+dfsg-6.1+b1 (1.32.0 in experimental) | 1.23.2+dfsg-6.1 | `libonnxruntime` |
| libpipewire-0.3-dev | 1.6.12-1+b1 | 1.6.12-1+b1 | `libpipewire-0.3` |
| libsamplerate0-dev | 0.2.2-4+b3 | 0.2.2-4+b3 | `samplerate` |
| libsndfile1-dev | 1.2.2-4+b1 | 1.2.2-4+b1 | `sndfile` |

The names are the ones the Makefile looks for, so it needed no second spelling. `whisper.pc` says `1.9.6-dev`,
which pkg-config counts as newer than 1.9.2.

**whisper.cpp is in testing, but marked for removal on 1 January 2027**, and ggml on 5 January. The cause is
not in them: release-critical bugs in packages they depend on through others (sqlalchemy, netavark, python-bleach,
cpp-httplib and more, see https://tracker.debian.org/pkg/whisper.cpp). These dates usually move as the bugs get
fixed. If whisper.cpp does leave testing, tapebox can be uploaded to unstable but cannot enter testing until it is back.

Bugs open against whisper.cpp: no release-critical one (#1155133, a build failure, was fixed in 1.9.6+dfsg-2).
Two important ones for security, #1143157 (CVE-2026-17512, CVE-2026-17513) and #1124796 (CVE-2025-14569, in an example program).
CVE-2026-17512 is an out-of-bounds read in the function that prepares the sound for Whisper, which tapebox calls.
onnxruntime: its build failure #1148258 is fixed in 1.23.2+dfsg-6.1.

There was no package or ITP called tapebox.

## AI

Debian voted in August 2026 (General Resolution "LLM usage in Debian", https://www.debian.org/vote/2026/vote_002).
Choice 5, "Responsible Use of Generative AI", won. What it asks of the person who uploads:

- the same standards of quality and licensing as for anything else, and responsibility for all of it;
- to understand, review and test what a tool wrote before it goes in;
- to think about where the material comes from, and not to submit what cannot be justified legally.

Saying that AI was used is encouraged and not required. `ITP.txt` and `RFS.txt` say it. A large minority
voted for a ban, so a given sponsor may still decline. Whoever signs the upload should have read the code: a
sponsor will ask about details of it.

## Decisions

- **Two binary packages.** `tapebox` (C programs) and `tapebox-gui` (Python, `Architecture: all`). The window
  needs GTK 4, PyGObject and GStreamer; somebody who records from a terminal or a key does not. `tapebox` only
  Suggests the window.
- **Architecture: linux-any.** PipeWire is Linux only, and nothing in the code is tied to a processor. Debian has
  whisper.cpp on amd64, arm64, loong64, ppc64el, riscv64 and s390x, so tapebox builds there and waits on the others
  (armhf, i386). On arm64 (emulated with qemu, Debian unstable) it builds, and the unit,
  recording and share tests pass; six checks of the terminal UI do not, see below. The others were not tried. s390x is big endian, which was never tested.
- **SCRIBE=yes VOICE=yes** in `rules`: upstream's Makefile leaves the transcriber out when a library is missing.
  In Debian that must stop the build.
- **ffmpeg is a Recommends** (the MP4 of `tapebox share`). curl too, for `tapebox-models`.
- **pipewire is a Depends**: without its daemon there is nothing to record.
- **The window's modules are in /usr/share/tapebox/gui.** Debian Python policy 5.3 wants private modules without
  compiled parts in /usr/share. `make install` does that everywhere now.
- **The build runs the tests without ASan and UBSan.** The leak check needs ptrace, which build machines may
  refuse, and the sanitizers slow down tests that measure time. Upstream's CI runs them.
- **debhelper 13**, although lintian knows a newer level: 13 is what Debian 13 has, which keeps a backport simple.
- `Rules-Requires-Root: no` and `Priority: optional` are the defaults today and lintian calls them redundant, so they are left out.
- `strict.mk` is shared with other projects of mine and stays as it is. The Makefile handles `CC` and the flags
  around it. `CC ?= gcc` would do nothing, because make always has a `CC` of its own.
- The Makefile has always printed full command lines, so `V=1` has nothing to add.

## Licences

Every file is mine, GPL-3.0-or-later, except:

| Files | Holder | Licence |
|---|---|---|
| `gui/io.github.comus3.Tapebox.metainfo.xml` | me | CC0-1.0 (AppStream wants a permissive licence for it) |
| `tests/data/voice-*.opus` | LibriVox readers | public domain (Public Domain Mark), sources in `tests/data/README.md` |

- The icons are drawn by `gui/tools/make_icon.py`. `tests/data/demo.opus` is made by `tests/demo_audio.py`.
- `share/player.*` is written for tapebox, uses no library and loads nothing from a network.
- No library is bundled. `src/` has its own WAV/ring/JSON/clustering code, none of it copied from a project I know of.
- Written with much help from an AI tool: the C code, the window, the share page, the tests and this packaging.
  A search for credits, copied headers and links to other projects found none. That cannot prove that no passage
  resembles somebody's code.

## Checks

On Debian unstable, 16 December 2026.

1. **sbuild** in a clean chroot: builds. Building twice in a row in the same tree works too.
2. **lintian -EvIL +pedantic**: no error and no warning once the ITP number is filled in. What is left:

   ```
   P: tapebox source: package-uses-old-debhelper-compat-version 13
   X: tapebox source: debian-watch-does-not-check-openpgp-signature [debian/watch]
   X: tapebox source: very-long-line-length-in-source-file 542 > 512 [tests/share.sh:131]
   X: tapebox source: very-long-line-length-in-source-file 938 > 512 [LICENSE:175]
   ```

   The first is explained above, the second below. The long lines are a test's and the text of the GPL's.
3. **blhc --all** on the sbuild log: prints nothing, exit 0.
4. **autopkgtest**: `e2e` PASS, `window` PASS, `transcribe` SKIP. The last one needs the models, which a test may
   not download; it runs with `TAPEBOX_MODELS` pointing to them. The upstream transcription tests passed on
   unstable with the models there.
5. **piuparts**: PASS (install, purge). There is no earlier version in Debian, so its upgrade test says nothing yet.

reprotest finds no difference between two builds (user, host name, file order and time were not varied).
`tests/uifix.py` failed at random here at first: it stopped reading the terminal while it waited, which stopped
the program. It passed twelve runs in a row under load after the fix.

The test that opens the window in a real compositor (`gui/tests/test_window.py`) needs labwc and is skipped in the
build and in autopkgtest.

## What a sponsor may object to

- **The models.** A program in main that needs a 1.7 GB download for one of its main features. The recorder
  works without it, the download is a separate command, and whisper.cpp is in main in the same situation. Somebody
  may still ask for contrib. The models' licences: Whisper and Silero VAD MIT, WeSpeaker CC-BY-4.0. None
  comes with its training data.
- **AI-written code**, see above.
- **A young project**: first version on 7 December 2026, one author.
- **Tests that measure time.** The end-to-end and terminal tests wait for things with limits of a few seconds. They
  passed here on amd64. Under arm64 emulation six of the terminal UI's fail (recording within 3 s, back 5 s after
  a crash, little CPU used), probably because emulation is slow; no real arm64 machine was tried. If they fail on a
  build machine, the terminal UI's test belongs in autopkgtest only.
- **The tarball is 12 MB**, mostly the GIFs of the README.
- **The engine's memory limit** for a transcription uses `systemd-run --user`. Without systemd there is no limit,
  and everything else works.
- **No signed tags**, so `debian/watch` checks no signature. Signing the release tags would fix it.
