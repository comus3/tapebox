#!/bin/bash
# Live transcription end to end: the real engine, the real follower (tapebox-scribe --follow) and Whisper's
# smallest model, on a PipeWire of its own. A fake microphone (tests/tonegen.c --play) says a short real
# reading (tests/data, put into a file with tests/splice) while a recording runs; the live transcript must
# show it before the recording stops, and the final transcript must have it after.
# Nothing here can reach the sound system of whoever runs it (same safety as tests/e2e.sh). Without the
# models (TAPEBOX_MODELS, else ~/.local/share/tapebox/models) it says so and passes. LIVEPW_KEEP=1 keeps
# the scratch directory.
#   TAPEBOX_BIN=build/san/tapebox TAPEBOX_TEST_BIN=build/san tests/livepw.sh     (make check does this)
set -u
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
data=$here/data
bin=${TAPEBOX_BIN:?} tb=${TAPEBOX_TEST_BIN:?}
for c in pipewire pw-link python3; do command -v $c >/dev/null || { echo "livepw: SKIP ($c is not installed)"; exit 0; }; done
models=${TAPEBOX_MODELS:-${XDG_DATA_HOME:-$HOME/.local/share}/tapebox/models}
for m in ggml-tiny.bin ggml-silero-v6.2.0.bin; do
    if [ ! -f "$models/$m" ]; then
        echo "livepw: $models/$m is not there: live transcription is not tested (scripts/tapebox-models fetches the models)"
        exit 0
    fi
done

T=$(mktemp -d)
pids=()
# Only PIDs that are still this shell's own children get a signal: one that was waited for is gone, and
# its number may belong to somebody else by now. TERM first, KILL for what is still there after 2 s.
own_children() {
    local p q
    for p in "${pids[@]:-}"; do
        [ -n "$p" ] || continue
        for q in $(jobs -p); do [ "$q" = "$p" ] && echo "$p"; done
    done
}
# the transcriber at work, as its status file says
scribe_pid() { sed -n 's/^{"pid":\([0-9]*\),.*/\1/p' "$T/tb/scribe.json" 2>/dev/null | head -1; }
cleanup() {
    local p f n=0
    for p in $(own_children); do kill "$p" 2>/dev/null; done
    # the engine is nobody's child (it detaches): signalled only while it is still a tapebox
    if [ -n "${engine_pid:-}" ] && [ "$(cat "/proc/$engine_pid/comm" 2>/dev/null)" = tapebox ]; then
        kill "$engine_pid" 2>/dev/null
    fi
    # the follower the engine started detaches too: by the PID it put in the status file (seen during the test,
    # or there now), signalled only while it is a tapebox-scribe at work on this test's recordings
    local f_pid
    for f_pid in "${follower_pid:-}" "$(scribe_pid)"; do
        [ -n "$f_pid" ] || continue
        if [ "$(cat "/proc/$f_pid/comm" 2>/dev/null)" = tapebox-scribe ] && tr '\0' ' ' <"/proc/$f_pid/cmdline" 2>/dev/null | grep -qF -- "$T/rec/"; then
            kill "$f_pid" 2>/dev/null
        fi
    done
    while [ -n "$(own_children)" ] && [ $n -lt 20 ]; do sleep 0.1; n=$((n + 1)); done
    for p in $(own_children); do kill -KILL "$p" 2>/dev/null; done
    wait 2>/dev/null
    [ "${LIVEPW_KEEP:-0}" = 1 ] && echo "livepw: kept $T" || rm -rf "$T"
}
trap cleanup EXIT
mkdir -m 700 "$T/run"
mkdir -p "$T/home" "$T/rec"
for v in PIPEWIRE_REMOTE PIPEWIRE_CONFIG_DIR PIPEWIRE_CONFIG_NAME DBUS_SESSION_BUS_ADDRESS WAYLAND_DISPLAY DISPLAY XDG_CONFIG_HOME XDG_CACHE_HOME; do unset $v; done
export XDG_RUNTIME_DIR=$T/run PIPEWIRE_RUNTIME_DIR=$T/run HOME=$T/home
export TAPEBOX_RUN_DIR=$T/tb TAPEBOX_SETTINGS=$T/settings.conf TAPEBOX_DIR=$T/rec TAPEBOX_LINGER_MS=700
# the real models, whisper's smallest on the processor (the speaker model is not needed)
export TAPEBOX_MODELS=$models TAPEBOX_VOICES=$T/voices.json TAPEBOX_SCRIBE_MEMORY=0 TAPEBOX_SCRIBE_MODEL=tiny TAPEBOX_SCRIBE_DEVICE=cpu
export ASAN_OPTIONS=detect_leaks=0:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1
[ "$XDG_RUNTIME_DIR" != "/run/user/$(id -u)" ] || { echo "livepw: ABORT: the runtime directory is the user's own" >&2; exit 1; }


fails=0
check() { if eval "$2"; then echo "ok: $1"; else echo "FAIL: $1" >&2; fails=$((fails + 1)); fi; }
wait_until() { local i; for i in $(seq $(($1 * 20))); do eval "$2" && return 0; sleep 0.05; done; return 1; }
t() { "$bin" "$@"; }
live=$HOME/.cache/tapebox/live
J="$live/Live talk.transcript.live.json"
FT="$T/rec/Live talk.transcript.json"

"$tb/splice" "$T/speech.wav" "0:$data/voice-a1.opus" || { echo "livepw: ABORT: splice failed" >&2; exit 1; }
pipewire -c "$here/pipewire-test.conf" >"$T/pipewire.log" 2>&1 &
pids+=($!)
wait_until 5 '[ -S "$T/run/pipewire-0" ]' || { echo "livepw: ABORT: the private PipeWire did not start" >&2; cat "$T/pipewire.log" >&2; exit 1; }
# the fake microphone says the reading once, from the moment it runs: the recording starts right after
"$tb/tonegen" --name test_mic --class Audio/Source --prop "node.description=Test Mic" --play "MONO:$T/speech.wav" >"$T/tone.log" 2>&1 &
pids+=($!)
wait_until 5 "grep -q ready '$T/tone.log'" || { echo "livepw: ABORT: the microphone did not come up" >&2; cat "$T/tone.log" >&2; exit 1; }
speech_at=$SECONDS

t set mic.source test_mic >/dev/null || { echo "livepw: ABORT: the engine did not start" >&2; exit 1; }
engine_pid=$(t status --json | sed -n 's/.*"pid":\([0-9]*\).*/\1/p' | head -1)
t set transcribe on >/dev/null
t set transcribe.language en >/dev/null
t start "Live talk" >/dev/null || { echo "livepw: ABORT: could not start a recording" >&2; exit 1; }
t0=$SECONDS

check live_json_while_recording 'wait_until 60 "grep -qi kingdom \"\$J\" 2>/dev/null && grep -q \"\\\"Me\\\"\" \"\$J\"" && t status --json | grep -q "\"state\":\"recording\""'
echo "livepw: live text after $((SECONDS - t0)) s"
follower_pid=$(scribe_pid)
check status_says_behind 't status | grep -Eq "^writing down live: [0-9]+ s behind$"'

# the reading lasts about 25 s: the recording stops once it is over
while [ $((SECONDS - speech_at)) -lt 28 ]; do sleep 0.5; done
t stop >/dev/null
t1=$SECONDS
check final_transcript 'wait_until 120 "[ -s \"\$FT\" ] && ! grep -q \"\\\"live\\\"\" \"\$FT\" && grep -qi kingdom \"\$FT\""'
echo "livepw: final transcript $((SECONDS - t1)) s after stop"
check live_files_gone 'wait_until 10 "! ls \"\$live\" 2>/dev/null | grep -q \"^Live talk\\.\""'

# Speech with no pause long enough to end a chunk (a talk, a video): the three readings one after the other,
# their pauses squeezed to 0.15 s. The first live line must come within 25 s of the start (the live pass
# cuts such speech after 12 s, between two words), not after the 30 s the recogniser could take at once.
if command -v ffmpeg >/dev/null; then
    ffmpeg -loglevel error -y -i "$data/voice-a1.opus" -i "$data/voice-a2.opus" -i "$data/voice-b.opus" -filter_complex \
        "[0][1][2]concat=n=3:v=0:a=1,silenceremove=stop_periods=-1:stop_duration=0.2:stop_threshold=-35dB:stop_silence=0.15" \
        -ar 48000 -ac 1 "$T/talk48.wav" && "$tb/splice" "$T/talk.wav" "0:$T/talk48.wav" ||
        { echo "livepw: ABORT: the continuous speech could not be made" >&2; exit 1; }
    "$tb/tonegen" --name test_talk --class Audio/Source --prop "node.description=Test Talk" --play "MONO:$T/talk.wav" >"$T/talk.log" 2>&1 &
    pids+=($!)
    wait_until 5 "grep -q ready '$T/talk.log'" || { echo "livepw: ABORT: the second microphone did not come up" >&2; exit 1; }
    t set mic.source test_talk >/dev/null
    CJ="$live/Talk.transcript.live.json"
    t start "Talk" >/dev/null || { echo "livepw: ABORT: could not start the second recording" >&2; exit 1; }
    c0=$(date +%s%N)
    check continuous_speech_first_line_within_25s 'wait_until 25 "grep -q \"\\\"text\\\"\" \"\$CJ\" 2>/dev/null"'
    c1=$(date +%s%N)
    echo "livepw: continuous speech: first live text after $(( (c1 - c0) / 1000000 )) ms"
    t stop >/dev/null
    check continuous_final_transcript 'wait_until 120 "[ -s \"\$T/rec/Talk.transcript.json\" ] && ! grep -q \"\\\"live\\\"\" \"\$T/rec/Talk.transcript.json\""'
else
    echo "livepw: ffmpeg is not installed: the first words of continuous speech are not timed"
fi
t quit >/dev/null 2>&1
check no_sanitizer_report '! grep -rlE "ERROR: (Address|Leak|Undefined)Sanitizer|runtime error:" "$T/tb" "$T"/*.log 2>/dev/null | grep -q .'

[ $fails = 0 ] && echo "livepw: all ok" || { echo "livepw: $fails FAILED" >&2; exit 1; }
