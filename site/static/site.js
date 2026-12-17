// The site's script: three small comforts, and the pages read the same without it.
//  - the demo loads into its frame on the home page only when somebody asks for it
//  - the clips play while they are on screen (and not at all for people who asked for less motion)
//  - a Copy button on each block of commands
"use strict";

for (const load of document.querySelectorAll(".frame .load")) {
    load.addEventListener("click", (ev) => {
        ev.preventDefault();
        const view = load.parentElement, frame = document.createElement("iframe");
        frame.src = load.getAttribute("href");
        frame.title = "The demo: a page made by tapebox share";
        frame.addEventListener("load", () => { view.querySelector("picture").remove(); });
        load.remove();
        view.append(frame);
        view.closest(".frame").classList.add("live");
        frame.focus();
    });
}

const calm = matchMedia("(prefers-reduced-motion: reduce)").matches;
const clips = document.querySelectorAll("video[data-loop]");
if (clips.length && !calm && "IntersectionObserver" in window) {
    const seen = new IntersectionObserver((entries) => {
        for (const e of entries) {
            const v = e.target;
            if (e.isIntersecting) {
                v.removeAttribute("controls");
                v.play().catch(() => { v.setAttribute("controls", ""); });
            } else {
                v.pause();
            }
        }
    }, { threshold: 0.35 });
    for (const v of clips) seen.observe(v);
}

if (navigator.clipboard) {
    for (const pre of document.querySelectorAll("pre:not(.out)")) {
        const box = document.createElement("div"), button = document.createElement("button");
        box.className = "codebox";
        pre.replaceWith(box);
        button.type = "button";
        button.className = "copy";
        button.textContent = "Copy";
        button.addEventListener("click", () => {
            // the commands without the comments after them
            const text = pre.textContent.split("\n").map((ln) => ln.replace(/\s+#\s.*$/, "")).join("\n").trim();
            navigator.clipboard.writeText(text).then(() => {
                button.textContent = "Copied";
                setTimeout(() => { button.textContent = "Copy"; }, 1600);
            });
        });
        box.append(button, pre);
    }
}
