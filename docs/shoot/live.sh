#!/bin/bash
# docs/live.gif: live transcription in the GTK window, in the isolated session of common.sh. An interview in
# turns (a reading on the microphone, another voice in the call app), channel files on, "transcribe" on
# with Whisper's tiny model on the processor: the "live" lines come in while it records, then Stop and the
# full pass replaces them. The waits are played 2.5 times faster, the final transcript at its own pace.
# Needs the Whisper models (scripts/tapebox-models): only read, through a link in the scratch data dir.
source "$(dirname "$0")/common.sh"

for m in ggml-tiny.bin ggml-silero-v6.2.0.bin; do
    [ -f "$models_src/$m" ] || die "$models_src/$m is not there (scripts/tapebox-models fetches the models)"
done
mkdir -p "$XDG_DATA_HOME/tapebox"
ln -s "$models_src" "$XDG_DATA_HOME/tapebox/models"
export TAPEBOX_MODELS=$XDG_DATA_HOME/tapebox/models TAPEBOX_SCRIBE_MODEL=tiny TAPEBOX_SCRIBE_DEVICE=cpu

start_pipewire
track "$T/mic.wav" --floor "1@$data/voice-a1.opus@0@9.3" "18.5@$data/voice-a2.opus@0@6.5"
track "$T/call.wav" "10.5@$data/voice-b.opus@0@7.5"
start_display 1280 1024
call "$T/mic.wav" "$T/call.wav"
engine_up
tb set transcribe on >/dev/null
tb set transcribe.language en >/dev/null
tb set stems on >/dev/null   # the microphone and the call apart: "Me" and "Call" in the final transcript

tb gui >"$T/gui.log" 2>&1 &
pids+=($!)
sleep 3
now() { date +%s.%N; }
rec_start live
t0=$(now)
sleep 0.5
tb start "Interview" >/dev/null
sleep 26.5
tb stop >/dev/null
final="$HOME/Recordings/Interview.transcript.json"
wait_until 60 '[ -s "$final" ] && ! grep -q "\"live\"" "$final"' || die "no final transcript"
t1=$(now)
sleep 2.5
rec_stop

# 0 .. t1 (the final transcript in) 2.5 times faster, then 2.4 s of it as it is
cut=$(awk -v a="$t0" -v b="$t1" 'BEGIN { printf "%.2f", b - a + 0.4 }')
gif "$T/raw/live.mkv" "$pkg/docs/live.gif" \
    "split[x][y];[x]trim=start=0:end=$cut,setpts=(PTS-STARTPTS)/2.5[f];[y]trim=start=$cut:duration=2.4,setpts=PTS-STARTPTS[s];[f][s]concat=n=2:v=1:a=0,fps=15" 128 5
