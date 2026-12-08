#!/bin/bash
# docs/gui.gif: the GTK window (tapebox gui, the glass theme) in the isolated session of common.sh: a call
# recorded (the levels, the mix lanes, the cassette turning), the window narrowed from three columns to two
# while it records, Stop, the new recording in the list, and the window widened back to three columns.
source "$(dirname "$0")/common.sh"

earlier "Release sync"
start_pipewire
speech "$T/mic.wav" "$data/voice-a1.opus"
speech "$T/call.wav" "$data/voice-b.opus"
start_display 1600 1000 free
call "$T/mic.wav" "$T/call.wav"
engine_up

tb gui >"$T/gui.log" 2>&1 &
pids+=($!)
sleep 3           # the window up and drawn
wm place
sleep 1.5
resize() { local i; for ((i = 0; i < 12; i++)); do wm "$1"; sleep 0.06; done; }

rec_start gui
sleep 1.0
tb start "Weekly sync" >/dev/null   # (the window's Record button does the same: one engine)
sleep 2.8
resize shrink     # three columns -> two, while it records
sleep 2.0
tb stop >/dev/null
sleep 1.8
resize grow       # back to three
sleep 1.2
rec_stop

gif "$T/raw/gui.mkv" "$pkg/docs/gui.gif" "trim=start=0.3,setpts=PTS-STARTPTS,fps=15,scale=1280:-1:flags=lanczos" 128 5
