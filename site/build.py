#!/usr/bin/env python3
"""build: the tapebox website, as static files.

    python3 -I site/build.py OUT --tapebox build/tapebox [--url https://comus3.github.io/tapebox]

Writes into OUT (made, must be empty or absent):
  the pages of site/pages/*.html inside the layout below, site/static/ as it is,
  manual/NAME/   the manual pages of docs/man, through mandoc,
  changelog/     CHANGELOG.md, through python-markdown,
  demo/          what `tapebox share` makes of the recording in site/demo, byte for byte,
  sitemap.xml, robots.txt, 404.html.

The address of the site is ONE setting: --url (or SITE_URL), default below. It is used for the canonical
links, the social cards, the sitemap and robots.txt only. Every link between pages and every asset path is
relative, so the same files work at a sub-path, on a domain of their own or opened from a folder.

Needs: python3 with python-markdown, mandoc, and a built tapebox (no transcriber needed: `make SCRIBE=`).
At the end the result is checked (links, one h1, titles, nothing fetched from another host); a failed check
is a failed build.
"""
from __future__ import annotations

import argparse
import html
import json
import os
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
PKG = HERE.parent
DEFAULT_URL = "https://comus3.github.io/tapebox"
REPO = "https://github.com/comus3/tapebox"
MAN_PAGES = ["tapebox", "tapebox-ui", "tapebox-gui", "tapebox-scribe", "tapebox-models"]
DEMO = "Two LibriVox readers on a call"

# the wordmark's dots: the terminal UI's block font (gui/tapeboxgui/logo.py, src/logo.c)
FONT = (
    ("#####", "  #  ", "  #  ", "  #  ", "  #  "),
    (" ### ", "#   #", "#####", "#   #", "#   #"),
    ("#### ", "#   #", "#### ", "#    ", "#    "),
    ("#####", "#    ", "#### ", "#    ", "#####"),
    ("#### ", "#   #", "#### ", "#   #", "#### "),
    (" ### ", "#   #", "#   #", "#   #", " ### "),
    ("#   #", " # # ", "  #  ", " # # ", "#   #"),
)


@dataclass
class Page:
    path: str                 # "" (home), "install/", "manual/tapebox/"
    title: str
    description: str
    body: str
    nav: str = ""             # which entry of the menu is the current one
    kind: str = "doc"         # home | doc
    extra_head: str = ""
    priority: str = "0.7"
    meta: dict[str, str] = field(default_factory=dict)


def esc(s: str) -> str:
    return html.escape(s, quote=True)


def root_of(path: str) -> str:
    return "../" * path.count("/")


def wordmark(animated: bool) -> str:
    """TAPEBOX in dots, 41 x 5; animated: a column at a time gets its place in the wave of colour"""
    cols: dict[int, list[int]] = {}
    for i, letter in enumerate(FONT):
        for row in range(5):
            for j in range(5):
                if letter[row][j] == "#":
                    cols.setdefault(i * 6 + j, []).append(row)
    out = ['<svg class="wordmark%s" viewBox="0 0 41 5" role="img" aria-label="tapebox">' % (" wave" if animated else "")]
    for x in sorted(cols):
        dots = "".join(f'<circle cx="{x + .5}" cy="{y + .5}" r=".36"/>' for y in cols[x])
        out.append(f'<g style="--i:{x}">{dots}</g>' if animated else dots)
    out.append("</svg>")
    return "".join(out)


def cassette() -> str:
    """the cassette logo as CSS 3D: slabs for its thickness, two reel windows cut through all of them"""
    slabs = "".join(f'<i class="slab" style="--z:{z}"></i>' for z in range(-6, 7))
    reels = '<i class="reel l"></i><i class="reel r"></i>'
    return ('<div class="cassette" aria-hidden="true"><div class="spin">'
            f'{slabs}{reels}<i class="face front"><b></b></i><i class="face back"></i></div></div>')


NAV = [("demo/", "Demo", "demo"), ("install/", "Install", "install"), ("guides/", "Guides", "guides"),
       ("manual/", "Manual", "manual"), ("changelog/", "Changelog", "changelog"), ("about/", "About", "about")]


def layout(p: Page, url: str, version: str) -> str:
    root = root_of(p.path)
    home = root or "./"
    canonical = f"{url}/{p.path}"
    nav = "".join(
        f'<a href="{root}{href}"{" aria-current=\"page\"" if key == p.nav else ""}>{label}</a>'
        for href, label, key in NAV)
    og_type = "website" if p.kind == "home" else "article"
    return f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<title>{esc(p.title)}</title>
<meta name="description" content="{esc(p.description)}">
<link rel="canonical" href="{canonical}">
<meta name="color-scheme" content="dark light">
<meta name="theme-color" content="#140f22" media="(prefers-color-scheme: dark)">
<meta name="theme-color" content="#f3effa" media="(prefers-color-scheme: light)">
<meta property="og:type" content="{og_type}">
<meta property="og:site_name" content="tapebox">
<meta property="og:title" content="{esc(p.title)}">
<meta property="og:description" content="{esc(p.description)}">
<meta property="og:url" content="{canonical}">
<meta property="og:image" content="{url}/media/card.png">
<meta property="og:image:width" content="1200">
<meta property="og:image:height" content="630">
<meta property="og:image:alt" content="tapebox: a recording's page with its waveform and a transcript with two named speakers">
<meta name="twitter:card" content="summary_large_image">
<meta name="twitter:title" content="{esc(p.title)}">
<meta name="twitter:description" content="{esc(p.description)}">
<meta name="twitter:image" content="{url}/media/card.png">
<link rel="icon" href="{root}media/icon.svg" type="image/svg+xml">
<link rel="icon" href="{root}media/icon-48.png" sizes="48x48" type="image/png">
<link rel="stylesheet" href="{root}style.css">
{p.extra_head}</head>
<body class="{p.kind}">
<a class="skip" href="#main">Skip to the content</a>
<div class="glow" aria-hidden="true"></div>
<header class="top">
  <a class="brand" href="{home}" aria-label="tapebox, home">{wordmark(False)}</a>
  <nav aria-label="Site">{nav}<a class="src" href="{REPO}">Source</a></nav>
</header>
<main id="main">
{p.body}
</main>
<footer class="foot">
  <p><a href="{home}">tapebox</a> {version} · GPL-3.0-or-later · <a href="{REPO}">source on GitHub</a> ·
  <a href="{REPO}/issues">issues</a></p>
  <p>This site sets no cookies, counts no visits and loads nothing from another host.
  Recording people usually needs their consent: ask first.</p>
</footer>
<script src="{root}site.js" defer></script>
</body>
</html>
"""


def read_page(file: Path, version: str) -> Page:
    """site/pages/NAME.html: `key: value` lines, an empty line, then the body"""
    head, _, body = file.read_text(encoding="utf-8").partition("\n\n")
    meta = dict((k.strip(), v.strip()) for k, v in (ln.split(":", 1) for ln in head.splitlines() if ln.strip()))
    path = meta["path"] if meta["path"] != "/" else ""
    p = Page(path=path, title=meta["title"], description=meta["description"], body=body, nav=meta.get("nav", ""),
             kind=meta.get("kind", "doc"), priority=meta.get("priority", "0.7"), meta=meta)
    return p


def fill(text: str, root: str, values: dict[str, str]) -> str:
    def sub(m: re.Match[str]) -> str:
        key = m.group(1)
        if key == "root":
            return root
        if key not in values:
            raise SystemExit(f"build: no value for {{{{{key}}}}}")
        return values[key]
    return re.sub(r"\{\{([a-z_]+)\}\}", sub, text)


def run(*cmd: str, **kw: object) -> str:
    r = subprocess.run(cmd, capture_output=True, text=True, check=False, **kw)  # type: ignore[call-overload]
    if r.returncode != 0:
        raise SystemExit(f"build: {' '.join(cmd[:3])}... failed:\n{r.stdout}{r.stderr}")
    return str(r.stdout)


# ---- the manual: mandoc's HTML, the references to our own pages made into links -------------------------
def man_page(name: str) -> tuple[str, str]:
    """(one-line description, HTML fragment) of docs/man/NAME.1"""
    src = PKG / "docs" / "man" / f"{name}.1"
    frag = run("mandoc", "-T", "html", "-O", "fragment", str(src))
    frag = re.sub(r'<table class="(head|foot)">.*?</table>', "", frag, flags=re.S)
    frag = re.sub(r"<h1([^>]*)>", r"<h2\1>", frag).replace("</h1>", "</h2>")   # the page has its own h1
    frag = re.sub(r'<a class="permalink" href="#[^"]*">(.*?)</a>', r"\1", frag, flags=re.S)
    for other in MAN_PAGES:
        if other != name:
            frag = re.sub(rf"<b>{re.escape(other)}</b>\(1\)", f'<a href="../{other}/"><b>{other}</b>(1)</a>', frag)
    frag = re.sub(rf"(?<![\"/>])({re.escape(REPO)})(?![\w/])", r'<a href="\1">\1</a>', frag)
    text = src.read_text(encoding="utf-8")
    m = re.search(r"^\.SH NAME\n(.+)$", text, flags=re.M)
    what = m.group(1).split("\\-", 1)[1].strip() if m else ""
    return what, frag


def manual(version: str) -> list[Page]:
    pages, rows = [], []
    for name in MAN_PAGES:
        what, frag = man_page(name)
        rows.append(f'<li><a href="{name}/"><code>{name}</code></a><span>{esc(what)}</span></li>')
        others = " · ".join(f'<a href="../{o}/">{o}</a>' for o in MAN_PAGES if o != name)
        body = (f'<article class="prose man"><p class="crumb"><a href="../">Manual</a></p>'
                f"<h1>{name}(1)</h1><p class=\"lead\">{esc(what[:1].upper() + what[1:])}.</p>{frag}"
                f'<p class="more">Other pages: {others}. Installed, the same text is <code>man {name}</code>.</p></article>')
        pages.append(Page(f"manual/{name}/", f"{name}(1) manual page | tapebox",
                          f"Manual page of {name}, tapebox {version}: {what}.", body, nav="manual", priority="0.5"))
    index = f"""<article class="prose">
<h1>The tapebox manual</h1>
<p class="lead">The five manual pages that come with tapebox {version}, as web pages. Installed, they are
<code>man tapebox</code> and the others it lists; every command also answers <code>--help</code>.</p>
<ul class="manlist">{''.join(rows)}</ul>
<p>New here? <a href="../install/">Install tapebox</a>, then follow one of the <a href="../guides/">guides</a>.</p>
</article>"""
    pages.insert(0, Page("manual/", "tapebox manual: the commands, the keys, the settings",
                         "The manual pages of tapebox, the Linux meeting recorder: the tapebox command, the terminal UI, "
                         "the GTK window, the transcriber and the model downloader.", index, nav="manual", priority="0.6"))
    return pages


# ---- the changelog ---------------------------------------------------------------------------------------
def changelog() -> Page:
    import markdown  # python-markdown

    text = (PKG / "CHANGELOG.md").read_text(encoding="utf-8")
    text = re.sub(r"\A# Changelog\s*", "", text)
    out = markdown.markdown(text, extensions=["extra"])
    out = re.sub(r"\(#(\d+)\)", rf'(<a href="{REPO}/issues/\1">#\1</a>)', out)
    out = re.sub(r"<h2>(\d[\d.]*)( to [\d.]+)?(.*?)</h2>",
                 lambda m: f'<h2 id="v{m.group(1)}">{m.group(1)}{m.group(2) or ""}{m.group(3)}</h2>', out)
    body = (f'<article class="prose changelog"><h1>Changelog</h1><p class="lead">What changed in each version of tapebox, '
            f'newest first. The packages in the apt and pacman repos follow these versions; '
            f'<a href="../install/">install or update</a>.</p>{out}</article>')
    return Page("changelog/", "tapebox changelog: what changed in each version",
                "Release notes of tapebox, the meeting recorder and transcriber for Linux, version by version.",
                body, nav="changelog", priority="0.5")


# ---- the demo: `tapebox share` on the recording of site/demo, published as it comes out ---------------------
def demo(out: Path, tapebox: str) -> int:
    work = out / ".demo-work"
    work.mkdir()
    rec, tr = HERE / "demo" / f"{DEMO}.opus", HERE / "demo" / f"{DEMO}.transcript.json"
    shutil.copy(rec, work)
    shutil.copy(tr, work)
    # the page prints the recording's date: the day it was made, not the day the site was built
    made = json.loads(tr.read_text(encoding="utf-8"))["made"]
    run("touch", "-d", made, str(work / rec.name))
    run(tapebox, "share", str(work / rec.name), "--html", "--out", str(work))
    page = work / f"{DEMO}.html"
    (out / "demo").mkdir()
    shutil.copyfile(page, out / "demo" / "index.html")
    shutil.rmtree(work)
    return (out / "demo" / "index.html").stat().st_size


def strip(tapebox: str) -> str:
    """the demo's minute as a picture: the recording's own waveform (`tapebox peaks`), each stretch in the colour
    of the speaker its transcript names there"""
    rec, tr = HERE / "demo" / f"{DEMO}.opus", HERE / "demo" / f"{DEMO}.transcript.json"
    n = 300
    peaks = json.loads(run(tapebox, "peaks", str(rec), str(n)))
    script = json.loads(tr.read_text(encoding="utf-8"))
    seconds, top = float(peaks["seconds"]), max(peaks["peaks"]) or 1.0
    ids = [s["id"] for s in script["speakers"]]
    names = [s["name"] for s in script["speakers"]]
    turns: list[list[float]] = []          # [speaker, start, end], lines of one speaker in a row joined
    for ln in script["lines"]:
        k = ids.index(ln["speaker"])
        if turns and turns[-1][0] == k:
            turns[-1][2] = ln["end"]
        else:
            turns.append([k, ln["start"], ln["end"]])
    paths = {-1: "", 0: "", 1: ""}
    for i, p in enumerate(peaks["peaks"]):
        at = (i + .5) / n * seconds
        who = next((int(k) for k, a, e in turns if a - .1 <= at <= e + .1), -1)
        h = max(1.5, p / top * 92)
        paths[min(who, 1)] += f"M{i + .2:.1f} {50 - h / 2:.1f}h.6v{h:.1f}h-.6z"
    labels = "".join(
        f'<span class="turn s{int(k)}" style="left:{a / seconds * 100:.2f}%">{esc(names[int(k)])}</span>' for k, a, _ in turns)
    clock = f"{int(seconds) // 60}:{int(seconds) % 60:02d}"
    return (f'<a class="card strip rise" href="demo/" aria-label="Open the demo: {esc(DEMO)}, {clock}">'
            f'<svg viewBox="0 0 {n} 100" preserveAspectRatio="none" aria-hidden="true">'
            f'<path class="sx" d="{paths[-1]}"/><path class="s0" d="{paths[0]}"/><path class="s1" d="{paths[1]}"/></svg>'
            f'{labels}<i class="head"></i><span class="ends"><span>0:00</span><span>{len(turns)} turns, '
            f'{len(script["lines"])} lines, transcribed by {esc(script["model"])}</span><span>{clock}</span></span></a>')


# ---- checks ------------------------------------------------------------------------------------------------
def check(out: Path, pages: list[Page], url: str) -> list[str]:
    bad = []
    for p in pages:
        f = out / p.path / "index.html"
        text = f.read_text(encoding="utf-8")
        where = p.path or "/"
        if len(re.findall(r"<h1[\s>]", text)) != 1:
            bad.append(f"{where}: not exactly one h1")
        if not 20 <= len(p.title) <= 70:
            bad.append(f"{where}: title of {len(p.title)} characters")
        if not 70 <= len(p.description) <= 170:
            bad.append(f"{where}: description of {len(p.description)} characters")
        levels = [int(n) for n in re.findall(r"<h([1-6])[\s>]", text)]
        if any(b > a + 1 for a, b in zip(levels, levels[1:])):
            bad.append(f"{where}: a heading level is skipped ({levels})")
        for img in re.findall(r"<img\b[^>]*>", text):
            if not re.search(r'\balt="[^"]', img):
                bad.append(f"{where}: an image without alt text: {img[:60]}")
        # nothing is fetched from another host: only links (<a>) may leave, plus the canonical and card addresses
        for tag, attr, target in re.findall(r"<(script|link|img|source|video|iframe|audio)\b[^>]*?\b(src|href|poster|srcset)=\"([^\"]+)\"", text):
            if re.match(r"(https?:)?//", target) and not (tag == "link" and target.startswith(url)):
                bad.append(f"{where}: <{tag}> loads {target}")
        for target in re.findall(r"<(?:a|link|script|img|source|video|iframe)\b[^>]*?\b(?:href|src|poster)=\"([^\"#]+)(?:#[^\"]*)?\"", text):
            if re.match(r"[a-z]+:", target):
                continue
            dest = (f.parent / target).resolve()
            if dest.is_dir():
                dest = dest / "index.html"
            if not dest.is_file():
                bad.append(f"{where}: {target} leads nowhere")
    return bad


def main() -> int:
    ap = argparse.ArgumentParser(description="build the tapebox website")
    ap.add_argument("out")
    ap.add_argument("--tapebox", default=os.environ.get("TAPEBOX", "tapebox"), help="the tapebox program that makes the demo page")
    ap.add_argument("--url", default=os.environ.get("SITE_URL", DEFAULT_URL), help="the site's address, no slash at the end")
    args = ap.parse_args()
    url = args.url.rstrip("/")
    out = Path(args.out).resolve()
    if out.exists() and any(out.iterdir()):
        raise SystemExit(f"build: {out} is not empty")
    out.mkdir(parents=True, exist_ok=True)
    version = (PKG / "VERSION").read_text(encoding="utf-8").strip()

    shutil.copytree(HERE / "static", out, dirs_exist_ok=True)
    demo_bytes = demo(out, args.tapebox)
    values = {"version": version, "repo": REPO, "url": url, "cassette": cassette(), "wordmark": wordmark(True),
              "demo_kb": str(round(demo_bytes / 1024)), "strip": strip(args.tapebox)}
    pages = [read_page(f, version) for f in sorted((HERE / "pages").glob("*.html"))]
    pages += manual(version)
    pages.append(changelog())
    for p in pages:
        p.body = fill(p.body, root_of(p.path), values)
        if p.kind == "home":
            p.extra_head = '<script type="application/ld+json">' + json.dumps({
                "@context": "https://schema.org", "@type": "SoftwareApplication", "name": "tapebox",
                "description": p.description, "applicationCategory": "MultimediaApplication",
                "operatingSystem": "Linux", "softwareVersion": version,
                "license": "https://spdx.org/licenses/GPL-3.0-or-later.html",
                "url": url + "/", "sameAs": REPO, "downloadUrl": url + "/install/", "isAccessibleForFree": True,
                "author": {"@type": "Person", "name": "Côme Plantin-Carrenard"},
            }, ensure_ascii=False) + "</script>\n"
        dest = out / p.path
        dest.mkdir(parents=True, exist_ok=True)
        (dest / "index.html").write_text(layout(p, url, version), encoding="utf-8")

    missing = Page("404.html", "Page not found | tapebox", "", "", kind="doc")
    body = ('<article class="prose"><h1>Nothing at this address</h1><p class="lead">The page may have moved. '
            f'Start again from <a href="{url}/">the home page</a>, or open <a href="{url}/demo/">the demo</a>.</p></article>')
    text = layout(Page("", missing.title, "This page does not exist.", body), url, version)
    # a 404 is served at any depth: its own links and assets are absolute
    text = re.sub(r'(href|src)="(?!https?:|#)([^"]*)"', lambda m: f'{m.group(1)}="{url}/{m.group(2).lstrip("./")}"', text)
    text = text.replace(f'<link rel="canonical" href="{url}/">', '<meta name="robots" content="noindex">')
    (out / "404.html").write_text(text, encoding="utf-8")

    listed = [(p.path, p.priority) for p in pages] + [("demo/", "0.9")]
    (out / "sitemap.xml").write_text(
        '<?xml version="1.0" encoding="UTF-8"?>\n<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n'
        + "".join(f"  <url><loc>{url}/{path}</loc><priority>{prio}</priority></url>\n" for path, prio in listed)
        + "</urlset>\n", encoding="utf-8")
    (out / "robots.txt").write_text(f"User-agent: *\nAllow: /\n\nSitemap: {url}/sitemap.xml\n", encoding="utf-8")
    (out / ".nojekyll").write_text("", encoding="utf-8")

    bad = check(out, pages, url)
    for b in bad:
        print(f"build: {b}", file=sys.stderr)
    print(f"build: {len(pages)} pages + the demo ({demo_bytes // 1024} KB) in {out}, for {url}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
