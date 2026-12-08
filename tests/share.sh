#!/bin/bash
# End-to-end test of `tapebox share`: the real program (the sanitized build) on files in a scratch directory.
# No PipeWire and no engine: share only reads a recording and its transcript and writes files beside them.
# Everything runs with HOME / XDG_RUNTIME_DIR / TAPEBOX_RUN_DIR in the scratch directory.
#   TAPEBOX_BIN=build/san/tapebox tests/share.sh     (make check does this)
set -u
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
bin=${TAPEBOX_BIN:?}
command -v python3 >/dev/null || { echo "share: python3 is required" >&2; exit 1; }

T=$(mktemp -d)
cleanup() {
    local p
    for p in $(jobs -p); do kill "$p" 2>/dev/null; done # only children of this shell
    wait 2>/dev/null
    rm -rf "$T"
}
trap cleanup EXIT
mkdir -p "$T/run" "$T/home" "$T/rec" "$T/err"
chmod 700 "$T/run"
for v in PIPEWIRE_REMOTE PIPEWIRE_CONFIG_DIR PIPEWIRE_CONFIG_NAME DBUS_SESSION_BUS_ADDRESS WAYLAND_DISPLAY DISPLAY XDG_CONFIG_HOME; do unset $v; done
export XDG_RUNTIME_DIR=$T/run PIPEWIRE_RUNTIME_DIR=$T/run HOME=$T/home
export TAPEBOX_RUN_DIR=$T/tb TAPEBOX_SETTINGS=$T/settings.conf TAPEBOX_DIR=$T/rec
export ASAN_OPTIONS=detect_leaks=0:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1
[ "$XDG_RUNTIME_DIR" != "/run/user/$(id -u)" ] || { echo "share: ABORT: the runtime directory is the user's own" >&2; exit 1; }

fails=0
check() { if eval "$2"; then echo "ok: $1"; else echo "FAIL: $1" >&2; fails=$((fails + 1)); fi; }
# run NAME ARGS...: the program, its stdout in $T/NAME.out, its stderr in $T/err/NAME, its exit code in $rc
run() { local name=$1; shift; "$bin" "$@" >"$T/$name.out" 2>"$T/err/$name"; rc=$?; }

cp "$here/data/voice-a1.opus" "$T/rec/talk.opus"
cp "$here/data/share/talk.transcript.json" "$T/rec/talk.transcript.json"
cp "$here/data/voice-a1.opus" "$T/rec/bare.opus"

run subs share "$T/rec/talk.opus" --subtitles
check subs_made '[ $rc -eq 0 ] && [ -f "$T/rec/talk.srt" ] && [ -f "$T/rec/talk.vtt" ] && cmp -s "$T/rec/talk.srt" "$here/data/share/talk.srt"'
check subs_vtt_golden 'cmp -s "$T/rec/talk.vtt" "$here/data/share/talk.vtt"'
check subs_text_output 'grep -q "^made $T/rec/talk.srt\$" "$T/subs.out" && grep -q "^made $T/rec/talk.vtt\$" "$T/subs.out"'

run json share "$T/rec/talk.opus" --subtitles --json
check subs_json 'python3 -I -c "
import json, sys
d = json.loads(open(sys.argv[1]).read())
k = [m[\"kind\"] for m in d[\"made\"]]
assert d[\"ok\"] is True and d[\"transcript\"] is True and k == [\"srt\", \"vtt\"], d
assert all(m[\"path\"].startswith(\"/\") and m[\"bytes\"] > 0 for m in d[\"made\"]), d
assert d[\"recording\"].endswith(\"/talk.opus\") and d[\"skipped\"] == [], d
" "$T/json.out"'

run outdir share "$T/rec/talk.opus" --subtitles --out "$T/new/dir"
check subs_out_dir '[ $rc -eq 0 ] && [ -f "$T/new/dir/talk.srt" ] && [ -f "$T/new/dir/talk.vtt" ] && ! ls "$T/new/dir"/.tapebox-share-* >/dev/null 2>&1'

run range share "$T/rec/talk.opus" --subtitles --from 5 --to 15 --out "$T/range"
check subs_range '[ $rc -eq 0 ] && [ -f "$T/range/talk (0m05s-0m15s).srt" ] && head -2 "$T/range/talk (0m05s-0m15s).srt" | grep -q "^00:00:00,000 --> 00:00:00,800\$"'

cp "$T/rec/talk.srt" "$T/before.srt"
echo junk >"$T/rec/talk.srt"
run again share "$T/rec/talk.opus" --subtitles
check subs_replaced '[ $rc -eq 0 ] && cmp -s "$T/rec/talk.srt" "$T/before.srt"'

run bare share "$T/rec/bare.opus" --subtitles
check subs_no_transcript '[ $rc -eq 2 ] && grep -q "^skipped srt: no transcript" "$T/bare.out" && grep -q "^skipped vtt: no transcript" "$T/bare.out" && [ ! -s "$T/err/bare" ] && [ ! -e "$T/rec/bare.srt" ]'

cp "$here/data/voice-a1.opus" "$T/rec/broken.opus"
echo '{"not":"a transcript"' >"$T/rec/broken.transcript.json"
run broken share "$T/rec/broken.opus" --subtitles --json
check broken_transcript_subs 'python3 -I -c "
import json, sys
d = json.loads(open(sys.argv[1]).read())
assert d[\"ok\"] is True and d[\"transcript\"] is False and len(d[\"skipped\"]) == 2 and d[\"notes\"], d
" "$T/broken.out" && [ $rc -eq 2 ]'

run badfile share "$T/nothing.opus"
check share_bad_file '[ $rc -eq 1 ] && grep -q "^tapebox: " "$T/err/badfile"'
run badopt share --bogus
check share_bad_option '[ $rc -eq 1 ] && grep -q "^tapebox: " "$T/err/badopt"'
run badjson share "$T/nothing.opus" --json
check share_bad_file_json 'python3 -I -c "
import json, sys
d = json.loads(open(sys.argv[1]).read())
assert d[\"ok\"] is False and d[\"error\"], d
" "$T/badjson.out" && [ $rc -eq 1 ]'

for args in "--json --bogus" "--json" "--json x.opus --from nope"; do
    run usage share $args
    check "usage_json ($args)" 'python3 -I -c "
import json, sys
d = json.loads(open(sys.argv[1]).read())
assert d[\"ok\"] is False and d[\"error\"] and d[\"made\"] == [] and d[\"notes\"] == [], d
" "$T/usage.out" && [ $rc -eq 1 ] && [ ! -s "$T/err/usage" ]'
done

# ---- the HTML page ----
pkg=$(cd "$here/.." && pwd)
has_node() { command -v node >/dev/null; }
# page_audio PAGE OUT: the page's audio block (base64 in a script element) decoded into OUT; prints the mime
page_audio() {
    python3 -I -c "
import base64, re, sys
h = open(sys.argv[1], encoding=\"utf-8\").read()
m = re.search(r\"<script type=\\\"application/octet-stream\\\" id=\\\"tb-audio\\\">([A-Za-z0-9+/=]*)</script>\", h)
open(sys.argv[2], \"wb\").write(base64.b64decode(m.group(1), validate=True))
print(re.search(r\"<audio id=\\\"audio\\\" preload=\\\"auto\\\" data-mime=\\\"([^\\\"]*)\\\"\", h).group(1))
" "$1" "$2"
}
# info_is FILE CHANNELS SECONDS: what `tapebox info` says about it, within a tenth of a second
info_is() {
    "$bin" info "$1" >"$T/info.json" 2>>"$T/err/info" && python3 -I -c "
import json, sys
d = json.load(open(sys.argv[1]))
assert d[\"channels\"] == int(sys.argv[2]) and abs(d[\"seconds\"] - float(sys.argv[3])) < 0.1, d
" "$T/info.json" "$2" "$3"
}
run html share "$T/rec/talk.opus" --html
check html_made '[ $rc -eq 0 ] && [ -s "$T/rec/talk.html" ] && grep -q "^made $T/rec/talk.html\$" "$T/html.out"'
check html_has_every_line 'python3 -I -c "
import json, re, sys
h = open(sys.argv[1], encoding=\"utf-8\").read()
m = re.search(r\"<script type=\\\"application/json\\\" id=\\\"tb-data\\\">(.*?)</script>\", h, re.S)
d = json.loads(m.group(1))
f = json.load(open(sys.argv[2], encoding=\"utf-8\"))
want = [l[\"text\"] for l in f[\"lines\"] if l[\"start\"] < 19.5]
assert [l[\"t\"] for l in d[\"lines\"]] == want, (d[\"lines\"], want)
assert d[\"speakers\"][2][\"name\"] == \"<script>alert(1)</script>\", d[\"speakers\"]
assert d[\"title\"] == \"talk\" and d[\"language\"] == \"English\" and abs(d[\"seconds\"] - 19.5) < 0.1, d
assert \"</script><b>\" not in h and h.count(\"<script\") == 3
" "$T/rec/talk.html" "$here/data/share/talk.transcript.json"'
check data_uri_decodes '[ "$(page_audio "$T/rec/talk.html" "$T/back.opus")" = "audio/ogg; codecs=opus" ] && head -c 4 "$T/back.opus" | grep -q OggS && info_is "$T/back.opus" 1 19.5'
check html_offline '! grep -Eqi "(src|href)=\"(https?:)?//" <(grep -v -F "href=\"https://github.com/comus3/tapebox\"" "$T/rec/talk.html") && ! grep -qi "@import" "$T/rec/talk.html" && ! grep -Eqi "url\\((\"|'"'"')?(https?:)?//" "$T/rec/talk.html" && [ "$(grep -o "https\\?://[^\"<> ]*" "$T/rec/talk.html" | sort -u)" = "https://github.com/comus3/tapebox" ] && grep -q "Content-Security-Policy\" content=\"default-src '"'"'none'"'"'" "$T/rec/talk.html" && grep -q "media-src blob:;" "$T/rec/talk.html" && ! grep -q "data:" "$T/rec/talk.html"'
check js_size_and_no_markup_writes '[ "$(wc -l <"$pkg/share/player.js")" -lt 300 ] && ! grep -Eq "innerHTML|outerHTML|insertAdjacentHTML|document\.write" "$pkg/share/player.js"'
if has_node; then
    check html_js_syntax 'python3 -I -c "
import re, sys
h = open(sys.argv[1], encoding=\"utf-8\").read()
s = [m for m in re.findall(r\"<script>(.*?)</script>\", h, re.S)]
assert len(s) == 1
open(sys.argv[2], \"w\", encoding=\"utf-8\").write(s[0])
" "$T/rec/talk.html" "$T/page.js" && node --check "$T/page.js"'
    check share_js_unit 'node "$here/share_js.cjs" "$pkg/share/player.js" >/dev/null'
else
    echo "ok: html_js_syntax (skipped: node is not installed)"
    echo "ok: share_js_unit (skipped: node is not installed)"
fi

run htmlbare share "$T/rec/bare.opus" --html
check html_no_transcript '[ $rc -eq 0 ] && [ -s "$T/rec/bare.html" ] && grep -q "^note: no transcript: run \"tapebox transcribe FILE\" first" "$T/htmlbare.out" && grep -q "\"lines\":\[\]" "$T/rec/bare.html"'

cp "$here/data/voice-a1.opus" "$T/rec/junk.opus"
printf '{"lines":[' >"$T/rec/junk.transcript.json"
run junk share "$T/rec/junk.opus" --json
check broken_transcript 'python3 -I -c "
import json, sys
d = json.loads(open(sys.argv[1]).read())
assert d[\"ok\"] is True and d[\"transcript\"] is False, d
assert [m[\"kind\"] for m in d[\"made\"] if m[\"kind\"] != \"video\"] == [\"html\"], d
assert {s[\"kind\"] for s in d[\"skipped\"]} - {\"video\"} == {\"srt\", \"vtt\"}, d
assert any(n.startswith(\"cannot read the transcript\") for n in d[\"notes\"]), d
" "$T/junk.out" && [ $rc -eq 2 ] && [ -s "$T/rec/junk.html" ] && [ ! -e "$T/rec/junk.srt" ]'

mkdir -p "$T/bin"
printf '#!/bin/sh\nprintf "%%s\\n" "$1" >>"%s/open.log"\n' "$T" >"$T/bin/xdg-open"
chmod +x "$T/bin/xdg-open"
PATH="$T/bin:$PATH" run open share "$T/rec/talk.opus" --html --open
for _ in $(seq 50); do [ -s "$T/open.log" ] && break; sleep 0.1; done
check html_open '[ $rc -eq 0 ] && grep -qx "$T/rec/talk.html" "$T/open.log"'
run opennothing share "$T/rec/talk.opus" --subtitles --open
check open_nothing '[ $rc -eq 0 ] && grep -q "^note: nothing to open" "$T/opennothing.out"'

# a 44.1 kHz stereo recording (most imported files): Opus cannot take the rate, the page carries MP3
python3 -I -c "
import math, struct, sys, wave
w = wave.open(sys.argv[1], \"wb\")
w.setnchannels(2); w.setsampwidth(2); w.setframerate(44100)
w.writeframes(b\"\".join(struct.pack(\"<hh\", int(9000 * math.sin(2 * math.pi * 330 * i / 44100)), 0) for i in range(44100 * 3)))
w.close()
" "$T/rec/cd.wav"
run cd share "$T/rec/cd.wav" --html
check html_44k '[ $rc -eq 0 ] && [ "$(page_audio "$T/rec/cd.html" "$T/cd.mp3")" = "audio/mpeg" ] && info_is "$T/cd.mp3" 1 3.0'

# rates the encoder refuses (a pro interface at 96 kHz, an odd 7000 Hz): resampled to 48 kHz, nothing lost
for rate in 96000 7000; do
    python3 -I -c "
import math, struct, sys, wave
r = int(sys.argv[2])
w = wave.open(sys.argv[1], \"wb\")
w.setnchannels(1); w.setsampwidth(2); w.setframerate(r)
w.writeframes(b\"\".join(struct.pack(\"<h\", int(9000 * math.sin(2 * math.pi * 330 * i / r))) for i in range(r * 3)))
w.close()
" "$T/rec/hr$rate.wav" $rate
    run hr$rate share "$T/rec/hr$rate.wav"
    check "html_${rate}hz" '[ -s "$T/rec/hr'$rate'.html" ] && [ "$(page_audio "$T/rec/hr'$rate'.html" "$T/hr'$rate'.opus")" = "audio/ogg; codecs=opus" ] && info_is "$T/hr'$rate'.opus" 1 3.0'
    check "share_${rate}hz_exit" '[ $rc -le 2 ]'
    rm -f "$T/rec/hr$rate".*
done

# seventy minutes (noise at 8 kHz: Opus spends the same bits a second at any rate, and noise is its worst
# case): the page stays small enough to send, and the player's own decoder gives the audio back
python3 -I -c "
import os, sys, wave
w = wave.open(sys.argv[1], \"wb\")
w.setnchannels(1); w.setsampwidth(2); w.setframerate(8000)
for _ in range(70):
    w.writeframes(os.urandom(8000 * 2 * 60))
w.close()
" "$T/rec/long.wav"
run long share "$T/rec/long.wav" --html
rm -f "$T/rec/long.wav"
check long_page_small '[ $rc -eq 0 ] && [ "$(stat -c %s "$T/rec/long.html")" -lt 35000000 ] && [ "$(stat -c %s "$T/rec/long.html")" -gt 15000000 ]'
if has_node; then
    check long_page_decodes 'node "$here/share_js.cjs" "$pkg/share/player.js" "$T/rec/long.html" "$T/long.opus" >/dev/null && info_is "$T/long.opus" 1 4200'
else
    echo "ok: long_page_decodes (skipped: node is not installed)"
fi
echo "  (seventy minutes: a page of $(stat -c %s "$T/rec/long.html" 2>/dev/null) bytes)"
rm -f "$T/rec/long.html" "$T/long.opus"

check no_home_path '! grep -qF "$T" "$T/rec/talk.html" && ! grep -qF "$T" "$T/rec/bare.html"'

# a signal while the page is being made (two minutes of tone: long enough to be caught encoding): no
# half-made page, no temp folder, exit 128 + 15
python3 -I -c "
import math, struct, sys, wave
w = wave.open(sys.argv[1], \"wb\")
w.setnchannels(1); w.setsampwidth(2); w.setframerate(16000)
one = b\"\".join(struct.pack(\"<h\", int(8000 * math.sin(2 * math.pi * 440 * i / 16000))) for i in range(16000))
w.writeframes(one * 120)
w.close()
" "$T/rec/sig.wav"
"$bin" share "$T/rec/sig.wav" --html >/dev/null 2>"$T/err/sig" &
spid=$!
for _ in $(seq 400); do ls -A "$T/rec" | grep -q "tapebox-share-" && break; sleep 0.005; done
kill -TERM $spid 2>/dev/null
wait $spid
src=$?
rm -f "$T/rec/sig.wav"
check signal_leaves_nothing '[ $src -eq 143 ] && [ ! -e "$T/rec/sig.html" ] && ! ls -A "$T/rec" | grep -q "tapebox-share-" && [ ! -s "$T/err/sig" ]'

# ---- the video (ffmpeg) ----
has_ff() { command -v ffmpeg >/dev/null && command -v ffprobe >/dev/null; }
skip_ff() { for c in "$@"; do echo "ok: $c (skipped: ffmpeg is not installed)"; done; }
have_all() { local b=$1 e; shift; for e in "$@"; do [ -s "$b.$e" ] || return 1; done; }
probe() { ffprobe -v error -show_entries "$1" -of csv=p=0 "$2" 2>>"$T/err/ffprobe"; }
if has_ff; then
    run video share "$T/rec/talk.opus" --video
    check video_streams '[ $rc -eq 0 ] && [ "$(probe stream=codec_name,codec_type "$T/rec/talk.mp4" | sort | tr "\n" " ")" = "aac,audio h264,video mov_text,subtitle " ]'
    check video_size '[ "$(probe stream=width,height "$T/rec/talk.mp4" | grep -v "^,*\$" | head -1)" = "1280,720" ]'
    check video_length 'python3 -I -c "import sys; assert abs(float(sys.argv[1]) - 19.5) <= 0.5, sys.argv[1]" "$(probe format=duration "$T/rec/talk.mp4")"'
    check video_text_output 'grep -q "^made $T/rec/talk.mp4\$" "$T/video.out" && [ ! -s "$T/err/video" ]'

    odd="-it's: \"a\" talk ü"
    cp "$T/rec/talk.opus" "$T/rec/$odd.opus"
    cp "$T/rec/talk.transcript.json" "$T/rec/$odd.transcript.json"
    run odd share "$T/rec/$odd.opus"
    check odd_name_all '[ $rc -eq 0 ] && have_all "$T/rec/$odd" html mp4 srt vtt'

    run videobare share "$T/rec/bare.opus" --video
    check video_no_transcript '[ $rc -eq 0 ] && [ "$(probe stream=codec_type "$T/rec/bare.mp4" | sort | tr "\n" " ")" = "audio video " ]'

    # a TERM while ffmpeg runs: the stub stands in for the long encode (it answers the probe with the real
    # ffmpeg), the run stops it by its pid, leaves nothing and ends with 128 + 15
    mkdir -p "$T/slowbin" "$T/kill"
    real_ff=$(command -v ffmpeg)
    cat >"$T/slowbin/ffmpeg" <<EOF
#!/bin/sh
case " \$* " in *" -filters "*|*" -encoders "*) exec "$real_ff" "\$@";; esac
echo \$\$ >"$T/ff.pid.part" && mv "$T/ff.pid.part" "$T/ff.pid"
exec sleep 30
EOF
    chmod +x "$T/slowbin/ffmpeg"
    cp "$T/rec/talk.opus" "$T/rec/talk.transcript.json" "$T/kill/"
    PATH="$T/slowbin:$PATH" "$bin" share "$T/kill/talk.opus" --video >/dev/null 2>"$T/err/killed" &
    spid=$!
    for _ in $(seq 200); do [ -s "$T/ff.pid" ] && break; sleep 0.05; done
    ffpid=$(cat "$T/ff.pid" 2>/dev/null)
    t0=$SECONDS
    kill -TERM $spid 2>/dev/null
    wait $spid
    krc=$?
    took=$((SECONDS - t0)) # the stub sleeps 30 s: a run that waited for it took far longer than this
    gone=no
    for _ in $(seq 30); do { [ -n "$ffpid" ] && ! kill -0 "$ffpid" 2>/dev/null; } && { gone=yes; break; }; sleep 0.1; done
    [ -n "$ffpid" ] && [ $gone = no ] && kill "$ffpid" 2>/dev/null # ours, by its recorded pid
    check video_killed '[ -n "$ffpid" ] && [ $krc -eq 143 ] && [ $took -le 5 ] && [ $gone = yes ] && [ ! -e "$T/kill/talk.mp4" ] && ! ls -A "$T/kill" | grep -q "tapebox-share-" && [ ! -s "$T/err/killed" ]'

    # an ffmpeg without the gradients source (before 4.4): skipped, naming it; the rest is made
    mkdir -p "$T/oldbin" "$T/old"
    cat >"$T/oldbin/ffmpeg" <<EOF
#!/bin/sh
case " \$* " in *" -filters "*) "$real_ff" "\$@" | grep -v " gradients "; exit 0;; esac
exec "$real_ff" "\$@"
EOF
    chmod +x "$T/oldbin/ffmpeg"
    PATH="$T/oldbin:$PATH" run old share "$T/rec/talk.opus" --out "$T/old"
    check video_old_ffmpeg '[ $rc -eq 2 ] && grep -qx "skipped video: this ffmpeg has no gradients filter" "$T/old.out" && have_all "$T/old/talk" html srt vtt && [ ! -e "$T/old/talk.mp4" ]'

    # an ffmpeg that fails on an option: the error names it, not the generic last line
    mkdir -p "$T/badbin" "$T/bad"
    cat >"$T/badbin/ffmpeg" <<EOF
#!/bin/sh
case " \$* " in *" -filters "*|*" -encoders "*) exec "$real_ff" "\$@";; esac
echo "[AVFilterGraph @ 0x1] No such filter: 'gradients'" >&2
echo "Error : Filter not found" >&2
exit 8
EOF
    chmod +x "$T/badbin/ffmpeg"
    PATH="$T/badbin:$PATH" run bad share "$T/rec/talk.opus" --video --out "$T/bad"
    check video_ffmpeg_reason '[ $rc -eq 1 ] && grep -qx "tapebox: ffmpeg failed: \[AVFilterGraph @ 0x1\] No such filter: '"'"'gradients'"'"'" "$T/err/bad" && ! ls -A "$T/bad" | grep -q "tapebox-share-"'

    # started by a parent that ignores SIGCHLD (children would be reaped behind our back): still made
    mkdir -p "$T/ign"
    python3 -I -c "
import os, signal, sys
signal.signal(signal.SIGCHLD, signal.SIG_IGN)
os.execv(sys.argv[1], sys.argv[1:])
" "$bin" share "$T/rec/talk.opus" --video --out "$T/ign" >"$T/ign.out" 2>"$T/err/ign"
    check video_sigchld_ignored '[ $? -eq 0 ] && [ -s "$T/ign/talk.mp4" ]'
else
    skip_ff video_streams video_size video_length video_text_output odd_name_all video_no_transcript video_killed \
        video_old_ffmpeg video_ffmpeg_reason video_sigchld_ignored
fi

# ---- a part of a recording: --from / --to ----
mkdir -p "$T/part"
run part share "$T/rec/talk.opus" --html --subtitles --from 0:05 --to 0:12 --out "$T/part"
check range_names '[ $rc -eq 0 ] && [ -s "$T/part/talk (0m05s-0m12s).html" ] && [ -s "$T/part/talk (0m05s-0m12s).srt" ] && [ -s "$T/part/talk (0m05s-0m12s).vtt" ] && [ ! -e "$T/part/talk.html" ]'
check range_audio '[ "$(page_audio "$T/part/talk (0m05s-0m12s).html" "$T/part.opus")" = "audio/ogg; codecs=opus" ] && info_is "$T/part.opus" 1 7.0'
check range_lines 'python3 -I -c "
import json, re, sys
h = open(sys.argv[1], encoding=\"utf-8\").read()
d = json.loads(re.search(r\"<script type=\\\"application/json\\\" id=\\\"tb-data\\\">(.*?)</script>\", h, re.S).group(1))
first = d[\"lines\"][0]
assert first[\"t\"].startswith(\"Ça va\") and first[\"s\"] == 0 and abs(first[\"e\"] - 0.8) < 0.01, first
assert not any(\"Hello\" in l[\"t\"] for l in d[\"lines\"]), d[\"lines\"]
assert abs(d[\"seconds\"] - 7.0) < 0.1, d[\"seconds\"]
" "$T/part/talk (0m05s-0m12s).html" && head -2 "$T/part/talk (0m05s-0m12s).srt" | grep -q "^00:00:00,000 --> " && ! grep -q Hello "$T/part/talk (0m05s-0m12s).srt"'
run partpast share "$T/rec/talk.opus" --subtitles --from 0:05 --to 5:00 --out "$T/part"
check range_to_clamped '[ $rc -eq 0 ] && [ -s "$T/part/talk (0m05s-0m19.5s).srt" ]'
run help share --help
check share_help '[ $rc -eq 0 ] && grep -q "usage: tapebox share FILE" "$T/help.out"'
run sub1 share "$T/rec/talk.opus" --subtitles --from 0.5 --to 0.9 --out "$T/part"
run sub2 share "$T/rec/talk.opus" --html --from 0.1 --to 0.4 --out "$T/part"
run sub3 share "$T/rec/talk.opus" --html --from 0.5 --to 0.9 --out "$T/part"
check range_subsecond_names '[ -s "$T/part/talk (0m00.5s-0m00.9s).srt" ] && [ -s "$T/part/talk (0m00.1s-0m00.4s).html" ] && [ -s "$T/part/talk (0m00.5s-0m00.9s).html" ]'
run bad1 share "$T/rec/talk.opus" --from 0:12 --to 0:05
check range_bad_order '[ $rc -eq 1 ] && grep -q "^tapebox: --to must come after --from" "$T/err/bad1"'
run bad2 share "$T/rec/talk.opus" --from 5:00
check range_bad_from '[ $rc -eq 1 ] && grep -q "^tapebox: the recording is only 0:19 long" "$T/err/bad2" && ! ls -A "$T/rec" | grep -q "tapebox-share-\|5.00"'
if has_ff; then
    run partvideo share "$T/rec/talk.opus" --video --from 0:05 --to 0:12 --out "$T/part"
    check range_video '[ $rc -eq 0 ] && python3 -I -c "import sys; assert abs(float(sys.argv[1]) - 7.0) <= 0.5, sys.argv[1]" "$(probe format=duration "$T/part/talk (0m05s-0m12s).mp4")"'
    # a missing filter option is named, not the generic closing line
    mkdir -p "$T/optbin" "$T/opt"
    cat >"$T/optbin/ffmpeg" <<EOF
#!/bin/sh
case " \$* " in *" -filters "*|*" -encoders "*) exec "$real_ff" "\$@";; esac
echo "[Parsed_gblur_0 @ 0x1] Could not set non-existent option 'zzz'" >&2
echo "Conversion failed!" >&2
exit 8
EOF
    chmod +x "$T/optbin/ffmpeg"
    PATH="$T/optbin:$PATH" run opt share "$T/rec/talk.opus" --video --out "$T/opt"
    check video_option_named '[ $rc -eq 1 ] && grep -q "ffmpeg failed: .*Could not set non-existent option .zzz." "$T/err/opt"'
else
    skip_ff range_video video_option_named
fi

# no ffmpeg on PATH: the rest is made, the video is skipped (exit 2)
mkdir -p "$T/empty" "$T/noff"
PATH="$T/empty" run noff share "$T/rec/talk.opus" --out "$T/noff"
check no_ffmpeg '[ $rc -eq 2 ] && grep -q "^skipped video: ffmpeg is not installed" "$T/noff.out" && have_all "$T/noff/talk" html srt vtt && [ ! -e "$T/noff/talk.mp4" ]'

check srt_no_markup_no_arrow '[ "$(grep -c -- "-->" "$T/rec/talk.srt")" = 7 ] && ! grep -v -- "-->" "$T/rec/talk.srt" | grep -q "[<>{}]"'

check no_temp_left '! ls -A "$T/rec" "$T/range" "$T/new/dir" "$T/noff" "$T/kill" "$T/old" "$T/bad" "$T/ign" "$T/part" "$T/opt" 2>/dev/null | grep -q "tapebox-share-"'
check no_sanitizer_report '! cat "$T"/err/* | grep -Eq "AddressSanitizer|runtime error|LeakSanitizer"'

[ $fails -eq 0 ] && echo "share: all ok" || { echo "share: $fails FAILED" >&2; exit 1; }
