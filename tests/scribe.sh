#!/bin/bash
# The transcriber, end to end, on real speech: three short public-domain readings (LibriVox, in
# tests/data: two passages by one reader, one by another) put together into recordings with
# tests/splice. Whisper's smallest model on the processor, so it runs anywhere; the speaker model
# tells the two readers apart. Without the models (TAPEBOX_MODELS, else ~/.local/share/tapebox/models;
# scripts/tapebox-models fetches them) it says so and passes.
set -u
bin=${TAPEBOX_BIN:?} tbin=${TAPEBOX_TEST_BIN:?}
scribe=$(dirname "$bin")/tapebox-scribe
data=$(cd "$(dirname "$0")/data" && pwd)
models=${TAPEBOX_MODELS:-${XDG_DATA_HOME:-$HOME/.local/share}/tapebox/models}
for m in ggml-tiny.bin ggml-silero-v6.2.0.bin speaker-resnet34.onnx; do
    if [ ! -f "$models/$m" ]; then
        echo "scribe.sh: $models/$m is not there: the transcriber is not tested (scripts/tapebox-models fetches the models)"
        exit 0
    fi
done
work=$(mktemp -d /tmp/tapebox-scribe-test.XXXXXX)
trap 'rm -rf "$work"' EXIT
export TAPEBOX_MODELS=$models TAPEBOX_RUN_DIR=$work/run TAPEBOX_VOICES=$work/voices.json TAPEBOX_SCRIBE_MEMORY=0
# the sanitizers' runtime and onnxruntime's threads: leaks of the libraries are theirs
export ASAN_OPTIONS=detect_leaks=0
pass=0 failed=0
check() { # check NAME COMMAND...
    if "${@:2}"; then pass=$((pass + 1)); else failed=$((failed + 1)); echo "scribe.sh: FAILED: $1"; fi
}
has() { grep -q -i -- "$2" "$1"; }
run() { nice "$bin" transcribe "$@" --model tiny --device cpu --language en; }

# the recordings: A (reader 1), B (reader 2), then reader 1 again; the same as one file per channel
"$tbin/splice" "$work/memo.wav" "0:$data/voice-a1.opus"
"$tbin/splice" "$work/talk.wav" "0:$data/voice-a1.opus" "20.5:$data/voice-b.opus" "45:$data/voice-a2.opus"
mkdir -p "$work/stems"
cp "$work/talk.wav" "$work/stems/Talk.wav"
"$tbin/splice" "$work/stems/Talk (Microphone).wav" "0:$data/voice-a1.opus" "45:$data/voice-a2.opus"
"$tbin/splice" "$work/stems/Talk (Call).wav" "20.5:$data/voice-b.opus"
# the microphone also hears the call a little (loudspeakers): an echo to leave out
"$tbin/splice" "$work/stems/Talk (Microphone).wav" "0:$data/voice-a1.opus" "20.5:$data/voice-b.opus:0.35" "45:$data/voice-a2.opus"

# 1. a memo: one voice, no names in the text
check "memo runs" run "$work/memo.wav" >"$work/memo.out" 2>"$work/memo.err"
check "memo says where the text is" has "$work/memo.out" "memo.transcript.txt"
check "memo text" has "$work/memo.transcript.txt" "kingdom by the sea"
check "memo: no speaker names" bash -c "! grep -q 'Speaker' '$work/memo.transcript.txt'"
check "memo json" has "$work/memo.transcript.json" '"tapebox_transcript":1'

# 2. one file, two readers: told apart by ear, in order
check "talk runs" run "$work/talk.wav" --events >"$work/talk.ev" 2>"$work/talk.err"
check "talk: progress" has "$work/talk.ev" '"ev":"progress"'
check "talk: two voices" has "$work/talk.ev" '"ev":"voices","source":"mix","count":2'
check "talk: done" has "$work/talk.ev" '"ev":"done"'
python3 -I - "$work/talk.transcript.json" <<'PY' && pass=$((pass + 1)) || { failed=$((failed + 1)); echo "scribe.sh: FAILED: talk speakers"; }
import json, sys
t = json.load(open(sys.argv[1]))
# which speaker says what: the first and the last passage are one reader, the middle one the other
def who(at):
    best = None
    for l in t["lines"]:
        if l["start"] <= at <= l["end"] + 1.0: best = l["speaker"]
    return best
a1, b, a2 = who(8.0), who(32.0), who(52.0)
ok = len(t["speakers"]) == 2 and a1 and b and a1 == a2 and a1 != b
starts = [l["start"] for l in t["lines"]]
ok = ok and starts == sorted(starts)
if not ok: print("speakers:", a1, b, a2, [s["id"] for s in t["speakers"]], file=sys.stderr)
sys.exit(0 if ok else 1)
PY
check "talk text names speakers" has "$work/talk.transcript.txt" "Speaker 2:"

# 3. one file per channel: you and the call by file; the echo of the call in the microphone left out
check "stems run" run "$work/stems/Talk.wav" --voices off >/dev/null 2>"$work/stems.err"
check "stems: me" has "$work/stems/Talk.transcript.txt" "] Me: "
check "stems: call" has "$work/stems/Talk.transcript.txt" "] Call: "
python3 -I - "$work/stems/Talk.transcript.json" <<'PY' && pass=$((pass + 1)) || { failed=$((failed + 1)); echo "scribe.sh: FAILED: stems sources"; }
import json, sys
t = json.load(open(sys.argv[1]))
ids = {s["id"]: s for s in t["speakers"]}
ok = set(ids) == {"mic-1", "call-1"} and ids["mic-1"]["source"] == "mic"
mid = [l for l in t["lines"] if 22.0 < l["start"] < 43.0]
ok = ok and mid and all(l["speaker"] == "call-1" for l in mid) and t["echoes"] >= 1
if not ok: print(json.dumps(t)[:2000], file=sys.stderr)
sys.exit(0 if ok else 1)
PY

# 4. a speaker renamed and remembered: the next recording knows that voice
check "rename" "$bin" transcribe --name "$work/talk.wav" mix-2 "Winston" --remember >/dev/null
check "renamed in the text" has "$work/talk.transcript.txt" "Winston:"
check "renamed in the json" has "$work/talk.transcript.json" '"name":"Winston"'
check "remembered" has <("$bin" transcribe --known) '"name":"Winston"'
check "voices file is private" test "$(stat -c %a "$work/voices.json")" = 600
"$tbin/splice" "$work/again.wav" "0:$data/voice-b.opus" "24:$data/voice-a2.opus"
check "again runs" run "$work/again.wav" >/dev/null 2>"$work/again.err"
check "again: the voice is known" has "$work/again.transcript.txt" "] Winston: "
check "again: the other one is not" has "$work/again.transcript.txt" "] Speaker "
check "transcribing again keeps names" run "$work/talk.wav" >/dev/null 2>&1
check "kept name" has "$work/talk.transcript.txt" "Winston:"
check "forget" "$bin" transcribe --forget Winston
check "forgotten" bash -c "! '$bin' transcribe --known | grep -q Winston"
check "forget an unknown voice fails" bash -c "! '$bin' transcribe --forget Nobody 2>/dev/null"
check "rename an unknown speaker fails" bash -c "! '$bin' transcribe --name '$work/talk.wav' mix-9 X 2>/dev/null"
check "text written again" bash -c "'$bin' transcribe --text '$work/talk.wav' >/dev/null"

# 5. long recordings go through in blocks; the result is the same kind of thing
check "blocks" env TAPEBOX_SCRIBE_BLOCK=17 nice "$bin" transcribe "$work/talk.wav" --model tiny --device cpu --language en --events >"$work/blocks.ev" 2>&1
check "blocks: two voices" has "$work/blocks.ev" '"count":2'
check "blocks: the whole text" has "$work/talk.transcript.txt" "winged"

# 6. what goes wrong is said
check "no recording" bash -c "! '$bin' transcribe '$work/none.wav' 2>/dev/null"
echo "not sound" >"$work/bad.wav"
check "not a sound" bash -c "! '$bin' transcribe '$work/bad.wav' --model tiny --device cpu 2>/dev/null"
check "unknown model" bash -c "'$bin' transcribe '$work/memo.wav' --model nope 2>&1 | grep -q 'tapebox-models'"
check "bad language" bash -c "! '$bin' transcribe '$work/memo.wav' --language klingon 2>/dev/null"
check "bad option" bash -c "! '$bin' transcribe '$work/memo.wav' --frobnicate 2>/dev/null"
check "error event" bash -c "'$bin' transcribe '$work/memo.wav' --model nope --events 2>/dev/null | grep -q '\"ev\":\"error\"'"
# a transcription that fails while another one is at work leaves the status file to that one
mkdir -p "$TAPEBOX_RUN_DIR"
echo '{"pid":1,"recording":"x","state":"working","percent":5}' >"$TAPEBOX_RUN_DIR/scribe.json"
flock "$TAPEBOX_RUN_DIR/scribe.lock" sleep 2 &
holder=$!
sleep 0.3
check "status left to the one at work" bash -c "! '$bin' transcribe '$work/none.wav' 2>/dev/null && grep -q '\"pid\":1,' '$TAPEBOX_RUN_DIR/scribe.json'"
wait "$holder" 2>/dev/null
flock -w 5 "$TAPEBOX_RUN_DIR/scribe.lock" true
check "status says the failure when nobody works" bash -c "! '$bin' transcribe '$work/none.wav' 2>/dev/null && grep -q '\"state\":\"failed\"' '$TAPEBOX_RUN_DIR/scribe.json'"
check "bad language in the status" bash -c "! '$bin' transcribe '$work/memo.wav' --language xx 2>/dev/null && grep -q 'not a language' '$TAPEBOX_RUN_DIR/scribe.json'"
# stopped halfway: nothing half-written is left
nice "$scribe" "$work/talk.wav" --model tiny --device cpu --language en >/dev/null 2>&1 &
pid=$!
sleep 1.5
kill -INT "$pid" 2>/dev/null
wait "$pid"
stopped=$?
check "stopped: no part files" bash -c "! ls '$work'/*.part 2>/dev/null | grep -q ."
check "stopped or finished" test "$stopped" = 130 -o "$stopped" = 0

if [ "$failed" = 0 ]; then echo "scribe.sh: $pass checks ok"; else echo "scribe.sh: $pass checks ok, $failed FAILED"; fi
[ "$failed" = 0 ]
