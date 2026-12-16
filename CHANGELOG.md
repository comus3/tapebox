# Changelog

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
