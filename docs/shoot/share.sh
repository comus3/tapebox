#!/bin/bash
# docs/share.gif: `tapebox share` on the demo meeting (tests/data/demo.opus and its transcript: synthetic
# voices, made-up people), the page it makes opened in Chromium in the isolated session of common.sh, and
# driven by sharepage.py: Play, the transcript following the voice, a click on a later line jumping there.
# No sound server is needed: share only reads files, and Chromium plays to a fake output.
source "$(dirname "$0")/common.sh"
command -v chromium >/dev/null || die "chromium is not installed"

earlier "Release sync"   # the audio and its transcript side by side, as share expects them
tb share "$TAPEBOX_DIR/Release sync.opus" --html >"$T/share.out" || die "share failed"
html=$(sed -n 's/^made \(.*\.html\)$/\1/p' "$T/share.out" | head -1)
[ -f "$html" ] || die "no page in: $(cat "$T/share.out")"

start_display 1080 1240
python3 -I "$shoot/sharepage.py" "$html" "$T" 1.25 >"$T/sharepage.log" 2>&1 &
pids+=($!)
driver=$!
wait_until 40 '[ -e "$T/ready" ]' || { cat "$T/sharepage.log" >&2; die "the page did not come up"; }
rec_start share
touch "$T/go"
wait_until 60 '[ -e "$T/done" ]' || { cat "$T/sharepage.log" >&2; die "the page was not driven to the end"; }
rec_stop
touch "$T/close"
wait "$driver" || die "sharepage failed: $(tail -3 "$T/sharepage.log")"

gif "$T/raw/share.mkv" "$pkg/docs/share.gif" "trim=start=0.2,setpts=PTS-STARTPTS,fps=15"
