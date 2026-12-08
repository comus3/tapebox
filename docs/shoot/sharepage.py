"""sharepage: the page `tapebox share` made, in Chromium, driven for docs/share.gif (docs/shoot/share.sh).
  python3 -I sharepage.py PAGE.html SCRATCH_DIR [SCALE]
Chromium runs with its profile in SCRATCH_DIR, no audio output (a fake one keeps the time going) and the
DevTools protocol over a pipe (no port is opened). A drawn pointer moves to Play, then to a later line of
the transcript, and clicks them as a person would (real mouse events through the protocol). The steps wait
on files in SCRATCH_DIR, so that the screen recording starts once the page is up:
  writes ready -> waits for go -> plays, jumps -> writes done -> waits for close -> quits Chromium."""
import fcntl
import json
import os
import subprocess
import sys
import time

PAGE, T = sys.argv[1], sys.argv[2]
SCALE = sys.argv[3] if len(sys.argv) > 3 else "1"   # the page's zoom: the player is a narrow column



def high(fd):
    """the descriptor moved above 9: the shell below puts Chromium's ends on 3 and 4, which must be free"""
    moved = fcntl.fcntl(fd, fcntl.F_DUPFD, 10)
    os.close(fd)
    return moved


r_in, w_in = map(high, os.pipe())     # Chromium reads its commands on fd 3
r_out, w_out = map(high, os.pipe())   # and writes its answers on fd 4
flags = ["--user-data-dir=" + os.path.join(T, "chromium"), "--no-first-run", "--no-default-browser-check",
         "--disable-audio-output", "--mute-audio", "--password-store=basic", "--ozone-platform=wayland",
         "--disable-features=Translate,MediaRouter", "--hide-scrollbars", "--force-device-scale-factor=" + SCALE,
         "--remote-debugging-pipe", "--app=file://" + PAGE]
browser = subprocess.Popen(["sh", "-c", f'exec chromium "$@" 3<&{r_in} 4>&{w_out} {r_in}<&- {w_out}>&-', "sh", *flags],
                           pass_fds=(r_in, w_out), stdin=subprocess.DEVNULL,
                           stdout=open(os.path.join(T, "chromium.log"), "wb"), stderr=subprocess.STDOUT)
os.close(r_in)
os.close(w_out)
send_f = os.fdopen(w_in, "wb", buffering=0)
recv_f = os.fdopen(r_out, "rb", buffering=0)
buf = b""
next_id = 0
session = None


def call(method, params=None, top=False):
    """one command, its answer (events that come before it are dropped)"""
    global buf, next_id
    next_id += 1
    msg = {"id": next_id, "method": method, "params": params or {}}
    if session and not top:
        msg["sessionId"] = session
    send_f.write(json.dumps(msg).encode() + b"\0")
    while True:
        while b"\0" not in buf:
            chunk = recv_f.read(65536)
            if not chunk:
                raise SystemExit("sharepage: Chromium went away")
            buf += chunk
        raw, buf = buf.split(b"\0", 1)
        reply = json.loads(raw)
        if reply.get("id") == next_id:
            if "error" in reply:
                raise SystemExit(f"sharepage: {method}: {reply['error']}")
            return reply.get("result", {})


def js(expr):
    return call("Runtime.evaluate", {"expression": expr, "returnByValue": True, "awaitPromise": True})["result"].get("value")


def wait_file(name, seconds=60.0):
    until = time.monotonic() + seconds
    while not os.path.exists(os.path.join(T, name)):
        if time.monotonic() > until:
            raise SystemExit(f"sharepage: nobody wrote {name}")
        time.sleep(0.05)


def page():
    until = time.monotonic() + 30
    while time.monotonic() < until:
        pages = [t for t in call("Target.getTargets", top=True)["targetInfos"] if t["type"] == "page"]
        if pages:
            return pages[0]["targetId"]
        time.sleep(0.2)
    raise SystemExit("sharepage: no page")


# a pointer drawn into the page (the compositor has none to show): it glides, and shrinks a little on a click
POINTER = """(() => {
  const p = document.createElement('div');
  p.id = 'demo-pointer';
  p.innerHTML = '<svg width="26" height="26" viewBox="0 0 24 24"><path d="M4 2.5v17.2l4.6-4.4 3 6.6 3.1-1.4-3-6.4h6.6z"' +
    ' fill="#fff" stroke="#1a1027" stroke-width="1.4" stroke-linejoin="round"/></svg>';
  Object.assign(p.style, {position: 'fixed', left: '0px', top: '0px', zIndex: 99999, pointerEvents: 'none',
    transition: 'transform 0.75s cubic-bezier(.4,0,.2,1)', filter: 'drop-shadow(0 2px 3px rgba(0,0,0,.5))',
    transform: 'translate(%dpx, %dpx)'});
  document.body.appendChild(p);
  return true;
})()"""


def centre(selector):
    return js(f"""(() => {{ const r = document.querySelector({json.dumps(selector)}).getBoundingClientRect();
        return [Math.round(r.left + Math.min(r.width / 2, 120)), Math.round(r.top + r.height / 2)]; }})()""")


def glide(x, y):
    js(f"document.getElementById('demo-pointer').style.transform = 'translate({x - 4}px, {y - 3}px)'")
    time.sleep(0.8)
    call("Input.dispatchMouseEvent", {"type": "mouseMoved", "x": x, "y": y})


def click(x, y):
    js("document.getElementById('demo-pointer').firstChild.style.transform = 'scale(0.85)'")
    call("Input.dispatchMouseEvent", {"type": "mousePressed", "x": x, "y": y, "button": "left", "clickCount": 1})
    time.sleep(0.12)
    call("Input.dispatchMouseEvent", {"type": "mouseReleased", "x": x, "y": y, "button": "left", "clickCount": 1})
    js("document.getElementById('demo-pointer').firstChild.style.transform = ''")


try:
    target = page()
    session = call("Target.attachToTarget", {"targetId": target, "flatten": True}, top=True)["sessionId"]
    until = time.monotonic() + 30
    while not js("document.readyState === 'complete' && document.getElementById('audio').readyState >= 1"):
        if time.monotonic() > until:
            raise SystemExit("sharepage: the page did not load its audio")
        time.sleep(0.2)
    w, h = js("[innerWidth, innerHeight]")
    js(POINTER % (w * 0.62, h * 0.55))
    time.sleep(0.5)
    open(os.path.join(T, "ready"), "w").close()
    wait_file("go")

    time.sleep(0.6)
    x, y = centre("#play")
    glide(x, y)
    click(x, y)                      # play: the line being said lights up, the list follows
    time.sleep(5.2)
    x, y = centre("#lines li:nth-child(7) .text")
    glide(x, y)
    click(x, y)                      # a later line: the audio jumps there
    time.sleep(4.0)
    x, y = centre("#play")
    glide(x, y)
    click(x, y)                      # pause
    time.sleep(0.4)
    js("document.getElementById('audio').currentTime = 0")
    glide(int(w * 0.62), int(h * 0.55))   # back where the loop starts
    time.sleep(0.3)
    open(os.path.join(T, "done"), "w").close()
    wait_file("close")
    call("Browser.close", top=True)
finally:
    try:
        browser.wait(10)
    except subprocess.TimeoutExpired:
        browser.terminate()          # (our own child only)
        browser.wait()
