#!/bin/bash
# Makes the demo of the website again: site/demo/NAME.opus and its transcript, recorded and transcribed by tapebox.
#
# The two LibriVox readers of tests/data take turns, one at a fake microphone and one in a fake call app, in the
# isolated session of docs/shoot/common.sh (a private PipeWire: your own sound is never touched). The real engine
# finds the call by itself and records it, `tapebox transcribe` writes it down with the default model, and the
# speakers get their names the way a user gives them. No word or time of the transcript is corrected by hand. The page at /demo/ is
# `tapebox share` on these two files, made when the site is built (site/build.py).
#   site/demo/record.sh     needs pipewire, ffmpeg and the speech models (tapebox-models)
source "$(dirname "$0")/../../docs/shoot/common.sh"
here=$pkg/site/demo
name="Two LibriVox readers on a call"   # the page's title

[ -f "$models_src/ggml-large-v3-turbo.bin" ] || die "no models in $models_src (tapebox-models fetches them)"
export TAPEBOX_MODELS=$models_src TAPEBOX_SCRIBE_MEMORY=8G

start_pipewire
a1=$data/voice-a1.opus a2=$data/voice-a2.opus b=$data/voice-b.opus
track "$T/mic.wav" "1@$a1@0@5.6" "12.2@$a1@5.6@12.1" "26@$a1@12.2@19.5" "42.6@$a2@0@17.9"
track "$T/call.wav" "6.4@$b@1.6@7.3" "18.8@$b@7.3@14.5" "33.4@$b@14.5@23.7"
tb set format opus >/dev/null
tb set stems on >/dev/null                  # who is you and who is the call, for certain
tb set transcribe.language en >/dev/null
tb start "$name" >/dev/null || die "the recording did not start"
call "$T/mic.wav" "$T/call.wav"
engine_up
sleep 61
tb stop || die "the recording did not stop"

rec=$TAPEBOX_DIR/$name.opus
tb transcribe "$rec" || die "the transcription failed"
tb transcribe --name "$rec" mic-1 "First reader" >/dev/null || die "no mic-1"
tb transcribe --name "$rec" call-1 "Second reader" >/dev/null || die "no call-1"
cat "$TAPEBOX_DIR/$name.transcript.txt"
cp "$rec" "$here/"
# the transcript as it is, minus the two readers' voiceprints (the page does not use them)
python3 -I -c 'import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
for s in d["speakers"]:
    s.pop("voice", None)
json.dump(d, open(sys.argv[2], "w", encoding="utf-8"), ensure_ascii=False, separators=(",", ":"))' \
    "$TAPEBOX_DIR/$name.transcript.json" "$here/$name.transcript.json"
