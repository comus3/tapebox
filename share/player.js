// The Tapebox page's player: the audio, its waveform and the transcript kept in step. Hand-written, no
// libraries, nothing fetched. Data comes from the JSON block (tb-data) and only ever goes into the page
// through textContent, so a name or a line of the transcript can never become markup.
"use strict";

// 62.5 -> "1:02", 3723 -> "1:02:03"
function tbClock(sec) {
    sec = Math.max(0, Math.floor(Number(sec) || 0));
    const h = Math.floor(sec / 3600), m = Math.floor(sec / 60) % 60, s = sec % 60;
    const ss = String(s).padStart(2, "0");
    return h > 0 ? h + ":" + String(m).padStart(2, "0") + ":" + ss : m + ":" + ss;
}

// The line being spoken at t: of the lines that have started, the most recent one still running; -1 between
// lines. Voices overlap (a call and the microphone): a short interjection wins while it lasts, then the
// longer line under it is found again. A line without length lasts until the next one starts. Sorted by start.
const tbLongest = new WeakMap();
function tbEnd(lines, i) {
    const l = lines[i], next = lines[i + 1];
    return l.e > l.s ? l.e : next ? next.s : l.s + 1;
}
function tbActive(lines, t) {
    let lo = 0, hi = lines.length - 1, at = -1;
    while (lo <= hi) {
        const mid = (lo + hi) >> 1;
        if (lines[mid].s <= t) { at = mid; lo = mid + 1; } else { hi = mid - 1; }
    }
    let longest = tbLongest.get(lines);
    if (longest === undefined) {
        longest = 0;
        for (let i = 0; i < lines.length; i++) longest = Math.max(longest, tbEnd(lines, i) - lines[i].s);
        tbLongest.set(lines, longest);
    }
    // only lines that started less than the longest line's length ago can still be running
    for (let j = at; j >= 0 && lines[j].s > t - longest - 1e-9; j--) if (t < tbEnd(lines, j)) return j;
    return -1;
}

// the page's audio, base64 in a script block (not a data URL: browsers cap their length), as bytes; in
// slices so that an hour of audio never needs a second copy of the whole text
function tbDecode(b64) {
    const text = String(b64).replace(/\s+/g, ""), step = 4 * 65536, out = new Uint8Array(Math.floor((text.length * 3) / 4));
    let n = 0;
    for (let i = 0; i < text.length; i += step) {
        const bin = atob(text.slice(i, i + step));
        for (let k = 0; k < bin.length; k++) out[n++] = bin.charCodeAt(k);
    }
    return out.subarray(0, n);
}

// "ca" finds "Ça va": no case, no accents
function tbFold(s) {
    return String(s || "").normalize("NFD").replace(/\p{M}/gu, "").toLowerCase();
}

function tbMatch(line, speakers, q) {
    const want = tbFold(q).trim();
    if (!want) return true;
    const who = speakers[line.k];
    return tbFold(line.t).includes(want) || (who !== undefined && tbFold(who.name).includes(want));
}

function tbPlayer() {
    const $ = (id) => document.getElementById(id);
    const data = JSON.parse($("tb-data").textContent);
    const lines = data.lines || [], speakers = data.speakers || [], colors = data.colors || [];
    const audio = $("audio"), play = $("play"), seek = $("seek"), q = $("q"), list = $("lines");
    const wave = $("wave"), cursor = $("cursor"), clip = $("tb-played-rect");
    const svg = wave.querySelector("svg"), bars = svg && svg.querySelector(".wave-base");
    const nbars = svg ? svg.viewBox.baseVal.width : 0;
    const color = (k) => colors[((k % colors.length) + colors.length) % colors.length] || "#be78ff";
    const el = (tag, cls, text) => {
        const e = document.createElement(tag);
        if (cls) e.className = cls;
        if (text !== undefined) e.textContent = text;
        return e;
    };

    // the played part: a copy of the bars in the gradient, clipped to the time played
    if (bars) {
        const played = bars.cloneNode(false);
        played.setAttribute("class", "wave-played");
        played.setAttribute("clip-path", "url(#tb-played)");
        svg.appendChild(played);
    }

    const length = () => (isFinite(audio.duration) && audio.duration > 0 ? audio.duration : data.seconds || 0);

    // the header: date, length, language
    $("meta").textContent = [data.date, tbClock(data.seconds), data.language].filter(Boolean).join("  ·  ");
    seek.max = String(data.seconds || 1);

    const mime = audio.getAttribute("data-mime") || "";
    const cannot = () => {
        $("format").textContent = mime.indexOf("opus") >= 0 ? "Ogg Opus" : "MP3";
        $("nocodec").hidden = false;
    };
    if (mime && audio.canPlayType(mime) === "") cannot();
    audio.addEventListener("error", cannot);
    const block = $("tb-audio");
    audio.src = URL.createObjectURL(new Blob([tbDecode(block.textContent)], { type: mime }));
    block.textContent = ""; // the text is not needed twice

    // the transcript: one row per line, a chip per speaker who says something
    const rows = [];
    let only = -1; // the speaker chosen with a chip, -1: everybody
    if (lines.length) {
        $("tcard").hidden = false;
        const used = new Set(lines.map((l) => l.k));
        speakers.forEach((s, k) => {
            if (!used.has(k)) return;
            const chip = el("button", "chip", s.name);
            chip.type = "button";
            chip.style.setProperty("--c", color(k));
            chip.title = "Show what " + s.name + " says";
            chip.dataset.k = String(k);
            chip.setAttribute("aria-pressed", "false");
            chip.addEventListener("click", () => {
                only = only === k ? -1 : k;
                filter();
            });
            $("legend").appendChild(chip);
        });
        // the names' column is as wide as the longest name that speaks (within reason)
        const longest = Math.max(4, ...[...used].map((k) => (speakers[k] ? speakers[k].name.length : 0)));
        list.style.setProperty("--who", Math.min(longest, 16) + 1 + "ch");
        lines.forEach((l, i) => {
            const li = el("li", "line");
            li.style.setProperty("--c", color(l.k));
            const b = el("button", "row");
            b.type = "button";
            b.appendChild(el("span", "at", tbClock(l.s)));
            b.appendChild(el("span", "who", speakers[l.k] ? speakers[l.k].name : ""));
            b.appendChild(el("span", "text", l.t));
            b.addEventListener("click", () => { jump(l.s); if (audio.paused) toggle(); });
            li.appendChild(b);
            list.appendChild(li);
            rows[i] = li;
        });
    } else {
        $("none").hidden = false;
    }

    // the list follows the voice, unless the reader has just scrolled it themselves
    let active = -1, handScroll = 0;
    const hands = () => { handScroll = Date.now(); };
    list.addEventListener("wheel", hands, { passive: true });
    list.addEventListener("touchmove", hands, { passive: true });
    const calm = window.matchMedia("(prefers-reduced-motion: reduce)");

    function mark(t) {
        const i = tbActive(lines, t);
        if (i === active) return;
        if (active >= 0 && rows[active]) {
            rows[active].classList.remove("on");
            rows[active].firstChild.removeAttribute("aria-current");
        }
        active = i;
        const who = i >= 0 ? speakers[lines[i].k] : undefined;
        $("who").textContent = who ? who.name : "";
        $("who").style.setProperty("--c", i >= 0 ? color(lines[i].k) : "transparent");
        if (i < 0 || !rows[i]) return;
        rows[i].classList.add("on");
        rows[i].firstChild.setAttribute("aria-current", "true");
        if (!rows[i].hidden && Date.now() - handScroll > 4000) follow(rows[i]);
    }

    // scrollIntoView({block: "nearest"}), but only inside the list: the page itself (and the player on a
    // phone) never moves under the reader's thumb
    function follow(row) {
        const lr = list.getBoundingClientRect(), rr = row.getBoundingClientRect(), pad = 8;
        let by = 0;
        if (rr.top < lr.top + pad) by = rr.top - lr.top - pad;
        else if (rr.bottom > lr.bottom - pad) by = Math.min(rr.bottom - lr.bottom + pad, rr.top - lr.top - pad);
        if (by) list.scrollBy({ top: by, behavior: calm.matches ? "auto" : "smooth" });
    }

    let dragging = false;
    function draw() {
        const t = audio.currentTime, len = length(), f = len > 0 ? Math.min(1, t / len) : 0;
        if (clip) clip.setAttribute("width", String(f * nbars));
        cursor.style.left = f * 100 + "%";
        if (!dragging) seek.value = String(t);
        seek.setAttribute("aria-valuetext", tbClock(t) + " of " + tbClock(len));
        seek.style.setProperty("--f", f * 100 + "%");
        $("time").textContent = tbClock(t) + " / " + tbClock(len);
        mark(t);
    }

    let frame = 0;
    function tick() {
        draw();
        frame = audio.paused ? 0 : requestAnimationFrame(tick);
    }
    function jump(t) {
        audio.currentTime = Math.max(0, Math.min(length(), t));
        draw();
    }
    function toggle() {
        if (audio.paused) {
            const p = audio.play();
            if (p && p.catch) p.catch((e) => { if (e && e.name === "NotSupportedError") cannot(); });
        } else {
            audio.pause();
        }
    }
    function playing() {
        const on = !audio.paused;
        document.body.classList.toggle("playing", on);
        play.setAttribute("aria-label", on ? "Pause" : "Play");
        if (on && !frame) frame = requestAnimationFrame(tick);
        draw();
    }

    play.addEventListener("click", toggle);
    ["play", "pause", "ended"].forEach((e) => audio.addEventListener(e, playing));
    ["loadedmetadata", "durationchange", "seeked", "timeupdate"].forEach((e) => audio.addEventListener(e, draw));
    seek.addEventListener("input", () => { dragging = true; jump(Number(seek.value)); });
    seek.addEventListener("change", () => { dragging = false; });

    // the waveform is a seek bar too: tap or drag along it
    function waveAt(ev) {
        const r = wave.getBoundingClientRect();
        if (r.width > 0) jump(((ev.clientX - r.left) / r.width) * length());
    }
    wave.addEventListener("pointerdown", (ev) => {
        wave.setPointerCapture(ev.pointerId);
        waveAt(ev);
        wave.classList.add("drag");
    });
    wave.addEventListener("pointermove", (ev) => { if (wave.hasPointerCapture(ev.pointerId)) waveAt(ev); });
    const release = () => wave.classList.remove("drag");
    wave.addEventListener("pointerup", release);
    wave.addEventListener("pointercancel", release);

    // search: rows that do not match are hidden, the count says how many are left
    function filter() {
        const text = q.value, any = text.trim() !== "" || only >= 0;
        let shown = 0;
        lines.forEach((l, i) => {
            const ok = (only < 0 || l.k === only) && tbMatch(l, speakers, text);
            rows[i].hidden = !ok;
            if (ok) shown++;
        });
        $("count").textContent = any ? shown + " of " + lines.length + " lines" : "";
        $("legend").querySelectorAll(".chip").forEach((c) => {
            const on = Number(c.dataset.k) === only;
            c.classList.toggle("on", on);
            c.setAttribute("aria-pressed", on ? "true" : "false");
        });
    }
    q.addEventListener("input", filter);

    document.addEventListener("keydown", (ev) => {
        if (ev.ctrlKey || ev.metaKey || ev.altKey) return;
        const typing = ev.target === q;
        if (typing) {
            if (ev.key === "Escape") { q.value = ""; filter(); q.blur(); }
            return;
        }
        if (ev.key === " " || ev.key === "Spacebar") {
            ev.preventDefault();
            toggle();
        } else if (ev.key === "ArrowLeft" || ev.key === "ArrowRight") {
            ev.preventDefault();
            jump(audio.currentTime + (ev.key === "ArrowLeft" ? -5 : 5));
        } else if (ev.key === "/") {
            ev.preventDefault();
            q.focus();
            q.select();
        }
    });

    // a focused button would also click on the Space that plays and pauses
    document.addEventListener("keyup", (ev) => { if (ev.key === " " && ev.target !== q) ev.preventDefault(); });

    draw();
}

if (typeof document !== "undefined") {
    if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", tbPlayer);
    else tbPlayer();
}

if (typeof module === "object") module.exports = { tbClock, tbActive, tbMatch, tbDecode };
