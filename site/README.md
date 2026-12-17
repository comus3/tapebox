# The tapebox website

Source of https://comus3.github.io/tapebox/. Static HTML and CSS and one small script; nothing is loaded
from another host. `.github/workflows/pages.yml` builds and publishes it on every push to `main` that
touches `site/`, `docs/man/` or `CHANGELOG.md`.

```
make SCRIBE=                                             # a tapebox to make the demo page with
python3 -I site/build.py /tmp/site --tapebox build/tapebox
python3 -m http.server -d /tmp/site                      # look at it
```

`build.py` needs python-markdown and mandoc. It ends with checks (links, one `h1` per page, nothing
fetched from elsewhere) and fails when one does.

| Where | What |
|---|---|
| `pages/*.html` | the hand-written pages: a few `key: value` lines, an empty line, the body |
| `static/` | the style sheet, the script and the media, copied as they are |
| `demo/` | the demo's recording and transcript, and `record.sh`, which makes them again |
| `media.sh` | makes the clips in `static/media` again from the README's GIFs |
| `build.py` | the layout, the manual (from `docs/man`), the changelog, the demo page, the sitemap |

The page at `/demo/` is the output of `tapebox share` on `demo/`, made at build time and not edited.

## The address

Every link between pages is relative. The address is used for canonical links, social cards, the sitemap
and `robots.txt` only, and is one setting: `SITE_URL` in the workflow (`--url` for `build.py`).
