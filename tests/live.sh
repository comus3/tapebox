#!/bin/bash
# The transcriber that follows a recording while it is made (tapebox-scribe --follow), on real speech:
# the engine's live tap (16 kHz mono s16le, tests/splice writes it) is fed to it a second at a time,
# four times faster than it was spoken. Whisper's smallest model on the processor, as tests/scribe.sh.
# Without the models (TAPEBOX_MODELS, else ~/.local/share/tapebox/models; scripts/tapebox-models
# fetches them) it says so and passes. The speaker model is not needed here.
set -u
bin=${TAPEBOX_BIN:?} tbin=${TAPEBOX_TEST_BIN:?}
data=$(cd "$(dirname "$0")/data" && pwd)
models=${TAPEBOX_MODELS:-${XDG_DATA_HOME:-$HOME/.local/share}/tapebox/models}
for m in ggml-tiny.bin ggml-silero-v6.2.0.bin; do
    if [ ! -f "$models/$m" ]; then
        echo "live.sh: $models/$m is not there: the live transcriber is not tested (scripts/tapebox-models fetches the models)"
        exit 0
    fi
done
work=$(mktemp -d /tmp/tapebox-live-test.XXXXXX)
started=() # every process this test started: the only ones it ever signals
cleanup() {
    for p in "${started[@]}"; do kill "$p" 2>/dev/null; done
    wait 2>/dev/null
    [ -n "${KEEP:-}" ] || rm -rf "$work"
}
trap cleanup EXIT
mkdir -p "$work/home" "$work/xdg"
chmod 700 "$work/xdg"
export TAPEBOX_MODELS=$models HOME=$work/home XDG_RUNTIME_DIR=$work/xdg PIPEWIRE_RUNTIME_DIR=$work/xdg XDG_CACHE_HOME=$work/cache TAPEBOX_RUN_DIR=$work/run
export TAPEBOX_VOICES=$work/voices.json TAPEBOX_SCRIBE_MEMORY=0 TAPEBOX_SCRIBE_MODEL=tiny TAPEBOX_SCRIBE_DEVICE=cpu
unset XDG_DATA_HOME
# the sanitizers' runtime and the libraries' threads: leaks of the libraries are theirs
export ASAN_OPTIONS=detect_leaks=0
live=$XDG_CACHE_HOME/tapebox/live
mkdir -p -m 700 "$XDG_CACHE_HOME/tapebox" "$live" "$TAPEBOX_RUN_DIR"
pass=0 failed=0
check() { # check NAME COMMAND...
    if "${@:2}"; then pass=$((pass + 1)); else failed=$((failed + 1)); echo "live.sh: FAILED: $1"; fi
}
has() { grep -q -i -- "$2" "$1" 2>/dev/null; }
alive() { kill -0 "$1" 2>/dev/null; }
# wait_for SECONDS COMMAND...: true as soon as the command is
wait_for() {
    local end=$((SECONDS + $1))
    while [ $SECONDS -lt "$end" ]; do
        "${@:2}" && return 0
        sleep 0.2
    done
    "${@:2}"
}
# feed SRC DST SECS_PER_STEP: appends SRC to DST one second (32000 bytes) at a time, as the engine does
feed() {
    local size i=0
    size=$(stat -c %s "$1")
    while [ $((i * 32000)) -lt "$size" ]; do
        dd if="$1" bs=32000 skip=$i count=1 status=none >>"$2"
        i=$((i + 1))
        sleep "$3"
    done
}
# done_ok BASE SECONDS: the engine's word that the recording ended well, written the way it writes it
done_ok() {
    printf 'ok %s\n' "$2" >"$live/$1.done.part" && mv "$live/$1.done.part" "$live/$1.done"
}
py() { python3 -I - "$@"; }

# A fake engine: a process named tapebox that stays, for --engine-pid.
cp "$(command -v sleep)" "$work/tapebox"
"$work/tapebox" 600 &
fake=$!
started+=("$fake")

# the sources: one reader on the microphone, silence of the same length from the others
"$tbin/splice" "$work/memo.wav" "0:$data/voice-a1.opus"
"$tbin/splice" "$work/memo.mic.raw" "0:$data/voice-a1.opus"
"$tbin/splice" "$work/memo.them.raw" "0:$data/voice-a1.opus:0"
follow() { # follow NAME [ENGINE_PID]: the follower of $work/NAME.wav, its errors in $work/NAME.err
    nice "$bin" transcribe --follow "$work/$1.wav" --engine-pid "${2:-$fake}" --language en >/dev/null 2>"$work/$1.err" &
    follower=$!
    started+=("$follower")
}
# status FIELD VALUE: scribe.json says so
status() {
    py "$TAPEBOX_RUN_DIR/scribe.json" "$1" "$2" <<'PY'
import json, sys
try: s = json.load(open(sys.argv[1]))
except Exception: sys.exit(1)
sys.exit(0 if str(s.get(sys.argv[2])) == sys.argv[3] else 1)
PY
}
# following NAME: the follower of NAME has its model loaded and looks at the files
following() {
    wait_for 60 bash -c "grep -q '$1.wav' '$TAPEBOX_RUN_DIR/scribe.json' && grep -q '\"state\":\"live\"' '$TAPEBOX_RUN_DIR/scribe.json'"
}
# exits PID CODE: the follower ended (within 120 s: a full pass may come first) with that code
exits() {
    wait_for 120 bash -c "! kill -0 $1 2>/dev/null" || return 1
    local rc=0
    wait "$1" || rc=$?
    [ "$rc" = "$2" ] || { echo "live.sh: $1 ended with $rc, not $2" >&2; return 1; }
}
none_left() { ! compgen -G "$live/$1.*" >/dev/null; }
# no_speaker JSON PREFIX: no speaker's id starts with it
no_speaker() { ! grep -q "\"id\":\"$2" "$1"; }

# 1. a memo, written down while it is recorded; at its end the full pass replaces it
: >"$live/memo.mic.raw"
: >"$live/memo.them.raw"
follow memo
memo=$follower
feed "$work/memo.mic.raw" "$live/memo.mic.raw" 0.25 &
feeder=$!
started+=("$feeder")
feed "$work/memo.them.raw" "$live/memo.them.raw" 0.25 &
started+=("$!")
mjson=$live/memo.transcript.live.json
wait_for 60 test -s "$mjson"
check "live_json_before_end" alive "$feeder"
wait_for 60 has "$mjson" kingdom
check "live_json_says_live" has "$mjson" '"live":true'
check "live_json_kingdom" has "$mjson" kingdom
py "$mjson" <<'PY' && pass=$((pass + 1)) || { failed=$((failed + 1)); echo "live.sh: FAILED: live_json_me"; }
import json, sys
t = json.load(open(sys.argv[1]))
ok = any(s["id"] == "mic-1" and s["name"] == "Me" for s in t["speakers"])
if not ok: print(json.dumps(t)[:2000], file=sys.stderr)
sys.exit(0 if ok else 1)
PY
py "$TAPEBOX_RUN_DIR/scribe.json" <<'PY' && pass=$((pass + 1)) || { failed=$((failed + 1)); echo "live.sh: FAILED: live_status"; }
import json, sys
s = json.load(open(sys.argv[1]))
ok = s["state"] == "live" and s["recording"].endswith("memo.wav") and s["seconds_recorded"] >= s["seconds_done"] >= 0
if not ok: print(s, file=sys.stderr)
sys.exit(0 if ok else 1)
PY
check "live_silence_writes_nothing" no_speaker "$mjson" them
wait "$feeder"
done_ok memo 20.00
wait_for 120 test -s "$work/memo.transcript.json"
check "live_final_replaces_live" test -s "$work/memo.transcript.json"
check "live_final_replaces_live: not live" bash -c "! grep -q '\"live\"' '$work/memo.transcript.json'"
check "live_final_replaces_live: kingdom" has "$work/memo.transcript.json" kingdom
check "live_final_replaces_live: ends well" exits "$memo" 0
check "live_final_replaces_live: status done" status state done
check "live_final_replaces_live: live files gone" none_left memo

# 1b. before the first chunk is through, the status already says how much is recorded (once a second): "N s
# behind" in `tapebox status` and the window's badge are true from the start, not "0 s" until the first words
: >"$live/early.mic.raw"
: >"$live/early.them.raw"
follow early
early=$follower
following early
feed "$work/memo.mic.raw" "$live/early.mic.raw" 0.5 &
feeder=$!
started+=("$feeder")
feed "$work/memo.them.raw" "$live/early.them.raw" 0.5 &
started+=("$!")
py "$TAPEBOX_RUN_DIR/scribe.json" "$live/early.transcript.live.json" <<'PY' && pass=$((pass + 1)) || { failed=$((failed + 1)); echo "live.sh: FAILED: live_status_recorded_before_first_chunk"; }
import json, os, sys, time
seen, end = [], time.time() + 30
while time.time() < end and not os.path.exists(sys.argv[2]):
    try: s = json.load(open(sys.argv[1]))
    except Exception: s = {}
    if s.get("state") == "live" and s.get("recording", "").endswith("early.wav"): seen.append(s.get("seconds_recorded", 0))
    time.sleep(0.1)
ok = bool(seen) and max(seen) >= 3.0 and seen == sorted(seen)
if not ok: print("seconds_recorded before the first chunk:", seen[-40:], file=sys.stderr)
sys.exit(0 if ok else 1)
PY
wait "$feeder"
printf 'skip\n' >"$live/early.done"
check "early: ends on skip" exits "$early" 0

# 2. a follower far behind skips ahead and says so, on the channel where something was said: the
# microphone spoke in what is skipped, the others were silent (no speaker of theirs is made up)
"$tbin/splice" "$live/lag.mic.raw" "0:$data/voice-a1.opus" "20:$data/voice-a1.opus" "40:$data/voice-a1.opus" \
    "60:$data/voice-a1.opus" "80:$data/voice-a1.opus" "100:$data/voice-a1.opus" "120:$data/voice-a1.opus" \
    "135:$data/voice-a1.opus:0"
"$tbin/splice" "$live/lag.them.raw" "135:$data/voice-a1.opus:0"
follow lag
lag=$follower
ljson=$live/lag.transcript.live.json
wait_for 60 test -s "$ljson"
feed "$work/memo.mic.raw" "$live/lag.mic.raw" 0.25 &
feeder=$!
started+=("$feeder")
feed "$work/memo.them.raw" "$live/lag.them.raw" 0.25 &
started+=("$!")
wait_for 60 has "$ljson" kingdom
py "$ljson" <<'PY' && pass=$((pass + 1)) || { failed=$((failed + 1)); echo "live.sh: FAILED: live_lag_skip"; }
import json, sys
t = json.load(open(sys.argv[1]))
mic = {s["id"] for s in t["speakers"] if s["source"] == "mic"}
gap = [l for l in t["lines"] if l["text"] == "[… not written down live …]" and l["speaker"] in mic]
said = [l for l in t["lines"] if "kingdom" in l["text"].lower()]
ok = gap and gap[0]["start"] == 0 and gap[0]["end"] >= 150 and said and said[0]["start"] >= 150
if not ok: print(json.dumps(t)[:3000], file=sys.stderr)
sys.exit(0 if ok else 1)
PY
check "live_lag_skip: no phantom speaker" no_speaker "$ljson" them
wait "$feeder"
# 3. "skip": no transcript, no file left
printf 'skip\n' >"$live/lag.done"
check "live_skip_cleans" exits "$lag" 0
check "live_skip_cleans: no transcript" test ! -e "$work/lag.transcript.json"
check "live_skip_cleans: no file left" none_left lag

# 4. one transcriber at a time: a follower waits for the one at work
"$tbin/splice" "$live/lock.mic.raw" "0:$data/voice-a1.opus"
"$tbin/splice" "$live/lock.them.raw" "0:$data/voice-a1.opus:0"
flock "$TAPEBOX_RUN_DIR/scribe.lock" sleep 6 &
holder=$!
started+=("$holder")
sleep 0.5
follow lock
lock=$follower
named=0
for _ in $(seq 25); do
    grep -q 'lock.wav' "$TAPEBOX_RUN_DIR/scribe.json" 2>/dev/null && named=1
    sleep 0.2
done
check "live_waits_for_the_lock" test "$named" = 0 -a ! -e "$live/lock.transcript.live.json"
wait "$holder"
check "live_waits_for_the_lock: then goes" wait_for 60 test -s "$live/lock.transcript.live.json"
printf 'skip\n' >"$live/lock.done"
check "lock: ends on skip" exits "$lock" 0

# 5. tap files that appear late, a few words, then a pause longer than the stall time while the
# engine lives: the words are written down soon, nothing ends; the full pass comes with .done
cp "$work/memo.wav" "$work/pause.wav"
head -c 192000 "$work/memo.mic.raw" >"$work/pause.mic.raw" # the first 6 s
head -c 192000 "$work/memo.them.raw" >"$work/pause.them.raw"
TAPEBOX_LIVE_STALL=2 follow pause
pause=$follower
following pause
sleep 1
feed "$work/pause.mic.raw" "$live/pause.mic.raw" 0.25 &
feeder=$!
started+=("$feeder")
feed "$work/pause.them.raw" "$live/pause.them.raw" 0.25 &
started+=("$!")
wait "$feeder"
pjson=$live/pause.transcript.live.json
check "live_late_tap_held_speech" wait_for 20 grep -q '"speaker":"mic-1"' "$pjson"
sleep 5
check "live_pause_not_a_crash" alive "$pause"
check "live_pause_not_a_crash: no full pass" test ! -e "$work/pause.transcript.json" -a -e "$live/pause.mic.raw"
check "live_pause_not_a_crash: still live" status state live
done_ok pause 6.00
check "live_pause_not_a_crash: then done" wait_for 120 test -s "$work/pause.transcript.json"
check "pause: ends well" exits "$pause" 0

# 6. the engine is gone with no word (a crash): once nothing grows, the full pass over what it wrote
"$work/tapebox" 600 &
dead=$!
kill -KILL "$dead" # KILL: a TERM sent this early was seen to be lost
wait "$dead" 2>/dev/null
cp "$work/memo.wav" "$work/crash.wav"
: >"$live/crash.mic.raw"
: >"$live/crash.them.raw"
feed "$work/memo.mic.raw" "$live/crash.mic.raw" 0.25 &
feeder=$!
started+=("$feeder")
feed "$work/memo.them.raw" "$live/crash.them.raw" 0.25 &
started+=("$!")
TAPEBOX_LIVE_STALL=2 follow crash "$dead"
crash=$follower
wait "$feeder"
check "live_engine_crash_full_pass" wait_for 120 test -s "$work/crash.transcript.json"
check "live_engine_crash_full_pass: ends well" exits "$crash" 0
check "live_engine_crash_full_pass: live files gone" none_left crash

# 7. the same, but what it wrote cannot be read: failed, the tap is kept
: >"$work/broken.wav"
cp "$work/memo.mic.raw" "$live/broken.mic.raw"
cp "$work/memo.them.raw" "$live/broken.them.raw"
TAPEBOX_LIVE_STALL=2 follow broken "$dead"
check "live_crash_unreadable_keeps_raw" exits "$follower" 1
check "live_crash_unreadable_keeps_raw: failed" status state failed
check "live_crash_unreadable_keeps_raw: tap kept" test -s "$live/broken.mic.raw"
rm -f "$live"/broken.*

# 7b. the live pass fails at its end (a fault the tests' build lets in): the full pass is still made
cp "$work/memo.wav" "$work/ifail.wav"
cp "$work/memo.mic.raw" "$live/ifail.mic.raw"
cp "$work/memo.them.raw" "$live/ifail.them.raw"
TAPEBOX_TEST_LIVE_FAIL=1 follow ifail
ifail=$follower
following ifail
done_ok ifail 20.00
check "live_fail_at_end_full_pass" wait_for 120 test -s "$work/ifail.transcript.json"
check "live_fail_at_end_full_pass: ends well" exits "$ifail" 0
check "live_fail_at_end_full_pass: said" has "$work/ifail.err" "the full pass goes on"
check "live_fail_at_end_full_pass: live files gone" none_left ifail

# 7c. the full pass fails (no recording where it should be): failed, the live files are kept
cp "$work/memo.mic.raw" "$live/gone.mic.raw"
: >"$live/gone.them.raw"
follow gone
gone=$follower
following gone
done_ok gone 20.00
check "live_final_fails_keeps_files" exits "$gone" 1
check "live_final_fails_keeps_files: failed" status state failed
check "live_final_fails_keeps_files: kept" test -s "$live/gone.mic.raw"
rm -f "$live"/gone.*

# 8. asked to stop (SIGTERM): it says so with .stopped, and writes nothing more
: >"$live/term.mic.raw"
: >"$live/term.them.raw"
follow term
term=$follower
following term
kill -TERM "$term"
check "live_term_marks_stopped" exits "$term" 130
check "live_term_marks_stopped: .stopped" test -e "$live/term.stopped"
check "live_term_marks_stopped: status" status state stopped
check "live_term_marks_stopped: no transcript" test ! -e "$work/term.transcript.json"
rm -f "$live"/term.*

# 9. no model: failed, said
TAPEBOX_SCRIBE_MODEL=not-there follow nomodel
check "live_missing_model" exits "$follower" 1
check "live_missing_model: failed" status state failed
check "live_missing_model: said" has "$TAPEBOX_RUN_DIR/scribe.json" "not there"

# 10. only a large model for the processor: the live pass waits for the end and says so, without
# holding the others' turn (the model is never loaded: an empty file stands for it)
mkdir -p "$work/models"
ln -s "$models/ggml-silero-v6.2.0.bin" "$work/models/"
: >"$work/models/ggml-large-test.bin"
: >"$live/big.mic.raw"
: >"$live/big.them.raw"
TAPEBOX_MODELS=$work/models TAPEBOX_SCRIBE_MODEL=large-test follow big
big=$follower
check "live_large_on_cpu_waits" wait_for 30 has "$TAPEBOX_RUN_DIR/scribe.json" "light model"
check "live_large_on_cpu_waits: turn free" flock -n "$TAPEBOX_RUN_DIR/scribe.lock" true
check "live_large_on_cpu_waits: no live text" test ! -e "$live/big.transcript.live.json"
printf 'skip\n' >"$live/big.done"
check "big: ends on skip" exits "$big" 0

# 10b. the same with tiny there too (tapebox-models fetches it): the live pass runs on it
ln -s "$models/ggml-tiny.bin" "$work/models/"
cp "$work/memo.wav" "$work/tinylive.wav"
cp "$work/memo.mic.raw" "$live/tinylive.mic.raw"
cp "$work/memo.them.raw" "$live/tinylive.them.raw"
TAPEBOX_MODELS=$work/models TAPEBOX_SCRIBE_MODEL=large-test follow tinylive
tinylive=$follower
check "live_large_on_cpu_falls_back_to_tiny" wait_for 60 has "$live/tinylive.transcript.live.json" kingdom
check "live_large_on_cpu_falls_back_to_tiny: model" has "$live/tinylive.transcript.live.json" '"model":"tiny"'
printf 'skip\n' >"$live/tinylive.done"
check "tinylive: ends on skip" exits "$tinylive" 0

# 11. the engine lives on (a window keeps it) but finished the recording without a word: it could not
# write .done (a full disk, the folder removed). Asked on its socket once nothing grows, it says so,
# and the follower ends rather than wait for ever holding everybody's transcription turn. A fake
# engine: it answers "status" with what the test put in a file.
answer=$work/engine-answer
engine_says() { # engine_says STATE FILE TRANSCRIBE
    printf '{"re":"status","ok":true,"msg":"","state":"%s","file":"%s","last":"%s","error":"","transcribe":%s}\n' "$1" "$2" "$2" "$3" >"$answer.new"
    mv "$answer.new" "$answer"
}
engine_says paused "$work/orphan.wav" true
python3 -I -c '
import socket, sys
srv = socket.socket(socket.AF_UNIX)
srv.bind(sys.argv[1])
srv.listen(4)
while True:
    c, _ = srv.accept()
    c.settimeout(2)
    try:
        if c.recv(64).startswith(b"status"):
            c.sendall(open(sys.argv[2], "rb").read())
    except OSError:
        pass
    c.close()
' "$TAPEBOX_RUN_DIR/engine.sock" "$answer" &
sock_engine=$!
started+=("$sock_engine")
wait_for 10 test -S "$TAPEBOX_RUN_DIR/engine.sock"
cp "$work/memo.wav" "$work/orphan.wav"
cp "$work/memo.mic.raw" "$live/orphan.mic.raw"
cp "$work/memo.them.raw" "$live/orphan.them.raw"
TAPEBOX_LIVE_STALL=2 follow orphan "$sock_engine"
orphan=$follower
check "live_engine_paused_waits" wait_for 60 has "$live/orphan.transcript.live.json" kingdom
sleep 8 # several askings: the engine holds it paused
check "live_engine_paused_waits: still there" alive "$orphan"
check "live_engine_paused_waits: no full pass" test ! -e "$work/orphan.transcript.json"
engine_says idle "" true
check "live_engine_done_without_word_full_pass" wait_for 120 test -s "$work/orphan.transcript.json"
check "live_engine_done_without_word_full_pass: ends well" exits "$orphan" 0
check "live_engine_done_without_word_full_pass: said" has "$work/orphan.err" "without a word"
check "live_engine_done_without_word_full_pass: live files gone" none_left orphan
check "live_engine_done_without_word_full_pass: turn free" flock -n "$TAPEBOX_RUN_DIR/scribe.lock" true
# the same while transcription was turned off: nothing is written down, nothing is left
engine_says idle "" false
cp "$work/memo.wav" "$work/orphan2.wav"
cp "$work/memo.mic.raw" "$live/orphan2.mic.raw"
cp "$work/memo.them.raw" "$live/orphan2.them.raw"
TAPEBOX_LIVE_STALL=2 follow orphan2 "$sock_engine"
check "live_engine_done_without_word_off_skips" exits "$follower" 0
check "live_engine_done_without_word_off_skips: no transcript" test ! -e "$work/orphan2.transcript.json"
check "live_engine_done_without_word_off_skips: no file left" none_left orphan2
kill "$sock_engine"
wait "$sock_engine" 2>/dev/null
rm -f "$TAPEBOX_RUN_DIR/engine.sock"

check "no sanitizer report" bash -c "! grep -l -E 'Sanitizer|runtime error' '$work'/*.err"

if [ "$failed" = 0 ]; then echo "live.sh: $pass checks ok"; else echo "live.sh: $pass checks ok, $failed FAILED"; fi
[ "$failed" = 0 ]
