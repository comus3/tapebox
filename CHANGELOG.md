# Changelog

## 1.0.3 (2026-12-30)

For people building on Fedora. Nothing changes in the Arch and Debian/Ubuntu packages.

- `make` finds whisper.cpp when its package has no `whisper.pc`, as on Fedora, so the transcription gets built there
  too (with 1.9.2 or newer: Rawhide has it, Fedora 45 doesn't) (#7).

## 1.0.2 (2026-12-16)

A packaging release, to get tapebox ready for Debian. Recording, transcribing and sharing work as before.

- Manual pages for every command: `man tapebox` and the others it lists.
- AppStream data, so software centres can show the window, and icons at 64 and 128 px.
- `packaging/debian`: packaging for Debian itself, on Debian's own whisper.cpp and onnxruntime. CI builds it and
  runs lintian and the package's tests. The `.deb` in my apt repo is still the one to use today.
- The build uses the compiler and the flags it is given (`CC`, `CPPFLAGS`, `CFLAGS`, `LDFLAGS`), sets
  hardening flags only where the processor has them, and leaves `-fanalyzer` to `make WERROR=1`.
  `make check SANITIZE=` runs the tests without ASan and UBSan.
- `make install` puts the window's files in `share/tapebox` instead of `lib/tapebox`. `LICENSEDIR=` leaves the
  licence file out.
- Fixed: without `XDG_RUNTIME_DIR`, the engine used `/tmp/tapebox-UID` even if another user had made that
  directory first. It now has to be a real directory of yours that nobody else can enter.
- Fixed: `make check` failed on Debian unstable over memory PipeWire keeps when it unloads its modules (#2).

## 1.0.1 (2026-12-16)

- Builds on Debian 13 and Ubuntu 24.04 (#1). Compiler warnings no longer stop a normal `make`, only
  `make WERROR=1` (what CI runs). The warnings themselves are fixed too, and so is an include order that
  broke the build on older PipeWire.
- The transcription needs whisper.cpp 1.9.2 or newer. With an older one (Ubuntu 26.04 has 1.8.3) `make`
  now builds the recorder without it and says so, and `make check` passes in that case.
- CI also builds and tests on Debian, Ubuntu and Fedora.

## 1.0.0 (2026-12-09)

Tested on a one-hour real meeting from start to finish; nothing in the format or the commands changes
from 0.4.1.

- Transcription runs on any card through Vulkan (tested on NVIDIA with CUDA hidden, not yet on AMD or Intel). On Arch install `ggml-vulkan`
  (or `ggml-cuda` for NVIDIA, `ggml-hip` for ROCm); without one, whisper runs on the CPU.
- The package passes a clean chroot build (`extra-x86_64-build`) and namcap.
- The README starts with the share page.

## 0.4.1 (2026-12-09)

- While you record, the list has a "Recording now" row at the top. `t` there turns transcription on for
  that recording; before, it re-transcribed whichever old recording was selected.
- `t` on a recording that already has a transcript asks before replacing it.
- The full pass sometimes dropped quiet, noisy bits of speech. Those stretches now get a second listen.

## 0.1.0 to 0.4.0 (2026-12-07 to 2026-12-08)

The first versions, written in two days: the recorder on PipeWire (mic, call, other sounds, mixer,
limiter, one file per channel), local transcription with speakers, live transcription, `tapebox share`,
the waybar module, then the GTK 4 window in the package.
