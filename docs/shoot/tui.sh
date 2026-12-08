#!/bin/bash
# docs/tui.gif: the terminal UI (tapebox ui) in kitty, in the isolated session of common.sh. A recording made
# earlier is in the list; the next one gets a name, records a call (a reading on the microphone, another
# voice in the call app), Tab walks the mixer strips, Stop, and the new recording joins the list.
source "$(dirname "$0")/common.sh"

earlier "Release sync"
start_pipewire
speech "$T/mic.wav" "$data/voice-a1.opus"
speech "$T/call.wav" "$data/voice-b.opus"
start_display 1600 1040
call "$T/mic.wav" "$T/call.wav"
engine_up

kitty --config NONE -o font_family="Maple Mono NF" -o font_size=11 -o confirm_os_window_close=0 \
    -o allow_remote_control=yes -o enable_audio_bell=no -o background=#0e0a1a -o window_padding_width=0 \
    -o cursor_blink_interval=0 --listen-on "unix:$T/kitty.sock" "$TB/tapebox" ui >"$T/kitty.log" 2>&1 &
pids+=($!)
key() { kitty @ --to "unix:$T/kitty.sock" send-text "$1" >/dev/null; }
type_slowly() { local i; for ((i = 0; i < ${#1}; i++)); do key "${1:i:1}"; sleep 0.07; done; }
sleep 3

rec_start tui
sleep 1.8         # idle: the logo turns
key n
sleep 0.4
type_slowly "Weekly sync"
sleep 0.3
key $'\r'
sleep 0.5
key r             # record
sleep 3
key $'\t'         # the mixer strips, one by one
sleep 0.7
key $'\t'
sleep 0.7
key $'\t'
sleep 0.9
key r             # stop: the file joins the list
sleep 2.5
rec_stop

# from 1 s in (kitty's first frames settled) to the end
gif "$T/raw/tui.mkv" "$pkg/docs/tui.gif" "trim=start=1.0,setpts=PTS-STARTPTS,fps=15,scale=1280:-1:flags=lanczos" 128 5
