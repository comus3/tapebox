#!/bin/bash
# End-to-end test: the real program (the sanitized build) on a PipeWire of its own. A private daemon in a
# scratch directory (tests/pipewire-test.conf: no devices, no session manager), a fake microphone and fake
# apps (tests/tonegen.c) that play known tones, recordings measured tone by tone (tests/measure.c).
# Nothing here can reach the sound system of whoever runs it: every process gets the scratch runtime
# directory, and the test stops before starting anything if the user's own socket would be in reach.
#   TAPEBOX_BIN=build/san/tapebox TAPEBOX_TEST_BIN=build/san tests/e2e.sh     (make check does this)
# Skipped (exit 0) when pipewire or pw-link is not installed. E2E_KEEP=1 keeps the scratch directory.
set -u
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
bin=${TAPEBOX_BIN:?} tb=${TAPEBOX_TEST_BIN:?}
for c in pipewire pw-link pw-metadata python3; do command -v $c >/dev/null || { echo "e2e: SKIP ($c is not installed)"; exit 0; }; done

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
cleanup() {
    local p f n=0
    for p in $(own_children); do kill "$p" 2>/dev/null; done
    # the engine is nobody's child (it detaches): signalled only while it is still a tapebox
    if [ -n "${engine_pid:-}" ] && [ "$(cat "/proc/$engine_pid/comm" 2>/dev/null)" = tapebox ]; then
        kill "$engine_pid" 2>/dev/null
    fi
    # the stub transcribers of the live section are nobody's children either: signalled only while their
    # PID is still a stub's
    for f in "$T"/stub.pid.*; do
        [ -e "$f" ] || continue
        p=$(cat "$f")
        case "$(cat "/proc/$p/comm" 2>/dev/null)" in tapebox-scribe | other-scribe) kill "$p" 2>/dev/null ;; esac
    done
    while [ -n "$(own_children)" ] && [ $n -lt 20 ]; do sleep 0.1; n=$((n + 1)); done
    for p in $(own_children); do kill -KILL "$p" 2>/dev/null; done
    wait 2>/dev/null
    [ "${E2E_KEEP:-0}" = 1 ] && echo "e2e: kept $T" || rm -rf "$T"
}
trap cleanup EXIT
mkdir -m 700 "$T/run"
mkdir -p "$T/home" "$T/rec"
for v in PIPEWIRE_REMOTE PIPEWIRE_CONFIG_DIR PIPEWIRE_CONFIG_NAME DBUS_SESSION_BUS_ADDRESS WAYLAND_DISPLAY DISPLAY XDG_CONFIG_HOME XDG_CACHE_HOME; do unset $v; done
export XDG_RUNTIME_DIR=$T/run PIPEWIRE_RUNTIME_DIR=$T/run HOME=$T/home
export TAPEBOX_RUN_DIR=$T/tb TAPEBOX_SETTINGS=$T/settings.conf TAPEBOX_DIR=$T/rec TAPEBOX_LINGER_MS=700
# the transcriber the engine starts finds no models (never the real ones: no heavy work in this test)
export TAPEBOX_MODELS=$T/no-models TAPEBOX_VOICES=$T/voices.json TAPEBOX_SCRIBE_MEMORY=0
export TAPEBOX_IGNORE='ignoreme_*'
# the live copy keeps 1 s on the disk (300 by default): what is older becomes a hole, checked below
export TAPEBOX_LIVE_KEEP=1
export ASAN_OPTIONS=detect_leaks=0:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1
[ "$XDG_RUNTIME_DIR" != "/run/user/$(id -u)" ] || { echo "e2e: ABORT: the runtime directory is the user's own" >&2; exit 1; }

fails=0
check() { if eval "$2"; then echo "ok: $1"; else echo "FAIL: $1" >&2; fails=$((fails + 1)); fi; }
wait_until() { local i; for i in $(seq $(($1 * 20))); do eval "$2" && return 0; sleep 0.05; done; return 1; }
# dead PID: gone, or a zombie not yet waited for (kill -0 says yes to those)
dead() { [ ! -d "/proc/$1" ] || grep -q "^State:.Z" "/proc/$1/status" 2>/dev/null; }
# near A B TOL: |A - B| <= TOL
near() { awk -v a="$1" -v b="$2" -v t="$3" 'BEGIN { d = a - b; if (d < 0) d = -d; exit !(d <= t) }'; }
below() { awk -v a="$1" -v b="$2" 'BEGIN { exit !(a < b) }'; }
t() { "$bin" "$@"; }
# tone FILE HZ SIDE(L|R) [WINDOW]: the amplitude of a tone in a file
tone() { "$tb/measure" "$1" ${4:+"@$4"} "$2" | awk -v s="$3" '$1 == "tone" { print (s == "L") ? $3 : $4 }'; }
seconds() { "$tb/measure" "$1" | awk '$1 == "frames" { print $8 }'; }
# the engine's Bluetooth headset stream (tapebox-mic-wake): there? its properties (JSON)? linked from a node?
wake_there() { pw-dump | grep -q '"node.name": "tapebox-mic-wake"'; }
wake_props() { pw-dump | python3 -c 'import json,sys; print(json.dumps(next((o["info"]["props"] for o in json.load(sys.stdin) if o["type"].endswith("Node") and o["info"]["props"].get("node.name") == "tapebox-mic-wake"), {})))'; }
wake_fed_by() { pw-dump | python3 -c '
import json, sys
objs = json.load(sys.stdin)
name = {o["id"]: o["info"]["props"].get("node.name") for o in objs if o["type"].endswith("Node")}
sys.exit(not any(name.get(o["info"]["output-node-id"]) == sys.argv[1] and name.get(o["info"]["input-node-id"]) == "tapebox-mic-wake"
                 for o in objs if o["type"].endswith("Link")))' "$1"; }
frames() { "$tb/measure" "$1" | awk '$1 == "frames" { print $2 }'; }
peak() { "$tb/measure" "$1" | awk '$1 == "peak" { print ($2 > $3) ? $2 : $3 }'; }
# field JSON KEY: a top-level string or number of a reply
field() { printf '%s' "$1" | sed -n "s/.*\"$2\":\"\{0,1\}\([^,\"}]*\)\"\{0,1\}[,}].*/\1/p" | head -1; }
saved() { printf '%s' "$1" | sed -n 's/^saved \(.*\) ([0-9:]*)$/\1/p'; }
fake() { # fake NAME ARGS...: a tonegen node, waited for
    local name=$1 log; shift
    log=$T/tone.$(echo "$name" | tr -c 'a-zA-Z0-9\n' _).log
    "$tb/tonegen" --name "$name" "$@" >"$log" 2>&1 &
    pids+=($!)
    wait_until 5 "grep -q ready '$log'" || { echo "e2e: ABORT: $name did not come up" >&2; cat "$log" >&2; exit 1; }
}

pipewire -c "$here/pipewire-test.conf" >"$T/pipewire.log" 2>&1 &
pids+=($!)
wait_until 5 '[ -S "$T/run/pipewire-0" ]' || { echo "e2e: ABORT: the private PipeWire did not start" >&2; cat "$T/pipewire.log" >&2; exit 1; }

fake test_mic --class Audio/Source --prop "node.description=Test Mic" --out MONO:440:0.20
fake "Chromium" --class Stream/Output/Audio --prop application.name=Chromium --prop application.process.binary=fakecall \
    --prop application.process.id=4242 --out FL:1000:0.10 --out FR:1500:0.10
fake "Chromium input" --class Stream/Input/Audio --prop "application.name=Chromium input" \
    --prop application.process.binary=fakecall --prop application.process.id=4242 --in MONO
fake music --class Stream/Output/Audio --prop application.name=Music --prop application.process.binary=fakemusic \
    --prop application.process.id=4343 --out FL:2500:0.10 --out FR:2500:0.10
fake loop --class Stream/Output/Audio --prop node.link-group=loop-1 --prop application.name=Loop --out FL:3500:0.20 --out FR:3500:0.20
fake ignoreme_monitor --class Stream/Output/Audio --prop application.name=Ignored --out FL:4500:0.20 --out FR:4500:0.20
fake own_player --class Stream/Output/Audio --prop application.name=Player --prop tapebox.ignore=true --out FL:5500:0.20 --out FR:5500:0.20
fake quiet_mic --class Audio/Source --prop "node.description=Quiet Mic" --out MONO:700:0.20
pw-link test_mic:capture_MONO "Chromium input:input_MONO" || { echo "e2e: ABORT: pw-link failed" >&2; exit 1; }

# ---- --help asks and never acts: no engine, no recording, no setting (`start --help` once recorded "--help")
helps() { # helps ARGS...: exit 0, the list of commands on stdout
    local out; out=$(t "$@" 2>/dev/null) && printf '%s' "$out" | grep -q '^usage: tapebox' && printf '%s' "$out" | grep -q 'tapebox start'
}
check help_start 'helps start --help && helps start -h && helps start "a name" --help'
check help_stop 'helps stop --help'
check help_set 'helps set --help && helps set mic.volume -3 --help && helps set mic.source -h'
check help_pin 'helps pin --help && helps pin fakecall -h && helps unpin --help'
check help_alone 'helps --help && helps -h && helps help && helps toggle --notify --help && helps info --help'
check help_did_nothing '[ ! -e "$T/tb/engine.sock" ] && [ -z "$(ls -A "$T/rec")" ] && [ ! -e "$T/settings.conf" ]'
check help_of_the_terminal_ui 'out=$(t ui --help) && printf "%s" "$out" | grep -q "^usage: tapebox-ui"'
[ -x "$tb/tapebox-scribe" ] && check help_of_the_transcriber 'out=$(t transcribe --name x mic-1 y --help) && printf "%s" "$out" | grep -q "^usage: tapebox transcribe" && [ ! -e x.transcript.json ]'

# ---- `tapebox` alone picks the window: a terminal gets tapebox-ui, a desktop tapebox-gui when installed, else the
# usage. Copies of the program with stub windows beside them or on PATH (only the stubs ever run).
S=$T/pick py=$(command -v python3)
mkdir -p "$S/alone" "$S/pair" "$S/both" "$S/uionly" "$S/none"
cp "$bin" "$S/alone/tapebox"; cp "$bin" "$S/pair/tapebox"
stub() { printf '#!/bin/sh\necho "%s $*"\n' "$2" >"$1"; chmod +x "$1"; }
stub "$S/both/tapebox-ui" UI; stub "$S/both/tapebox-gui" GUI; stub "$S/uionly/tapebox-ui" UI
stub "$S/pair/tapebox-ui" UI-BESIDE; stub "$S/pair/tapebox-gui" GUI-BESIDE
# pick DIR PATH VAR=VALUE...: the copy in DIR run alone, with no terminal, under that PATH and display
pick() { local d=$1 p=$2; shift 2; env -u WAYLAND_DISPLAY -u DISPLAY PATH="$p" "$@" "$S/$d/tapebox" </dev/null 2>&1; }
# in a pseudo-terminal (stdin from /dev/null here, so ours is never put in raw mode)
pick_tty() { local d=$1 p=$2; shift 2; env -u WAYLAND_DISPLAY -u DISPLAY PATH="$p" "$@" "$py" -I -c '
import os, pty, sys
sys.exit(os.waitstatus_to_exitcode(pty.spawn(sys.argv[1:])))' "$S/$d/tapebox" </dev/null 2>&1 | tr -d '\r'; }
check pick_gui_on_wayland '[ "$(pick alone "$S/both" WAYLAND_DISPLAY=wayland-test)" = "GUI " ]'
check pick_gui_on_x11 '[ "$(pick alone "$S/both" DISPLAY=:99)" = "GUI " ]'
check pick_gui_beside_first '[ "$(pick pair "$S/both" WAYLAND_DISPLAY=wayland-test)" = "GUI-BESIDE " ]'
check pick_ui_in_a_terminal '[ "$(pick_tty alone "$S/both" WAYLAND_DISPLAY=wayland-test)" = "UI " ]'
check pick_ui_in_a_terminal_beside '[ "$(pick_tty pair "$S/none")" = "UI-BESIDE " ]'
check pick_usage_without_display 'out=$(pick alone "$S/both"; echo "rc=$?") && printf "%s" "$out" | grep -q "^usage: tapebox" && printf "%s" "$out" | grep -qx "rc=2"'
check pick_usage_without_gui 'out=$(pick alone "$S/uionly" WAYLAND_DISPLAY=wayland-test; echo "rc=$?") && printf "%s" "$out" | grep -q "^usage: tapebox" && printf "%s" "$out" | grep -qx "rc=2"'
check gui_passes_its_arguments '[ "$(env PATH="$S/both" "$S/alone/tapebox" gui --theme ice </dev/null)" = "GUI --theme ice" ]'
check gui_missing_says_so 'out=$(env PATH="$S/uionly" "$S/alone/tapebox" gui 2>&1 </dev/null; echo "rc=$?") && printf "%s" "$out" | grep -q "no graphical window" && printf "%s" "$out" | grep -qx "rc=1"'
check ui_passes_through '[ "$(env PATH="$S/both" "$S/alone/tapebox" ui </dev/null)" = "UI " ]'

# ---- the engine starts on demand, and knows who is who
check idle_stop_without_engine '! t stop >/dev/null 2>&1 && [ ! -e "$T/tb/engine.sock" ]'
check set_starts_the_engine 't set mic.source test_mic && [ -S "$T/tb/engine.sock" ]'
check settings_file_written 'grep -qx "mic.source=test_mic" "$T/settings.conf"'
check start_help_with_an_engine_records_nothing 't start --help >/dev/null && [ "$(field "$(t status --json)" state)" = idle ] && [ -z "$(ls -A "$T/rec")" ]'
J=$(t status --json)
engine_pid=$(field "$J" pid)
check status_is_json_idle '[ "$(field "$J" state)" = idle ] && [ -n "$engine_pid" ]'
check mic_found 'wait_until 3 "t status --json | grep -q \"\\\"name\\\":\\\"test_mic\\\",\\\"label\\\":\\\"Test Mic\\\",\\\"present\\\":true\""'
check call_app_is_the_one_on_the_mic 'wait_until 3 "t status --json | grep -q \"\\\"id\\\":\\\"fakecall\\\",\\\"label\\\":\\\"Chromium\\\",\\\"channel\\\":\\\"call\\\",\\\"on_mic\\\":true\""'
check music_is_other 't status --json | grep -q "\"id\":\"fakemusic\",\"label\":\"Music\",\"channel\":\"other\",\"on_mic\":false"'
check loopback_not_listed '! t status --json | grep -q "\"label\":\"Loop\""'
check ignored_not_listed '! t status --json | grep -q "\"label\":\"Ignored\""'
check own_player_not_listed '! t status --json | grep -q "\"label\":\"Player\""'
check status_text_reads_well 't status | grep -q "^Call .*: Chromium$" && t status | grep -q "^Microphone .*: Test Mic$"'
check bad_setting_refused '! t set mic.volume loud 2>/dev/null && ! t set nonsense 1 2>/dev/null'

# ---- a first recording: the microphone and the call, not the music (other sounds start muted)
check start 't start | grep -q "^recording to $T/rec/Recording .*\.flac$"'
check second_start_refused '! t start 2>/dev/null'
sleep 2.5
check no_headset_stream_for_a_plain_mic '! wake_there'
OUT=$(t stop); F1=$(saved "$OUT")
check stop_names_the_file '[ -n "$F1" ] && [ -f "$F1" ]'
check length_is_the_time_recorded 'near "$(seconds "$F1")" 2.5 0.4'
check mic_on_both_sides 'near "$(tone "$F1" 440 L)" 0.20 0.02 && near "$(tone "$F1" 440 R)" 0.20 0.02'
check call_left_is_left 'near "$(tone "$F1" 1000 L)" 0.10 0.01 && below "$(tone "$F1" 1000 R)" 0.005'
check call_right_is_right 'near "$(tone "$F1" 1500 R)" 0.10 0.01 && below "$(tone "$F1" 1500 L)" 0.005'
check muted_other_sounds_are_out 'below "$(tone "$F1" 2500 L)" 0.005'
check loopback_is_out 'below "$(tone "$F1" 3500 L)" 0.005'
check ignored_is_out 'below "$(tone "$F1" 4500 L)" 0.005'
check stop_when_idle_fails '! t stop >/dev/null 2>&1'

# ---- the mixer: mute, fader, the other sounds let in
t set other.mute off >/dev/null; t set call.volume -6 >/dev/null; t set mic.mute on >/dev/null
t start >/dev/null; sleep 1.6; F2=$(saved "$(t stop)")
check muted_mic_is_out 'below "$(tone "$F2" 440 L)" 0.005'
check call_fader_minus_6 'near "$(tone "$F2" 1000 L)" 0.050 0.006'
check other_sounds_in 'near "$(tone "$F2" 2500 L)" 0.10 0.01'
check own_player_is_out 'below "$(tone "$F2" 5500 L)" 0.005'

# ---- a watcher gets levels (before the faders) and state events
t set mic.mute off >/dev/null
"$bin" watch >"$T/watch.log" 2>&1 &
WATCH=$!
pids+=($WATCH)
check watcher_gets_levels 'wait_until 4 "grep -q \"\\\"ev\\\":\\\"lv\\\"\" \"$T/watch.log\""'
sleep 0.6
LV=$(grep '"ev":"lv"' "$T/watch.log" | tail -1)
check mic_level_minus_14_dB 'near "$(printf "%s" "$LV" | sed -n "s/.*\"mic\":\[\([-0-9.]*\),.*/\1/p")" -14.0 0.6'
check call_level_minus_20_dB 'near "$(printf "%s" "$LV" | sed -n "s/.*\"call\":\[\([-0-9.]*\),.*/\1/p")" -20.0 0.6'
t set limiter off >/dev/null
check watcher_gets_state_events 'wait_until 3 "grep \"\\\"ev\\\":\\\"state\\\"\" \"$T/watch.log\" | tail -1 | grep -q \"\\\"limiter\\\":false\""'
t set limiter on >/dev/null

# ---- looking at the meters does not open a microphone: one that no app has open stays unplugged until a
# recording (or an app) opens it
mic_feeding() { t status --json | sed -n 's/.*"mic":{[^}]*"feeding":\([0-9]*\).*/\1/p'; }
mic_level() { grep '"ev":"lv"' "$T/watch.log" | tail -1 | sed -n 's/.*"mic":\[\([-0-9.]*\),.*/\1/p'; }
check watched_mic_in_use_is_plugged '[ "$(mic_feeding)" = 1 ]'
t set mic.source quiet_mic >/dev/null
check watched_mic_nobody_has_open_is_not 'wait_until 3 "[ \"\$(mic_feeding)\" = 0 ]"'
sleep 0.3
check its_meter_is_silent 'near "$(mic_level)" -120 0.1'
t start >/dev/null
check a_recording_opens_it 'wait_until 3 "[ \"\$(mic_feeding)\" = 1 ]"'
sleep 1.2; FQ=$(saved "$(t stop)")
check and_records_it 'near "$(tone "$FQ" 700 L 0.4:0.9)" 0.20 0.03'
check and_lets_go_of_it_after 'wait_until 3 "[ \"\$(mic_feeding)\" = 0 ]"'
pw-link quiet_mic:capture_MONO "Chromium input:input_MONO"
check an_app_on_it_plugs_it_in 'wait_until 3 "[ \"\$(mic_feeding)\" = 1 ]"'
sleep 0.3
check its_meter_moves_then 'near "$(mic_level)" -14.0 0.6'
pw-link -d quiet_mic:capture_MONO "Chromium input:input_MONO"
check the_app_gone_unplugs_it 'wait_until 3 "[ \"\$(mic_feeding)\" = 0 ]"'
t set mic.source test_mic >/dev/null
check back_to_the_mic_in_use 'wait_until 3 "[ \"\$(mic_feeding)\" = 1 ]"'

# ---- a Bluetooth headset's microphone (a bluez5.loopback source): while a recording has it plugged in, a
# capture stream of the engine's own sits on it (what makes the session manager switch the headset to its
# microphone profile). That stream is nobody: it never makes the meters plug the headset in.
fake bt_mic --class Audio/Source --prop "node.description=Headset Mic" --prop bluez5.loopback=true --out MONO:900:0.20
bt_pid=${pids[-1]}
t set mic.source bt_mic >/dev/null
check headset_watched_is_not_plugged 'wait_until 3 "[ \"\$(mic_feeding)\" = 0 ]"'
check headset_not_woken_by_meters '! wake_there'
t start >/dev/null
check headset_stream_while_recording 'wait_until 3 wake_there'
WP=$(wake_props)
check headset_stream_targets_the_headset 'printf "%s" "$WP" | grep -q "\"target.object\": \"bt_mic\"" && printf "%s" "$WP" | grep -q "\"tapebox.ignore\": true" && printf "%s" "$WP" | grep -q "\"media.class\": \"Stream/Input/Audio\""'
# no session manager here: its port configuration and link are made by hand, as it would make them
wake_node=$(pw-dump | python3 -c 'import json,sys; print(next(o["id"] for o in json.load(sys.stdin) if o["type"].endswith("Node") and o["info"]["props"].get("node.name") == "tapebox-mic-wake"))')
pw-cli set-param "$wake_node" PortConfig "{ direction=Input, mode=dsp, monitor=false, control=false, format={ mediaType=audio, mediaSubtype=raw, format=F32P, rate=48000, channels=1, position=[MONO] } }" >/dev/null 2>&1
check headset_stream_has_a_port 'wait_until 5 "pw-link -i | grep -q \"^tapebox-mic-wake:input_MONO\""'
pw-link bt_mic:capture_MONO tapebox-mic-wake:input_MONO
check headset_stream_linked_from_the_headset 'wait_until 3 "wake_fed_by bt_mic"'
sleep 1.0; FB=$(saved "$(t stop)")
check headset_recorded 'near "$(tone "$FB" 900 L 0.3:0.9)" 0.20 0.03'
check headset_stream_gone_after_stop 'wait_until 3 "! wake_there"'
check headset_let_go_of_with_the_stream_on_it 'wait_until 3 "[ \"\$(mic_feeding)\" = 0 ]"'
t start >/dev/null
check headset_stream_back_next_recording 'wait_until 3 wake_there'
t set mic.source test_mic >/dev/null
check headset_stream_gone_when_mic_changes 'wait_until 3 "! wake_there"'
t stop >/dev/null
kill $bt_pid; wait $bt_pid 2>/dev/null
check back_to_the_mic_in_use_again 'wait_until 3 "[ \"\$(mic_feeding)\" = 1 ]"'
kill $WATCH; wait $WATCH 2>/dev/null

# ---- the default microphone is the session's (the "default" metadata), and follows it
t set mic.source default >/dev/null
check no_default_known_no_mic 'wait_until 3 "t status --json | grep -q \"\\\"source\\\":\\\"default\\\",\\\"name\\\":\\\"\\\"\""'
pw-metadata -n default 0 default.audio.source '{ "name": "test_mic" }' Spa:String:JSON >/dev/null
check default_mic_from_the_session 'wait_until 3 "t status --json | grep -q \"\\\"source\\\":\\\"default\\\",\\\"name\\\":\\\"test_mic\\\",\\\"label\\\":\\\"Test Mic\\\",\\\"present\\\":true\""'
check default_marked_in_the_list 't status --json | grep -q "{\"name\":\"test_mic\",\"label\":\"Test Mic\",\"default\":true}"'
pw-metadata -n default 0 default.audio.source '{ "name": "quiet_mic" }' Spa:String:JSON >/dev/null
check default_mic_followed 'wait_until 3 "t status --json | grep -q \"\\\"name\\\":\\\"quiet_mic\\\",\\\"label\\\":\\\"Quiet Mic\\\"\""'
t start >/dev/null; sleep 1.0; FD=$(saved "$(t stop)")
check default_mic_recorded 'near "$(tone "$FD" 700 L 0.4:0.9)" 0.20 0.03 && below "$(tone "$FD" 440 L 0.4:0.9)" 0.01'
t set mic.source test_mic >/dev/null

# ---- one file per channel, WAV: the channels as they came in (before the faders)
t set stems on >/dev/null; t set format wav >/dev/null
OUT=$(t start "Family call"); check named_recording 'printf "%s" "$OUT" | grep -q "/Family call.wav$"'
sleep 1.6; F3=$(saved "$(t stop)")
B3=${F3%.wav}
check stems_written '[ -f "$B3 (Microphone).wav" ] && [ -f "$B3 (Call).wav" ] && [ -f "$B3 (Other sounds).wav" ]'
check stems_same_length '[ "$(frames "$F3")" = "$(frames "$B3 (Call).wav")" ] && [ "$(frames "$F3")" = "$(frames "$B3 (Microphone).wav")" ]'
check stems_lined_up_with_the_mix '"$tb/measure" --lag "$F3" "$B3 (Call).wav" | grep -qx "lag 0"'
check mic_stem_has_only_the_mic 'near "$(tone "$B3 (Microphone).wav" 440 L)" 0.20 0.02 && below "$(tone "$B3 (Microphone).wav" 1000 L)" 0.005'
check call_stem_before_the_fader 'near "$(tone "$B3 (Call).wav" 1000 L)" 0.10 0.01 && below "$(tone "$B3 (Call).wav" 440 L)" 0.005'
check other_stem 'near "$(tone "$B3 (Other sounds).wav" 2500 R)" 0.10 0.01'
OUT=$(t start "Family call"); sleep 0.4; F3b=$(saved "$(t stop)")
check same_name_gets_a_number '[ "$F3b" = "$T/rec/Family call (2).wav" ] && [ -f "$T/rec/Family call (2) (Call).wav" ]'
t set stems off >/dev/null; t set format flac >/dev/null; t set call.volume 0 >/dev/null

# ---- who is the call: automatic off, then an app pinned
t set call.auto off >/dev/null
check auto_off_moves_the_call_app 'wait_until 3 "t status --json | grep -q \"\\\"id\\\":\\\"fakecall\\\",\\\"label\\\":\\\"Chromium\\\",\\\"channel\\\":\\\"other\\\"\""'
t pin fakemusic >/dev/null
check pinned_app_is_the_call 'wait_until 3 "t status --json | grep -q \"\\\"id\\\":\\\"fakemusic\\\",\\\"label\\\":\\\"Music\\\",\\\"channel\\\":\\\"call\\\",\\\"on_mic\\\":false,\\\"pinned\\\":true\""'
t set other.mute on >/dev/null
t start >/dev/null; sleep 1.5; F4=$(saved "$(t stop)")
check pinned_app_recorded_unpinned_muted 'near "$(tone "$F4" 2500 L)" 0.10 0.01 && below "$(tone "$F4" 1000 L)" 0.005'
t unpin fakemusic >/dev/null; t set call.auto on >/dev/null
check unpin_and_auto_back 'wait_until 3 "t status --json | grep -q \"\\\"id\\\":\\\"fakecall\\\",\\\"label\\\":\\\"Chromium\\\",\\\"channel\\\":\\\"call\\\"\""'

# ---- the limiter: three times too loud stays under the ceiling, and is still loud
t set mic.volume 12 >/dev/null; t set master.volume 6 >/dev/null
t start >/dev/null; sleep 1.5; F5=$(saved "$(t stop)")
check limiter_holds_the_ceiling 'below "$(peak "$F5")" 0.8925 && below 0.80 "$(peak "$F5")"'
t set mic.volume 0 >/dev/null; t set master.volume 0 >/dev/null

# ---- pause: the paused time is not in the file
t start >/dev/null; sleep 1.0
check pause 't pause | grep -q paused && [ "$(field "$(t status --json)" state)" = paused ]'
sleep 1.2
check resume 't resume >/dev/null && [ "$(field "$(t status --json)" state)" = recording ]'
sleep 1.0; F6=$(saved "$(t stop)")
check paused_time_left_out 'near "$(seconds "$F6")" 2.0 0.45'

# ---- the sound system changes its rate: the recording goes on in a new file, and a pause is not taken for
# missing sound
t start "Rates" >/dev/null; sleep 1.0
pw-metadata -n settings 0 clock.force-rate 44100 >/dev/null
check new_rate_new_file 'wait_until 4 "t status --json | grep -q \"/Rates part 2.flac\""'
sleep 1.0; t stop >/dev/null
check first_part_at_the_old_rate 't info "$T/rec/Rates.flac" | grep -q "\"rate\":48000" && near "$(seconds "$T/rec/Rates.flac")" 1.0 0.45'
check second_part_at_the_new_rate 't info "$T/rec/Rates part 2.flac" | grep -q "\"rate\":44100" && near "$(tone "$T/rec/Rates part 2.flac" 440 L)" 0.20 0.03'
t start "Paused rates" >/dev/null; sleep 0.8; t pause >/dev/null
pw-metadata -n settings 0 clock.force-rate 48000 >/dev/null
sleep 2.0; t resume >/dev/null
check new_rate_after_a_pause 'wait_until 4 "t status --json | grep -q \"/Paused rates part 2.flac\""'
sleep 0.8; t stop >/dev/null
check the_pause_is_not_in_the_first_part 'near "$(seconds "$T/rec/Paused rates.flac")" 0.8 0.45'
# started before the engine knows the rate (the key, with no engine running): one file at the right rate
pw-metadata -n settings 0 clock.force-rate 44100 >/dev/null
t quit >/dev/null; wait_until 5 "dead $engine_pid"
OUT=$(t start "Cold"); engine_pid=$(field "$(t status --json)" pid)
sleep 1.2; t stop >/dev/null
check cold_start_one_file '[ -f "$T/rec/Cold.flac" ] && [ ! -e "$T/rec/Cold part 2.flac" ] && [ "$(ls "$T/rec" | grep -c "^Cold")" = 1 ]'
check cold_start_right_rate 't info "$T/rec/Cold.flac" | grep -q "\"rate\":44100" && near "$(tone "$T/rec/Cold.flac" 440 L)" 0.20 0.03'
pw-metadata -n settings 0 clock.force-rate 0 >/dev/null
wait_until 4 "[ \"\$(field \"\$(t status --json)\" rate)\" = 48000 ]"

# ---- an app that starts playing during the recording is plugged in
t set other.mute off >/dev/null
t start >/dev/null; sleep 1.0
fake late --class Stream/Output/Audio --prop application.name=Late --prop application.process.binary=late --out FL:3000:0.10 --out FR:3000:0.10
sleep 1.5; F7=$(saved "$(t stop)")
check late_app_recorded 'near "$(tone "$F7" 3000 L 0.65:0.95)" 0.10 0.015 && below "$(tone "$F7" 3000 L 0.05:0.30)" 0.01'
t set other.mute on >/dev/null

# ---- "write down each recording": the transcriber starts by itself after a recording (it has no
# models here, so it gives up at once and says so in its status file: what counts is that it ran)
check transcribe_setting 't set transcribe on >/dev/null && t set transcribe.language fr >/dev/null && [ "$(field "$(t status --json)" language)" = fr ]'
check transcribe_setting_refused '! t set transcribe.language "fr fr" 2>/dev/null'
live=$HOME/.cache/tapebox/live
# (a build without the transcriber has nothing to start, and makes no copy for it)
if [ -x "$tb/tapebox-scribe" ]; then
# the transcriber follows the recording while it is made: a 16 kHz mono copy of the microphone and of
# the others (s16le) grows in the live folder, still while paused
t start >/dev/null; t0=$(date +%s.%N); sleep 2.0
b=$(basename "$(field "$(t status --json)" file)"); b=${b%.*}
size_of() { stat -c %s "$1" 2>/dev/null || echo 0; }
s_mic=$(size_of "$live/$b.mic.raw"); el=$(awk -v a="$t0" -v b="$(date +%s.%N)" 'BEGIN { print b - a }')
check tap_files_grow 'near "$s_mic" "$(awk -v e="$el" "BEGIN { print 32000 * e }")" "$(awk -v e="$el" "BEGIN { print 8000 * e }")"'
check tap_mic_level 'near "$(python3 -I -c "import sys, array; a = array.array(\"h\", open(sys.argv[1], \"rb\").read()); print(max(map(abs, a)) / 32767 if a else 0)" "$live/$b.mic.raw")" 0.20 0.02'
# the copy does not take the disk: its length goes on, what is older than the kept second is freed
sleep 1.5
check tap_old_audio_freed 'awk -v used="$(( $(stat -c %b "$live/$b.mic.raw") * $(stat -c %B "$live/$b.mic.raw") ))" -v size="$(size_of "$live/$b.mic.raw")" "BEGIN { exit !(size > 96000 && used < size - 32000) }"'
# (what was queued before the pause reaches the file within the writer's 20 ms nap: let it land first)
t pause >/dev/null; sleep 0.2; s_paused=$(size_of "$live/$b.mic.raw"); sleep 1.2
check tap_still_while_paused '[ "$(size_of "$live/$b.mic.raw")" = "$s_paused" ] && [ "$s_paused" -gt 0 ]'
t resume >/dev/null
FT=$(saved "$(t stop)")
check transcriber_started_after_recording 'wait_until 10 "grep -qF -- \"$(basename "$FT")\" \"$T/tb/scribe.json\" 2>/dev/null"'
fi
t set transcribe off >/dev/null

# ---- live: the follower's lifecycle. A stub transcriber (TAPEBOX_SCRIBE) logs how it was called; as a
# follower it waits for the engine's .done (or for the test's word to stop) and then does what the real
# one does with the live files: removes them. It notes whether the tap files were still there when .done
# came (the engine must leave them to a living follower). It never outlives the test: it also leaves when
# the engine it follows is gone, when the scratch directory is, and after 60 s whatever happens.
t quit >/dev/null; wait_until 5 "dead $engine_pid"
mkdir -p "$T/stub" "$live"
cat >"$T/stub/tapebox-scribe" <<EOF
#!/bin/sh
echo "\$*" >>"$T/stub.log"
[ "\$1" = --follow ] || exit 0
base=\$(basename "\$2"); base=\${base%.*}
live="$live"
echo \$\$ >"$T/stub.pid.\$base"
n=0
while [ \$n -lt 600 ] && [ -d "$T" ]; do
    if [ -e "\$live/\$base.done" ]; then
        [ -e "\$live/\$base.mic.raw" ] && [ -e "\$live/\$base.them.raw" ] && : >"$T/stub.kept.\$base"
        cp "\$live/\$base.done" "$T/stub.done.\$base"
        for s in mic.raw them.raw done stopped transcript.live.json; do rm -f "\$live/\$base.\$s"; done
        exit 0
    fi
    if [ -e "$T/stub.stop.\$base" ]; then : >"\$live/\$base.stopped"; exit 0; fi
    kill -0 "\$4" 2>/dev/null || exit 0
    sleep 0.1; n=\$((n + 1))
done
EOF
chmod +x "$T/stub/tapebox-scribe"
# the same under another name: the engine knows its follower by PID, not by name
cp "$T/stub/tapebox-scribe" "$T/stub/other-scribe"
export TAPEBOX_SCRIBE=$T/stub/tapebox-scribe
t set transcribe on >/dev/null
engine_pid=$(field "$(t status --json)" pid)
# the stub's PID (0: it never ran); only a stub is ever signalled
stub_pid() { cat "$T/stub.pid.$1" 2>/dev/null || echo 0; }
no_live() { ! ls "$live" 2>/dev/null | grep -q "^$1\."; }
classic_lines() { grep -v -- '^--follow' "$T/stub.log" 2>/dev/null | grep -cF -- "$T/rec/$1.flac"; }
# the recording is at least that long (s): an "ok" needs 1 s
recorded() { awk -v s="$(field "$(t status --json)" seconds)" -v m="$1" 'BEGIN { exit !(s + 0 >= m) }'; }
# live_start NAME: a recording whose follower runs and that has at least 1.2 s in it
live_start() { t start "$1" >/dev/null; wait_until 5 "[ -s \"$T/stub.pid.$1\" ]"; wait_until 5 "recorded 1.2"; }
live_start "Live A"
check live_one_follower '[ "$(wc -l <"$T/stub.log")" = 1 ] && [ "$(cat "$T/stub.log")" = "--follow $T/rec/Live A.flac --engine-pid $engine_pid --language fr" ]'
t stop >/dev/null
check live_done_ok 'wait_until 3 "[ -e \"$T/stub.done.Live A\" ]" && grep -qE "^ok [0-9]+\.[0-9]{2}$" "$T/stub.done.Live A" && sleep 0.5 && ! grep -qv -- "^--follow" "$T/stub.log"'
check live_files_left_to_the_follower '[ -e "$T/stub.kept.Live A" ] && wait_until 2 "no_live \"Live A\""'
live_start "Live B"
sp=$(stub_pid "Live B"); [ "$(cat "/proc/$sp/comm" 2>/dev/null)" = tapebox-scribe ] && kill "$sp"; wait_until 3 "dead $sp"
t stop >/dev/null
check live_dead_follower_falls_back 'wait_until 3 "grep -qxF -- \"$T/rec/Live B.flac --language fr\" \"$T/stub.log\"" && no_live "Live B"'
live_start "Live C"
: >"$T/stub.stop.Live C"; wait_until 3 "dead $(stub_pid "Live C")"
t stop >/dev/null; sleep 1
check live_stopped_no_fallback '[ "$(classic_lines "Live C")" = 0 ] && no_live "Live C"'
t start "Live D" >/dev/null; t stop >/dev/null; sleep 3
check live_short_leaves_nothing 'no_live "Live D" && { [ ! -e "$T/stub.done.Live D" ] || [ "$(cat "$T/stub.done.Live D")" = skip ]; } && [ "$(classic_lines "Live D")" = 0 ]'
live_start "Live E"; t set transcribe off >/dev/null; t stop >/dev/null
check live_off_midway_skips 'wait_until 3 "[ -e \"$T/stub.done.Live E\" ]" && [ "$(cat "$T/stub.done.Live E")" = skip ] && [ "$(classic_lines "Live E")" = 0 ]'
# t on the row of the recording being made turns "transcribe" on while it is made (the UI sends exactly this):
# there is no live tap then, but the recording is written down at the end, once
t start "Live M" >/dev/null; wait_until 5 "recorded 1.2"; t set transcribe on >/dev/null; t stop >/dev/null
check live_on_midway_written_down_at_stop 'wait_until 3 "[ \"\$(classic_lines \"Live M\")\" = 1 ]" && ! grep -qF -- "--follow $T/rec/Live M.flac" "$T/stub.log" && no_live "Live M"'
live_start "Live F"; t quit force >/dev/null
check live_quit_force_marks_done 'wait_until 3 "[ -e \"$T/stub.done.Live F\" ]" && grep -q "^ok " "$T/stub.done.Live F"'
wait_until 5 "dead $engine_pid"
# a name whose live files are still there (an earlier follower reading them): this recording is not
# tapped (the files are left alone) and is written down at the end instead
printf keep >"$live/Live G.mic.raw"
t start "Live G" >/dev/null; engine_pid=$(field "$(t status --json)" pid); wait_until 5 "recorded 1.2"
check live_reused_name_left_alone '[ "$(cat "$live/Live G.mic.raw")" = keep ] && ! grep -qF -- "--follow $T/rec/Live G.flac" "$T/stub.log"'
t stop >/dev/null
check live_reused_name_written_down_after 'wait_until 3 "[ \"\$(classic_lines \"Live G\")\" = 1 ]" && [ "$(cat "$live/Live G.mic.raw")" = keep ]'
rm -f "$live/Live G.mic.raw"
live_start "Live R"
pw-metadata -n settings 0 clock.force-rate 44100 >/dev/null
wait_until 4 "t status --json | grep -q \"/Live R part 2.flac\""; wait_until 5 "recorded 1.2"; t stop >/dev/null
check live_rotation_one_follower_per_part 'wait_until 3 "[ -e \"$T/stub.done.Live R part 2\" ]" && [ "$(grep -cF -- "--follow $T/rec/Live R.flac " "$T/stub.log")" = 1 ] && [ "$(grep -cF -- "--follow $T/rec/Live R part 2.flac " "$T/stub.log")" = 1 ] && grep -q "^ok " "$T/stub.done.Live R" && grep -q "^ok " "$T/stub.done.Live R part 2"'
pw-metadata -n settings 0 clock.force-rate 0 >/dev/null
wait_until 4 "[ \"\$(field \"\$(t status --json)\" rate)\" = 48000 ]"
t quit >/dev/null; wait_until 5 "dead $engine_pid"
touch -d '2 days ago' "$live/old.mic.raw"; touch "$live/new.mic.raw"
export TAPEBOX_SCRIBE=$T/stub/other-scribe
t status >/dev/null; engine_pid=$(field "$(t status --json)" pid)
check live_sweep_at_start '[ ! -e "$live/old.mic.raw" ] && [ -e "$live/new.mic.raw" ]'
rm -f "$live/new.mic.raw"
live_start "Live H"; t stop >/dev/null
check live_follower_by_another_name 'wait_until 3 "[ -e \"$T/stub.done.Live H\" ]" && grep -q "^ok " "$T/stub.done.Live H" && [ -e "$T/stub.kept.Live H" ] && sleep 0.5 && [ "$(classic_lines "Live H")" = 0 ]'
# the engine's word cannot be written at first: the live folder, removed during the call (a cache
# cleaner), is made again and the word goes through
live_start "Live I"; rm -rf "$live"; t stop >/dev/null
check live_done_after_folder_removed 'wait_until 3 "[ -e \"$T/stub.done.Live I\" ]" && grep -q "^ok " "$T/stub.done.Live I" && [ "$(classic_lines "Live I")" = 0 ]'
# ...or not at all (a file where the folder was): the follower is told to stop, rather than wait for ever
# holding the transcription turn, and the recording is written down the classic way
live_start "Live J"; mv "$live" "$T/live.away"; : >"$live"; t stop >/dev/null
check live_done_unwritable_stops_follower 'wait_until 3 "dead $(stub_pid "Live J")" && wait_until 3 "[ \"\$(classic_lines \"Live J\")\" = 1 ]"'
rm -f "$live"; mv "$T/live.away" "$live"; rm -f "$live/Live J".*
unset TAPEBOX_SCRIBE
t set transcribe off >/dev/null
t quit >/dev/null; wait_until 5 "dead $engine_pid"
t status >/dev/null; engine_pid=$(field "$(t status --json)" pid)

# ---- toggle, the formats, the finished-file tools
check toggle_starts 't toggle | grep -q "^recording to" && [ "$(field "$(t status --json)" state)" = recording ]'
sleep 0.8
check toggle_stops 't toggle | grep -q "^saved " && [ "$(field "$(t status --json)" state)" = idle ]'
for fmt in opus mp3; do
    if t status --json | grep -q "\"formats\":\[[^]]*\"$fmt\""; then
        t set format $fmt >/dev/null; t start >/dev/null; sleep 1.2; FF=$(saved "$(t stop)")
        check ${fmt}_recording '[ "${FF##*.}" = '$fmt' ] && t info "$FF" | grep -q "\"ok\":true"'
        check ${fmt}_has_the_mic 'near "$(tone "$FF" 440 L)" 0.20 0.05'
    else
        echo "ok: ${fmt}_recording (skipped: this libsndfile cannot write it)"
    fi
done
t set format flac >/dev/null
check info 't info "$F1" | grep -q "\"ok\":true,\"seconds\":2\.[0-9]*,\"rate\":48000,\"channels\":2"'
check info_bad_file '! t info "$T/settings.conf" >/dev/null'
check peaks 't peaks "$F1" 10 | grep -q "\"peaks\":\[0\.[0-9]*,0\.[0-9]*,.*\]}$"'
check convert 't convert "$F1" "$T/rec/copy.wav" >/dev/null && near "$(tone "$T/rec/copy.wav" 440 L)" 0.20 0.02'
check convert_keeps_existing '! t convert "$F1" "$T/rec/copy.wav" 2>/dev/null'
check convert_bad_extension '! t convert "$F1" "$T/rec/copy.txt" 2>/dev/null'

# ---- asked to go while recording: the file is finished first
t start >/dev/null; sleep 1.0
FT=$(field "$(t status --json)" file)
kill -TERM "$engine_pid"
check engine_gone_on_term 'wait_until 5 "dead $engine_pid"'
check file_finished_on_term 'near "$(seconds "$FT")" 1.0 0.4 && near "$(tone "$FT" 440 L)" 0.20 0.03'
check socket_removed '[ ! -e "$T/tb/engine.sock" ]'

# ---- a line longer than any request is dropped whole: its tail is not taken for a request
t status >/dev/null
engine_pid=$(field "$(t status --json)" pid)
LONG=$(python3 - "$T/tb/engine.sock" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(5)
s.connect(sys.argv[1])
s.sendall(b"A" * 2047)
s.sendall(b"quit force\nping\n")
got = b""
while got.count(b"\n") < 2:
    part = s.recv(65536)
    if not part:
        break
    got += part
lines = got.decode().splitlines()
print(len(lines), '"ok":false' in lines[0] and "too long" in lines[0], len(lines) > 1 and '"msg":"pong"' in lines[1])
PY
)
check overlong_line_dropped_whole '[ "$LONG" = "2 True True" ] && kill -0 $engine_pid 2>/dev/null'

# ---- asked in the very moment an idle engine leaves: the answer still comes (from a new engine if need be)
late=0
for i in 1 2 3 4 5 6 7 8; do t status >/dev/null 2>&1 || late=$((late + 1)); sleep 0.$((69 + i % 3)); done
check a_request_as_the_engine_leaves '[ $late = 0 ]'

# ---- a quiet watcher (a status bar): state events only, plugs nothing in, does not keep the engine
t status >/dev/null
engine_pid=$(field "$(t status --json)" pid)
"$bin" watch quiet >"$T/quiet.out" 2>&1 &
quiet_pid=$!
pids+=($quiet_pid)
check quiet_watch_answered 'wait_until 5 "grep -q \"\\\"re\\\":\\\"watch\\\"\" $T/quiet.out"'
check quiet_watch_does_not_listen 'wait_until 3 "t status --json | grep -q \"\\\"listening\\\":false\""'
t start >/dev/null
check quiet_sees_recording 'wait_until 5 "grep -q \"\\\"state\\\":\\\"recording\\\"\" $T/quiet.out"'
sleep 0.5
t stop >/dev/null
check quiet_sees_idle 'wait_until 5 "grep -q \"\\\"ev\\\":\\\"state\\\",\\\"state\\\":\\\"idle\\\"\" $T/quiet.out || grep \"ev.:.state\" $T/quiet.out | tail -1 | grep -q idle"'
check quiet_gets_no_levels '! grep -q "\"ev\":\"lv\"" "$T/quiet.out" && grep -q "\"ev\":\"state\"" "$T/quiet.out"'
check engine_leaves_despite_quiet_watcher 'wait_until 5 "dead $engine_pid"'
check quiet_watcher_sees_eof 'wait_until 3 "dead $quiet_pid"'
kill $quiet_pid 2>/dev/null; wait $quiet_pid 2>/dev/null

# ---- the bar (a status bar module): never starts the engine, ticks while recording, survives the engine
lastclass() { sed -n 's/.*"class":"\([a-z]*\)".*/\1/p' "$T/bar.out" | tail -1; }
nrec() { grep -c '"class":"recording"' "$T/bar.out"; }
"$bin" bar >"$T/bar.out" 2>"$T/bar.err" & # not through t(): $! must be the program itself
bar_pid=$!
pids+=($bar_pid)
check bar_idle_without_engine 'wait_until 3 "[ \"\$(lastclass)\" = idle ]" && [ ! -S "$T/tb/engine.sock" ]'
t start >/dev/null
engine_pid=$(field "$(t status --json)" pid)
check bar_sees_recording 'wait_until 3 "[ \"\$(lastclass)\" = recording ]"'
sleep 2.2
check bar_ticks '[ "$(nrec)" -ge 2 ] && grep -q "\"text\":\"● 0:0[1-9]\"" "$T/bar.out"'
t stop >/dev/null
check bar_sees_stop 'wait_until 3 "[ \"\$(lastclass)\" = idle ]"'
t start >/dev/null
check bar_sees_second_recording 'wait_until 3 "[ \"\$(lastclass)\" = recording ]"'
kill -9 "$engine_pid" 2>/dev/null
check bar_idle_when_engine_killed 'wait_until 3 "[ \"\$(lastclass)\" = idle ]" && ! dead $bar_pid'
before=$(nrec)
t status >/dev/null
engine_pid=$(field "$(t status --json)" pid)
t start >/dev/null
check bar_reconnects 'wait_until 6 "[ \"\$(nrec)\" -gt $before ]"'
t stop >/dev/null
check bar_alive_to_the_end '! dead $bar_pid && [ ! -s "$T/bar.err" ]'
kill $bar_pid 2>/dev/null
check bar_exits_on_term 'wait_until 3 "dead $bar_pid"'
wait $bar_pid 2>/dev/null
check bar_did_not_keep_engine 'wait_until 5 "dead $engine_pid"'

# ---- the bar ends at once on SIGTERM whatever it is doing (no engine: it waits for the socket)
for i in 1 2 3 4 5 6 7 8; do
    "$bin" bar >"$T/bar$i.out" 2>&1 &
    bp=$!
    pids+=($bp)
    # a TERM sent while bash is still between fork and exec is swallowed by bash (its EXIT trap): wait until
    # the program runs (its signalfd exists), then send it at once
    wait_until 5 "ls -l /proc/$bp/fd 2>/dev/null | grep -q signalfd"
    [ $i -gt 4 ] && sleep 0.0$((i - 4))
    kill -TERM $bp
    check bar_term_$i 'wait_until 1 "dead $bp"'
    kill -9 $bp 2>/dev/null
    wait $bp 2>/dev/null
done

# ---- playback (src/play.c, driven by tests/playit.c the way the UI drives it): a recording played on a sink
# of its own, left out of recordings and of the app list, seekable, and bad files are a message
t start >/dev/null
fake play_sink --class Audio/Sink --prop tapebox.ignore=true --in FL --in FR
mkfifo "$T/play.in"
exec 9<>"$T/play.in"
"$tb/playit" "$F1" <&9 >"$T/play.log" 2>&1 &
play_pid=$!
pids+=($play_pid)
last_pos() { sed -n 's/^pos \([0-9.]*\) state .*/\1/p' "$T/play.log" | tail -1; }
last_state() { sed -n 's/^pos [0-9.]* state \(.*\)/\1/p' "$T/play.log" | tail -1; }
check play_loads 'wait_until 5 "grep -q \"^loaded 2\\.[0-9]*\" \"$T/play.log\""'
# no session manager here: what one does for a stream is done by hand: the node gets its ports (a port
# configuration in the file's format), then the links
check play_node_is_there 'wait_until 5 "pw-dump | grep -q \"\\\"node.name\\\": \\\"tapebox-play\\\"\""'
play_node=$(pw-dump | python3 -c 'import json,sys; print(next(o["id"] for o in json.load(sys.stdin) if o["type"].endswith("Node") and o["info"]["props"].get("node.name") == "tapebox-play"))')
rate=$("$tb/measure" "$F1" | awk '$1 == "frames" { print $4 }')
pw-cli set-param "$play_node" PortConfig "{ direction=Output, mode=dsp, monitor=false, control=false, format={ mediaType=audio, mediaSubtype=raw, format=F32P, rate=$rate, channels=2, position=[FL,FR] } }" >/dev/null 2>&1
check play_stream_has_ports 'wait_until 5 "pw-link -o | grep -q \"^tapebox-play:output_FL\""'
pw-link tapebox-play:output_FL play_sink:input_FL; pw-link tapebox-play:output_FR play_sink:input_FR
check play_position_runs 'wait_until 4 "near \"\$(last_pos)\" 0.5 0.45 && [ \"\$(last_pos)\" != 0.000 ]"'
P0=$(last_pos); sleep 0.7
check play_position_runs_in_real_time 'near "$(awk -v a="$(last_pos)" -v b="$P0" "BEGIN { print a - b }")" 0.7 0.2'
check play_state_playing '[ "$(last_state)" = playing ]'
check play_not_listed_as_app '! t status --json | grep -qi "\"label\":\"Tapebox\""'
echo "toggle" >&9
check play_pauses 'wait_until 3 "[ \"\$(last_state)\" = paused ]"'
P=$(last_pos); sleep 0.5
check play_paused_holds_position '[ "$(last_pos)" = "$P" ]'
echo "seek 1.5" >&9
check play_seek_while_paused 'wait_until 3 "near \"\$(last_pos)\" 1.5 0.05"'
echo "toggle" >&9
check play_resumes 'wait_until 3 "[ \"\$(last_state)\" = playing ]"'
check play_seek_position_holds 'wait_until 3 "awk -v p=\"\$(last_pos)\" \"BEGIN { exit !(p >= 1.5) }\""'
check play_ends_stopped_at_length 'wait_until 5 "[ \"\$(last_state)\" = stopped ]" && near "$(last_pos)" "$(seconds "$F1")" 0.1'
echo "seek 0.5" >&9
check play_seek_when_stopped 'wait_until 3 "near \"\$(last_pos)\" 0.5 0.05"'
# seeking over and over to just before the end while playing never ends the playback early: the file is
# 2.5 s, each seek leaves 0.6 s, the next one comes after 0.1 s
echo "toggle" >&9
check play_restarts_when_stopped 'wait_until 3 "[ \"\$(last_state)\" = playing ]"'
seeks_from=$(wc -l <"$T/play.log")
for i in $(seq 25); do echo "seek $(awk -v l="$(seconds "$F1")" 'BEGIN { print l - 0.6 }')" >&9; sleep 0.1; done
check play_seeks_near_end_never_end_early '! tail -n +$((seeks_from + 1)) "$T/play.log" | grep -q "state stopped"'
check play_still_playing_after_seeks '[ "$(last_state)" = playing ]'
echo "quit" >&9
check play_exits_on_quit 'wait_until 4 "dead $play_pid"'
wait $play_pid 2>/dev/null
exec 9>&-
check play_no_error_lines '! grep -q "^error" "$T/play.log"'
head -c 100 "$F1" >"$T/cut.flac"
: >"$T/empty.flac"
"$tb/playit" "$T/cut.flac" >"$T/cut.log" 2>&1 </dev/null; rc=$?
check play_truncated_is_a_message '[ $rc = 1 ] && grep -q "^error ." "$T/cut.log"'
"$tb/playit" "$T/empty.flac" >"$T/empty.log" 2>&1 </dev/null; rc=$?
check play_empty_is_a_message '[ $rc = 1 ] && grep -q "^error ." "$T/empty.log"'
check play_sanitizers_clean '! grep -q -E "AddressSanitizer|runtime error|LeakSanitizer" "$T/play.log" "$T/cut.log" "$T/empty.log"'
t stop >/dev/null

# ---- status: how far behind the live transcript is (a real transcriber process stands behind the file),
# only while the engine records (or holds paused) the recording it writes down
mkdir -p "$T/sleepstub"
# (a script, not a copy of sleep: where one program is all the coreutils, a copy under another name does not run)
printf '#!/bin/sh\nn=0\nwhile [ $n -lt 600 ]; do sleep 0.1; n=$((n + 1)); done\n' >"$T/sleepstub/tapebox-scribe"
chmod +x "$T/sleepstub/tapebox-scribe"
"$T/sleepstub/tapebox-scribe" & sleeper=$!
t start "Status L" >/dev/null
sfile=$(field "$(t status --json)" file)
scribe_json() { # scribe_json RECORDING MSG
    printf '{"pid":%s,"recording":"%s","state":"live","percent":0,"msg":"%s","seconds_done":10,"seconds_recorded":52.4}\n' "$sleeper" "$1" "$2" >"$T/tb/scribe.json"
}
scribe_json "$sfile" ""
check status_live_line 't status | grep -q "^writing down live: 42 s behind$"'
t pause >/dev/null
check status_live_line_paused 't status | grep -q "^writing down live: 42 s behind$"'
t resume >/dev/null
scribe_json "/x/another.flac" ""
check status_live_line_other_recording '! t status | grep -q "writing down live"'
scribe_json "$sfile" "no light model for the processor"
check status_live_waiting_says_why 't status | grep -q "^live transcript: no light model for the processor$" && ! t status | grep -q "writing down live"'
scribe_json "$sfile" ""
t stop >/dev/null
check status_live_line_gone_when_idle '! t status | grep -q "writing down live"'
t start "Status M" >/dev/null
scribe_json "$(field "$(t status --json)" file)" ""
kill "$sleeper"; wait "$sleeper" 2>/dev/null
check status_live_line_gone_with_process '! t status | grep -q "writing down live"'
t stop >/dev/null
rm -f "$T/tb/scribe.json"

# ---- nobody needs it: the engine leaves by itself
t status >/dev/null
engine_pid=$(field "$(t status --json)" pid)
check engine_leaves_when_idle 'wait_until 5 "dead $engine_pid"'
t start >/dev/null
engine_pid=$(field "$(t status --json)" pid)
sleep 1.5
check engine_stays_while_recording 'kill -0 $engine_pid 2>/dev/null'
t stop >/dev/null
check quit 't status >/dev/null && t quit >/dev/null && wait_until 5 "dead $engine_pid"'
engine_pid=

check no_sanitizer_report '! grep -q -E "AddressSanitizer|runtime error|LeakSanitizer" "$T/tb/engine.log" "$T"/tone.*.log'
if [ $fails -eq 0 ]; then echo "e2e: all ok"; else echo "e2e: $fails FAILED" >&2; echo "--- engine.log" >&2; tail -20 "$T/tb/engine.log" >&2; fi
exit $((fails > 0))
