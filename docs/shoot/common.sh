# Sourced by the shooting scripts (docs/shoot/*.sh): an isolated session to film tapebox in.
# Everything lives in one scratch directory: a private PipeWire (tests/pipewire-test.conf: no devices, no
# session manager), a headless labwc with its own Wayland socket, a private HOME / XDG dirs / engine, fake
# microphones and apps (tests/tonegen.c) that play the public-domain readings in tests/data. Nothing reaches
# the desktop, its sound, its engine or its files. The isolation is set up BEFORE any tapebox program runs.
#   docs/shoot/tui.sh (gui.sh, live.sh, share.sh): makes docs/tui.gif (...); needs labwc, wlr-randr, wtype,
#   swaybg, wf-recorder, ffmpeg, pipewire, and kitty (tui), PyGObject + GTK 4 (gui, live), chromium (share)
#   TAPEBOX_SHOOT_INST=DIR  an install-flat directory to use (else the package is built into the scratch dir)
#   TAPEBOX_SHOOT_HELPERS=DIR  the directory holding tonegen and splice (the sanitized test helpers)
#   SHOOT_KEEP=1  keep the scratch directory (and the raw video) for a look
set -u
export LC_ALL=C.UTF-8
shoot=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
pkg=$(cd "$shoot/../.." && pwd)
data=$pkg/tests/data
# the Whisper models, found the way tapebox finds them, before HOME moves: only read (live.sh links them)
models_src=${TAPEBOX_MODELS:-${XDG_DATA_HOME:-$HOME/.local/share}/tapebox/models}

T=$(mktemp -d -t tapebox-shoot.XXXXXX)
pids=()
x11_before=$(ls -A /tmp/.X11-unix 2>/dev/null)

# Only PIDs this shell started get a signal, and only while they are still its children. The engine and
# the transcriber detach: they get one only while their PID still names a tapebox program working here.
own_children() {
    local p q
    for p in "${pids[@]:-}"; do
        [ -n "$p" ] || continue
        for q in $(jobs -p); do [ "$q" = "$p" ] && echo "$p"; done
    done
}
detached_stop() {
    local p
    local run=${TAPEBOX_RUN_DIR:-$T/tb}
    [ -x "${TB:-}/tapebox" ] && [ -S "$run/engine.sock" ] && timeout 5 "$TB/tapebox" quit force >/dev/null 2>&1
    p=$(sed -n 's/^{"pid":\([0-9]*\),.*/\1/p' "$run/scribe.json" 2>/dev/null | head -1)
    if [ -n "$p" ] && [ "$(cat "/proc/$p/comm" 2>/dev/null)" = tapebox-scribe ] &&
        tr '\0' ' ' <"/proc/$p/cmdline" 2>/dev/null | grep -qF -- "$T/"; then
        kill "$p" 2>/dev/null
    fi
    if [ -n "${engine_pid:-}" ] && [ "$(cat "/proc/$engine_pid/comm" 2>/dev/null)" = tapebox ]; then
        kill "$engine_pid" 2>/dev/null
    fi
}
cleanup() {
    local p n=0 i
    detached_stop
    # newest first: the clients before the compositor and the sound server they use
    for ((i = ${#pids[@]} - 1; i >= 0; i--)); do
        for p in $(own_children); do [ "$p" = "${pids[i]}" ] && kill "$p" 2>/dev/null; done
    done
    while [ -n "$(own_children)" ] && [ $n -lt 30 ]; do sleep 0.1; n=$((n + 1)); done
    for p in $(own_children); do kill -KILL "$p" 2>/dev/null; done
    wait 2>/dev/null
    # labwc's Xwayland sockets, when it left any: only the ones that were not there before
    # (whose lock names a process that is gone: a live X server's are never touched)
    local lock owner
    for p in $(ls -A /tmp/.X11-unix 2>/dev/null); do
        case " $(echo $x11_before) " in *" $p "*) continue ;; esac
        n=${p#X}
        n=${n%_}
        lock=/tmp/.X$n-lock
        owner=$(tr -dc '0-9' <"$lock" 2>/dev/null)
        if [ -z "$owner" ] || [ ! -d "/proc/$owner" ]; then rm -f "/tmp/.X11-unix/$p" "$lock"; fi
    done
    if [ "${SHOOT_KEEP:-0}" = 1 ]; then echo "shoot: kept $T"; else rm -rf "$T"; fi
}
trap cleanup EXIT
trap 'exit 1' INT TERM

die() { echo "shoot: $*" >&2; exit 1; }
wait_until() { local i; for i in $(seq $(($1 * 20))); do eval "$2" && return 0; sleep 0.05; done; return 1; }

# ---- isolation first: nothing below may see the desktop's session
for v in PIPEWIRE_REMOTE PIPEWIRE_CONFIG_DIR PIPEWIRE_CONFIG_NAME DBUS_SESSION_BUS_ADDRESS WAYLAND_DISPLAY DISPLAY \
    HYPRLAND_INSTANCE_SIGNATURE SWAYSOCK XDG_SESSION_TYPE KITTY_LISTEN_ON KITTY_WINDOW_ID KITTY_PID TMUX; do unset $v; done
mkdir -m 700 "$T/run"
mkdir -p "$T/user/Recordings" "$T/config" "$T/cache" "$T/data" "$T/raw" "$T/tmp"
export XDG_RUNTIME_DIR=$T/run PIPEWIRE_RUNTIME_DIR=$T/run HOME=$T/user
export XDG_CONFIG_HOME=$T/config XDG_CACHE_HOME=$T/cache XDG_DATA_HOME=$T/data
# recordings in ~/Recordings: the windows show the folder as such (~ is the scratch HOME)
export TAPEBOX_RUN_DIR=$T/tb TAPEBOX_SETTINGS=$T/settings.conf TAPEBOX_DIR=$HOME/Recordings TAPEBOX_VOICES=$T/voices.json
export TAPEBOX_MODELS=$T/no-models TAPEBOX_SCRIBE_MEMORY=0 TAPEBOX_LINGER_MS=700
export TMPDIR=$T/tmp PULSE_SERVER=unix:$T/run/no-pulse ASAN_OPTIONS=detect_leaks=0 GSETTINGS_BACKEND=memory NO_AT_BRIDGE=1
[ "$XDG_RUNTIME_DIR" != "/run/user/$(id -u)" ] || die "the runtime directory is the user's own"
[ ! -e "$XDG_RUNTIME_DIR/pipewire-0" ] || die "a PipeWire socket is already in the scratch runtime dir"

# ---- the programs: given, or built into the scratch dir
if [ -n "${TAPEBOX_SHOOT_INST:-}" ]; then
    TB=$TAPEBOX_SHOOT_INST
    TH=${TAPEBOX_SHOOT_HELPERS:?TAPEBOX_SHOOT_HELPERS too (tonegen, splice)}
else
    echo "shoot: building into $T/build"
    { make -s -C "$pkg" -j4 BUILD="$T/build" all &&
        make -s -C "$pkg" -j4 BUILD="$T/build" "$T/build/san/tonegen" "$T/build/san/splice" &&
        make -s -C "$pkg" BUILD="$T/build" DEST="$T/inst" install-flat; } >"$T/build.log" 2>&1 ||
        { tail -20 "$T/build.log" >&2; die "the build failed"; }
    TB=$T/inst TH=$T/build/san
fi
tb() { "$TB/tapebox" "$@"; }

# ---- the sound server and the fake sources
start_pipewire() {
    pipewire -c "$pkg/tests/pipewire-test.conf" >"$T/pipewire.log" 2>&1 &
    pids+=($!)
    wait_until 5 '[ -S "$T/run/pipewire-0" ]' || die "the private PipeWire did not start"
}
# fake NAME ARGS...: a tonegen node (tests/tonegen.c), waited for
fake() {
    local name=$1 log=$T/tone.$RANDOM.log
    shift
    "$TH/tonegen" --name "$name" "$@" >"$log" 2>&1 &
    pids+=($!)
    wait_until 5 "grep -q ready '$log'" || die "$name did not come up"
}
# speech OUT.wav FILE...: the readings one after the other, as tonegen plays them (48 kHz mono)
speech() {
    local out=$1
    shift
    local args=() i=0 f
    for f in "$@"; do args+=(-i "$f"); i=$((i + 1)); done
    ffmpeg -loglevel error -y "${args[@]}" -filter_complex "concat=n=$i:v=0:a=1" -ar 48000 -ac 1 "$out" ||
        die "the speech could not be made"
}
# call MIC.wav [CALL.wav]: a microphone saying one reading and, with a second one, a call app (a browser
# that plays the other voice and listens to the microphone, so the engine counts it as the call)
call() {
    fake test_mic --class Audio/Source --prop "node.description=Microphone" --play "MONO:$1"
    [ -n "${2:-}" ] || return 0
    fake Chromium --class Stream/Output/Audio --prop application.name=Chromium --prop application.process.binary=chromium \
        --prop application.process.id=4242 --play "FL:$2" --play "FR:$2"
    fake "Chromium input" --class Stream/Input/Audio --prop "application.name=Chromium input" \
        --prop application.process.binary=chromium --prop application.process.id=4242 --in MONO
    pw-link test_mic:capture_MONO "Chromium input:input_MONO" || die "pw-link failed"
}
# earlier NAME: a recording made before, with its transcript (the synthetic demo meeting in tests/data)
earlier() {
    cp "$data/demo.opus" "$TAPEBOX_DIR/$1.opus"
    sed "s/^\"recording\":\"demo.opus\",\$/\"recording\":\"$1.opus\",/" "$data/demo.transcript.json" \
        >"$TAPEBOX_DIR/$1.transcript.json"
}
# track OUT.wav [--floor] AT@FILE@FROM@TO...: pieces of the readings (FROM..TO seconds of FILE) placed AT
# seconds in one 48 kHz mono file: a conversation in turns rather than two readings over each other.
# --floor: a quiet hiss under it, as a real microphone has (around -50 dBFS: a microphone that is silent
# for 5 s is called deaf by the windows)
track() {
    local out=$1 args=() fl="" mix="" n=0 spec at file from to
    shift
    if [ "${1:-}" = --floor ]; then
        shift
        args+=(-f lavfi -t 40 -i "anoisesrc=color=pink:amplitude=0.004:sample_rate=48000")
        fl+="[0:a]anull[a0];"
        mix+="[a0]"
        n=1
    fi
    for spec in "$@"; do
        IFS=@ read -r at file from to <<<"$spec"
        args+=(-i "$file")
        fl+="[$n:a]atrim=$from:$to,asetpts=PTS-STARTPTS,adelay=${at}s:all=1[a$n];"
        mix+="[a$n]"
        n=$((n + 1))
    done
    ffmpeg -loglevel error -y "${args[@]}" -filter_complex "${fl}${mix}amix=inputs=$n:normalize=0:duration=longest" \
        -ar 48000 -ac 1 "$out" || die "the track could not be made"
}
engine_up() {
    tb set mic.source test_mic >/dev/null || die "the engine did not start"
    engine_pid=$(tb status --json | sed -n 's/.*"pid":\([0-9]*\).*/\1/p' | head -1)
}

# ---- the display: labwc on wlroots' headless backend, one output of W x H, a quiet gradient behind.
# start_display W H [free]: windows open maximized, or (free) where `wm place` puts them.
start_display() {
    local w=$1 h=$2 rule='<action name="Maximize"/>'
    [ "${3:-}" = free ] && rule=''
    mkdir -p "$T/labwc"
    cat >"$T/labwc/rc.xml" <<EOF
<?xml version="1.0"?>
<labwc_config>
  <core><gap>0</gap></core>
  <theme><cornerRadius>0</cornerRadius><dropShadows>no</dropShadows></theme>
  <keyboard>
    <keybind key="W-F12"><action name="HideCursor"/></keybind>
    <keybind key="W-F11"><action name="MoveTo" x="0" y="0"/><action name="ResizeTo" width="$w" height="$h"/></keybind>
    <keybind key="W-F10"><action name="ResizeRelative" right="-${RESIZE_STEP:-40}"/></keybind>
    <keybind key="W-F9"><action name="ResizeRelative" right="${RESIZE_STEP:-40}"/></keybind>
  </keyboard>
  <windowRules>
    <windowRule identifier="*" serverDecoration="no">$rule</windowRule>
  </windowRules>
</labwc_config>
EOF
    : >"$T/labwc/autostart"
    WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1 WLR_LIBINPUT_NO_DEVICES=1 \
        labwc -C "$T/labwc" >"$T/labwc.log" 2>&1 &
    pids+=($!)
    wait_until 10 '[ -S "$T/run/wayland-0" ]' || die "labwc did not start"
    export WAYLAND_DISPLAY=wayland-0 GDK_BACKEND=wayland
    unset DISPLAY
    wlr-randr --output HEADLESS-1 --custom-mode "${w}x$h" || die "the output could not be sized"
    ffmpeg -loglevel error -y -f lavfi -i "gradients=s=${w}x$h:c0=0x120a24:c1=0x2b1650:c2=0x0b1a33:n=3:type=radial:x0=$((w / 4)):y0=0:x1=$w:y1=$h" \
        -frames:v 1 "$T/bg.png" || die "no background"
    # no pointer here, but labwc still draws its cursor: hidden (until a pointer moves, which nothing does)
    wtype -M logo -k F12 -m logo || die "wtype could not reach the compositor"
    swaybg -o HEADLESS-1 -i "$T/bg.png" -m fill >"$T/swaybg.log" 2>&1 &
    pids+=($!)
}
# wm place: the focused window at 0,0 over the whole output; wm shrink / grow: RESIZE_STEP px narrower / wider (labwc's
# actions, bound in rc.xml above, keyed in through the virtual keyboard)
wm() {
    case $1 in
    place) wtype -M logo -k F11 -m logo ;;
    shrink) wtype -M logo -k F10 -m logo ;;
    grow) wtype -M logo -k F9 -m logo ;;
    esac
}
# rec_start NAME / rec_stop: the screen, at a constant 30 frames a second, into $T/raw/NAME.mkv
rec_start() {
    wf-recorder -o HEADLESS-1 -r 30 -D -c libx264rgb -p crf=0 -p preset=ultrafast -f "$T/raw/$1.mkv" >"$T/wfr.log" 2>&1 &
    rec_pid=$!
    pids+=($rec_pid)
    wait_until 5 'grep -qi "recording\|frame" "$T/wfr.log" || [ -s "$T/raw/$1.mkv" ]' || true
}
rec_stop() {
    kill -INT "$rec_pid" 2>/dev/null
    wait "$rec_pid" 2>/dev/null
}
# gif IN OUT FILTERS [COLORS] [BAYER_SCALE]: the palette made from the whole clip (stats_mode=diff), ordered
# dither (fewer colours and a coarser dither make a busy clip smaller)
gif() {
    ffmpeg -loglevel error -y -i "$1" -filter_complex \
        "[0:v]$3,split[a][b];[a]palettegen=stats_mode=diff:max_colors=${4:-256}[p];[b][p]paletteuse=dither=bayer:bayer_scale=${5:-3}:diff_mode=rectangle" \
        -loop 0 "$2" || die "the gif could not be made"
    echo "shoot: $2 $(du -h "$2" | cut -f1)"
}
