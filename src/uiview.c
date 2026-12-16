#include "uiview.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "logo.h"
#include "uiview_int.h"

/* ---------------------------------------------------------------- helpers */

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

#define HIT_CAP ((int)(sizeof ((tb_hits *)0)->h / sizeof ((tb_hits *)0)->h[0]))
#define HIT_PANEL_CAP (HIT_CAP - 96) /* the panels' share; the rest is kept for a popup */

static void hit_add(tb_hits *hits, tb_rect r, enum tb_hit_kind kind, int index, int cap)
{
    if (!hits || hits->n >= cap) return;
    int x0 = imax(r.x, hits->clip.x), y0 = imax(r.y, hits->clip.y);
    int x1 = imin(r.x + r.w, hits->clip.x + hits->clip.w), y1 = imin(r.y + r.h, hits->clip.y + hits->clip.h);
    if (x1 <= x0 || y1 <= y0) return;
    hits->h[hits->n++] = (tb_hit){{x0, y0, x1 - x0, y1 - y0}, kind, index};
}

void tbv_hit(tb_hits *hits, tb_rect r, enum tb_hit_kind kind, int index)
{
    hit_add(hits, r, kind, index, HIT_PANEL_CAP);
}

void tbv_hit_top(tb_hits *hits, tb_rect r, enum tb_hit_kind kind, int index)
{
    hit_add(hits, r, kind, index, HIT_CAP);
}

bool tb_hits_find(const tb_hits *hits, int x, int y, tb_hit *out)
{
    for (int i = hits->n - 1; i >= 0; i--) { /* the last drawn is on top */
        const tb_hit *h = &hits->h[i];
        if (tbv_in(h->r, x, y)) {
            if (out) *out = *h;
            return true;
        }
    }
    return false;
}

bool tbv_in(tb_rect r, int x, int y)
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

tb_rect tbv_inner(tb_rect r)
{
    return (tb_rect){r.x + 1, r.y + 1, imax(0, r.w - 2), imax(0, r.h - 2)};
}

static int char_len(unsigned char c)
{
    return c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
}

/* the display cells of the one character at s (copied so tb_utf8_cells sees a whole string) */
static int char_cells(const char *s, int len)
{
    char b[5] = {0};
    memcpy(b, s, (size_t)len);
    return tb_utf8_cells(b);
}

int tbv_gtext(tb_term *t, tb_rect clip, int x, int y, const char *s, tb_rgb from, tb_rgb to, uint8_t attr)
{
    int total = imax(1, tb_utf8_cells(s)), col = 0;
    while (s && *s) {
        int len = char_len((unsigned char)*s);
        char b[5] = {0};
        for (int i = 0; i < len && s[i]; i++) b[i] = s[i];
        float f = total > 1 ? (float)col / (float)(total - 1) : 0.0f;
        col += tb_text(t, clip, x + col, y, b, tb_mix(from, to, f), attr);
        s += strlen(b) > 0 ? strlen(b) : 1;
    }
    return col;
}

void tbv_copy_cells(char *dst, size_t n, const char *src, int cells)
{
    size_t o = 0;
    int used = 0;
    while (n > 0 && src && *src) {
        int len = char_len((unsigned char)*src);
        size_t have = strnlen(src, 4);
        if ((size_t)len > have) break;
        int w = char_cells(src, len);
        if (used + w > cells || o + (size_t)len + 1 > n) break;
        memcpy(dst + o, src, (size_t)len);
        o += (size_t)len;
        used += w;
        src += len;
    }
    if (n > 0) dst[o] = 0;
}

void tbv_ellipsize(char *dst, size_t n, const char *src, int cells)
{
    if (n == 0) return;
    if (tb_utf8_cells(src) <= cells) {
        tbv_copy_cells(dst, n, src, cells);
        return;
    }
    if (cells < 2 || n < 5) {
        tbv_copy_cells(dst, n, src, cells < 0 ? 0 : cells);
        return;
    }
    char head[512];
    tbv_copy_cells(head, sizeof head < n - 4 ? sizeof head : n - 4, src, cells - 1);
    size_t len = strlen(head);
    /* back to the last space when that costs less than the last quarter, so a word is not cut in half */
    size_t sp = len;
    while (sp > 0 && head[sp - 1] != ' ') sp--;
    if (sp > 0 && sp > len - len / 4 - 1) len = sp;
    /* no dangling space or separator dot before the ellipsis */
    for (;;) {
        if (len > 0 && head[len - 1] == ' ') len--;
        else if (len >= 2 && (unsigned char)head[len - 2] == 0xc2 && (unsigned char)head[len - 1] == 0xb7) len -= 2;
        else break;
    }
    head[len] = '\0';
    snprintf(dst, n, "%s\xe2\x80\xa6", head);
}

void tbv_clear(tb_term *t, tb_rect r)
{
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w; x++) tb_put(t, x, y, " ", TB_C_TEXT, 0);
}

void tbv_size_text(long long bytes, char *out, size_t n)
{
    if (bytes < 0) bytes = 0;
    double b = (double)bytes;
    if (b >= 1e9) snprintf(out, n, "%.1f GB", b / 1e9);
    else if (b >= 1e6) snprintf(out, n, "%.1f MB", b / 1e6);
    else snprintf(out, n, "%.0f KB", b / 1e3);
}

/* a rounded panel with the gradient title, and a short note right-aligned on the top rule */
void tbv_box(tb_term *t, tb_rect r, const char *title, const char *extra, bool focused)
{
    char up[72];
    size_t o = focused ? (size_t)snprintf(up, sizeof up, "\xe2\x96\xb8 ") : 0;
    for (size_t i = 0; title && title[i] && o + 1 < sizeof up; i++, o++) up[o] = (title[i] >= 'a' && title[i] <= 'z') ? (char)(title[i] - 32) : title[i];
    up[o] = 0;
    if (focused) tb_box_ex(t, r, TB_C_FOCUS, up, TB_C_FOCUS, TB_C_WHITE, true);
    else tb_box(t, r, TB_C_DIM, up, tb_grad(0.35f), tb_grad(0.95f));
    if (extra && *extra && r.w > 12) {
        int room = r.w - 6 - tb_utf8_cells(up) - 4;
        if (room < 4) return;
        char buf[136], cut[128];
        tbv_copy_cells(cut, sizeof cut, extra, room - 2);
        snprintf(buf, sizeof buf, " %s ", cut);
        tb_rect line = {r.x + 1, r.y, r.w - 2, 1};
        tb_text(t, line, r.x + r.w - 2 - tb_utf8_cells(buf), r.y, buf, TB_C_TEXT, 0);
    }
}

/* ---------------------------------------------------------------- languages and keys */

static const char *const LANGS[][2] = {
    {"en", "English"}, {"fr", "French"}, {"de", "German"}, {"es", "Spanish"},
    {"it", "Italian"}, {"pt", "Portuguese"}, {"nl", "Dutch"}, {"auto", "Detect"},
};

int tb_lang_count(void) { return (int)(sizeof LANGS / sizeof LANGS[0]); }
const char *tb_lang_code(int i) { return i >= 0 && i < tb_lang_count() ? LANGS[i][0] : ""; }
const char *tb_lang_name(int i) { return i >= 0 && i < tb_lang_count() ? LANGS[i][1] : ""; }

static const char *const HELP[] = {
    "Recorder",
    "  r / Ctrl+R   record / stop          p   pause / resume",
    "  n   name of the next recording      f   next format",
    "  s   channel files on/off            F   folder (Tab completes)",
    "  o   open the folder",
    "Mixer",
    "  Tab   next strip (or click)         Left/Right   fader 0.5 dB",
    "  Shift+Left/Right   fader 3 dB       wheel / drag on the fader line",
    "  0   fader to 0 dB                   m   mute the strip",
    "  l   limiter                         M   microphone picker",
    "  a   apps: pin to the call, every app with a microphone",
    "Recordings",
    "  Up/Down   select                    Enter   play / pause",
    "  while recording: the \"* Recording now\" row is the live view",
    "  Space   pause                       Left/Right   seek 5 s (player focus)",
    "  click in the waveform   seek        R / F2   rename",
    "  Delete   to the trash (twice)       c   save a copy in another format",
    "  L   channel to listen to (mix, mic, call, other)",
    "  S   share: web page, video, subtitles",
    "Transcript",
    "  t   transcribe (asks if it has one)  x   stop",
    "  t on \"Recording now\": written down at stop",
    "  y   copy the text                   O   open the .txt",
    "  T   write down each new recording   g   language",
    "  N / click a speaker   rename it     Enter on a line   play from there",
    "Other",
    "  1 2 3 4   tabs (narrow screens)     ?   this help",
    "  q / Esc   quit (recording goes on)  Ctrl+C   quit anywhere   Ctrl+L   redraw",
};
#define HELP_LINES ((int)(sizeof HELP / sizeof HELP[0]))

static const char *target_name(enum tb_focus f)
{
    return f == TB_FOCUS_STRIP ? "Mixer" : f == TB_FOCUS_LIST ? "Recordings" : f == TB_FOCUS_TRANSCRIPT ? "Transcript" : "Deck";
}

static const char *hints_for(enum tb_focus f)
{
    switch (f) {
    case TB_FOCUS_STRIP: return " Tab strip \xc2\xb7 \xe2\x86\x90\xe2\x86\x92 fader \xc2\xb7 0 reset \xc2\xb7 m mute \xc2\xb7 l limiter \xc2\xb7 M mic \xc2\xb7 a apps \xc2\xb7 ? help ";
    case TB_FOCUS_LIST: return " \xe2\x86\x91\xe2\x86\x93 select \xc2\xb7 enter play \xc2\xb7 space pause \xc2\xb7 R rename \xc2\xb7 del trash \xc2\xb7 c copy \xc2\xb7 S share \xc2\xb7 L listen \xc2\xb7 ? help ";
    case TB_FOCUS_TRANSCRIPT: return " t transcribe \xc2\xb7 x stop \xc2\xb7 y copy \xc2\xb7 O open \xc2\xb7 g language \xc2\xb7 N name \xc2\xb7 T auto \xc2\xb7 ? help ";
    case TB_FOCUS_DECK:
    default: return " r record/stop \xc2\xb7 p pause \xc2\xb7 n name \xc2\xb7 f format \xc2\xb7 s files \xc2\xb7 F folder \xc2\xb7 o open \xc2\xb7 ? help ";
    }
}

/* ---------------------------------------------------------------- header and footer */

static void base_name(const char *path, char *out, size_t n)
{
    const char *s = strrchr(path, '/');
    s = s ? s + 1 : path;
    tbv_copy_cells(out, n, s, 1 << 20); /* whole characters only */
    char *dot = strrchr(out, '.');
    if (dot && dot != out) *dot = 0;
}

/* the file name of a path, with its extension */
static const char *tbv_base(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static void state_text(const tb_view *v, char *out, size_t n, tb_rgb *col)
{
    char clock[24];
    tb_clock(v->st->seconds, clock, sizeof clock);
    if (v->st->state == TB_RECORDING) {
        snprintf(out, n, "\xe2\x97\x8f REC %s", clock);
        *col = TB_C_REC;
    } else if (v->st->state == TB_PAUSED) {
        snprintf(out, n, "\xe2\x8f\xb8 PAUSED %s", clock);
        *col = TB_C_ACCENT;
    } else {
        snprintf(out, n, "\xe2\x97\x8b idle");
        *col = TB_C_TEXT;
    }
}

/* the output's level 0..1, for what moves with the sound */
static float out_level(const tb_view *v)
{
    const tb_ballistic *o = v->bal ? &v->bal[TB_STRIP_OUT] : NULL;
    return o && o->seen ? tb_meter_fill(o->level) : 0.0f;
}

/* the microphone's level as a small bar: the one meter every screen keeps */
static void mic_meter(tb_term *t, tb_rect clip, int x, int y, int w, const tb_view *v)
{
    const tb_ballistic *m = v->bal ? &v->bal[TB_STRIP_MIC] : NULL;
    float fill = m && m->seen ? tb_meter_fill(m->level) : 0.0f;
    tb_rect bar = {x, y, w, 1};
    if (bar.x < clip.x) return;
    if (bar.x + bar.w > clip.x + clip.w) bar.w = clip.x + clip.w - bar.x;
    if (bar.w <= 0 || y < clip.y || y >= clip.y + clip.h) return;
    for (int i = 0; i < bar.w; i++) tb_text(t, clip, x + i, y, "\xe2\x96\x81", TB_C_DIM, 0); /* the empty scale */
    if (fill > 0.0f) tb_hbar(t, (tb_rect){bar.x, bar.y, bar.w, 1}, fill * (float)w / (float)bar.w, fill > 0.92f ? TB_C_REC : tb_grad(0.3f + 0.7f * fill));
}

#define METER_W 8

static void draw_header(tb_term *t, tb_rect r, const tb_view *v, tb_hits *hits, const tb_layout *l)
{
    if (l->shown[TB_P_LOGO]) tbv_gtext(t, r, 2, r.y, " TAPEBOX ", tb_grad(0.2f), tb_grad(1.0f), TB_A_BOLD);
    else { /* the one-line spinner, with a blank cell on each side like the still name */
        tb_text(t, r, 2, r.y, "           ", TB_C_DIM, 0);
        tb_logo_draw(t, (tb_rect){3, r.y, 9, 1}, v->now, v->st->state, out_level(v));
    }
    struct { char s[160]; tb_rgb c; uint8_t a; bool meter; int drop; } part[7]; /* drop: the higher, the sooner it goes */
    memset(part, 0, sizeof part);
    int n = 0;
    tb_rgb sc;
    char buf[120];
    if (!v->connected) {
        snprintf(part[n].s, sizeof part[n].s, v->engine_stopped ? " engine stopped \xe2\x80\x94 press r to start " : " engine gone, reconnecting ");
        part[n].c = TB_C_REC;
        part[n++].a = TB_A_BOLD;
    } else {
        state_text(v, buf, sizeof buf, &sc);
        snprintf(part[n].s, sizeof part[n].s, " %s ", buf);
        part[n].c = sc;
        part[n++].a = TB_A_BOLD;
        if (!l->shown[TB_P_MIXER]) { /* no mixer on screen: the microphone's meter comes up here */
            snprintf(part[n].s, sizeof part[n].s, "MIC %*s ", METER_W, "");
            part[n].c = TB_C_ACCENT;
            part[n].a = TB_A_BOLD;
            part[n].drop = 1;
            part[n++].meter = true;
        }
        snprintf(part[n].s, sizeof part[n].s, "\xe2\x94\x80 %s \xc2\xb7 %d kHz ", v->st->format, v->st->rate / 1000);
        part[n].drop = 3;
        part[n].c = TB_C_TEXT;
        part[n++].a = 0;
        if (v->st->folder[0]) {
            char shown[TB_PATH + 2];
            const char *f = v->st->folder;
            size_t hl = v->home ? strlen(v->home) : 0;
            while (hl > 1 && v->home[hl - 1] == '/') hl--;
            if (hl > 1 && strncmp(f, v->home, hl) == 0 && (f[hl] == '/' || f[hl] == '\0')) { /* under $HOME: ~/... */
                snprintf(shown, sizeof shown, "~%s", f + hl);
                f = shown;
            }
            size_t len = strlen(f);
            if (len > 30) { /* the end of a long path is the part that tells folders apart */
                f += len - 30;
                while (((unsigned char)*f & 0xC0) == 0x80) f++;
                snprintf(part[n].s, sizeof part[n].s, "\xc2\xb7 \xe2\x80\xa6%s ", f);
            } else {
                snprintf(part[n].s, sizeof part[n].s, "\xc2\xb7 %s ", f);
            }
            part[n].c = TB_C_TEXT;
            part[n].drop = 5;
            part[n++].a = 0;
        }
        if (v->free_bytes >= 0) {
            char sz[32];
            tbv_size_text(v->free_bytes, sz, sizeof sz);
            snprintf(part[n].s, sizeof part[n].s, "\xc2\xb7 %s free ", sz);
            part[n].drop = 6;
            part[n].c = TB_C_TEXT;
            part[n++].a = 0;
        }
        if (v->st->dropped > 0) {
            snprintf(part[n].s, sizeof part[n].s, "\xc2\xb7 dropped %llu ", (unsigned long long)v->st->dropped);
            part[n].drop = 2;
            part[n].c = TB_C_REC;
            part[n++].a = TB_A_BOLD;
        }
        if (v->st->error[0]) {
            char e[48];
            tbv_copy_cells(e, sizeof e, v->st->error, 40);
            snprintf(part[n].s, sizeof part[n].s, "\xc2\xb7 %s ", e);
            part[n].drop = 4;
            part[n].c = TB_C_REC;
            part[n++].a = 0;
        }
    }
    /* what does not fit goes whole, the least important first (the free space, then the folder...); the state stays */
    int total = 0, room = r.x + r.w - 2 - 12;
    for (int i = 0; i < n; i++) total += tb_utf8_cells(part[i].s);
    while (total > room) {
        int worst = -1;
        for (int i = 0; i < n; i++)
            if (part[i].drop > 0 && (worst < 0 || part[i].drop > part[worst].drop)) worst = i;
        if (worst < 0) break;
        total -= tb_utf8_cells(part[worst].s);
        for (int i = worst; i + 1 < n; i++) part[i] = part[i + 1];
        n--;
    }
    int x = imax(12, r.x + r.w - 2 - total);
    tb_rect clip = {12, r.y, imax(0, r.x + r.w - 2 - 12), 1};
    for (int i = 0; i < n; i++) {
        if (part[i].meter) {
            int cells = tb_text(t, clip, x, r.y, part[i].s, part[i].c, part[i].a);
            mic_meter(t, clip, x + 4, r.y, METER_W, v);
            x += cells;
            continue;
        }
        x += tb_text(t, clip, x, r.y, part[i].s, part[i].c, part[i].a);
    }
    if (l->tabs) { /* the tab strip */
        static const char *const TABS[4] = {"1 Deck", "2 Mixer", "3 Recordings", "4 Transcript"};
        int tx = 2;
        tb_rect row = {1, r.y + 1, r.w - 2, 1};
        for (int i = 0; i < 4; i++) {
            bool on = i == l->tab;
            int cw = tb_text(t, row, tx, r.y + 1, TABS[i], on ? tb_grad(0.9f) : TB_C_DIM, on ? TB_A_BOLD : 0);
            tbv_hit(hits, (tb_rect){tx, r.y + 1, cw, 1}, TB_H_TAB, i);
            tx += cw;
            if (i < 3) tx += tb_text(t, row, tx, r.y + 1, " \xe2\x94\x82 ", TB_C_DIM, 0);
        }
    }
}

/* the first `cursor` bytes of text (moved back to a character boundary), whole characters only */
static void head_of(char *out, size_t n, const char *text, int cursor, size_t *cut)
{
    size_t cur = (size_t)clampi(cursor, 0, (int)strlen(text));
    while (cur > 0 && ((unsigned char)text[cur] & 0xC0) == 0x80) cur--;
    char tmp[512];
    size_t m = cur < sizeof tmp - 1 ? cur : sizeof tmp - 1;
    memcpy(tmp, text, m);
    tmp[m] = 0;
    tbv_copy_cells(out, n, tmp, 1 << 20);
    *cut = cur;
}

static void draw_footer(tb_term *t, tb_rect r, const tb_view *v)
{
    char msg[200] = "";
    tb_rgb mc = tb_grad(0.7f);
    if (v->edit == TB_E_RENAME || v->edit == TB_E_SPEAKER) {
        /* an inline field with no room of its own lives here: label, text, cursor */
        const char *label = v->edit == TB_E_RENAME ? " rename: " : " speaker name: ";
        int x = r.x + 1;
        tb_rect clip = {r.x + 1, r.y, r.w - 2, 1};
        x += tb_text(t, clip, x, r.y, label, TB_C_DIM, 0);
        const char *et = v->edit_text ? v->edit_text : "";
        size_t cur;
        char head[512];
        head_of(head, sizeof head, et, v->edit_cursor, &cur);
        x += tb_text(t, clip, x, r.y, head, TB_C_WHITE, TB_A_BOLD);
        x += tb_text(t, clip, x, r.y, "\xe2\x96\x8f", TB_C_ACCENT, 0);
        tb_text(t, clip, x, r.y, et + cur, TB_C_WHITE, TB_A_BOLD);
        return;
    }
    if (v->message && v->message[0] && v->now < v->until) {
        char cutm[160];
        tbv_copy_cells(cutm, sizeof cutm, v->message, 150);
        snprintf(msg, sizeof msg, " %s ", cutm);
        if (v->is_error) mc = TB_C_REC;
    }
    int mw = tb_utf8_cells(msg);
    tb_rect hint = {r.x + 1, r.y, imax(0, r.w - 4 - mw), 1};
    char hints[256];
    char full[320];
    if (v->focus == TB_FOCUS_STRIP) snprintf(full, sizeof full, " Mixer %s:%s", tbv_strip_name(v->strip), hints_for(v->focus));
    else snprintf(full, sizeof full, " %s:%s", target_name(v->focus), hints_for(v->focus));
    tbv_ellipsize(hints, sizeof hints, full, hint.w);
    tb_text(t, hint, r.x + 1, r.y, hints, TB_C_DIM, 0);
    if (mw > 0) {
        char cut[200];
        tbv_copy_cells(cut, sizeof cut, msg, imax(0, r.w - 4));
        tb_rect all = {r.x + 1, r.y, r.w - 2, 1};
        tb_text(t, all, r.x + r.w - 2 - tb_utf8_cells(cut), r.y, cut, mc, 0);
    }
}

/* ---------------------------------------------------------------- deck */

/* "text" with a cursor bar at byte `cursor` */
static int edit_line(tb_term *t, tb_rect clip, int x, int y, const char *text, int cursor)
{
    int start = x;
    size_t cur;
    char head[512];
    head_of(head, sizeof head, text, cursor, &cur);
    x += tb_text(t, clip, x, y, head, TB_C_TEXT, 0);
    x += tb_text(t, clip, x, y, "\xe2\x96\x8f", TB_C_ACCENT, 0);
    x += tb_text(t, clip, x, y, text + cur, TB_C_TEXT, 0);
    return x - start;
}

static void draw_deck(tb_term *t, tb_rect r, const tb_view *v, tb_hits *hits)
{
    const tb_ui_state *st = v->st;
    tbv_box(t, r, "deck", NULL, v->focus == TB_FOCUS_DECK);
    tb_rect in = tbv_inner(r);
    if (in.w < 4 || in.h < 1) return;
    bool rec = st->state == TB_RECORDING, paused = st->state == TB_PAUSED, live = rec || paused;
    /* four lines under the cassette: the buttons, what the recorder does, the name, the format */
    /* the detailed cassette where it fits, else the whole one, else the flat one (no rows left blank under it) */
    int ch = in.h >= 17 && in.w >= 46 ? 13 : in.h >= 13 ? 9 : in.h >= 7 ? 3 : 0;
    char name[256], clock[24];
    if (live) base_name(st->file, name, sizeof name);
    else tbv_copy_cells(name, sizeof name, v->name && v->name[0] ? v->name : "tapebox", 1 << 20);
    tb_clock(st->seconds, clock, sizeof clock);
    float tape = (float)fmod(st->seconds > 0.0 ? st->seconds : 0.0, 3600.0) / 3600.0f;
    bool blink = ((long)(v->now * 2.0)) % 2 == 0;
    if (ch >= 3) tb_cassette_draw(t, (tb_rect){in.x + 1, in.y, in.w - 2, ch}, v->angle, tape, rec && blink, name, clock);
    int y = in.y + ch;
    int last = in.y + in.h;
    /* the buttons: one that records and stops (red while it records), one that pauses and resumes (only while
     * there is something to pause) */
    int bx = in.x + 1;
    {
        const char *label = live ? "[\xe2\x96\xa0 Stop]" : "[\xe2\x97\x8f Record]";
        int cw = tb_text(t, in, bx, y, label, live ? TB_C_REC : TB_C_TEXT, TB_A_BOLD);
        tbv_hit(hits, (tb_rect){bx, y, cw, 1}, TB_H_BUTTON, 0);
        bx += cw + 1;
        label = paused ? "[\xe2\x96\xb6 Resume]" : "[\xe2\x8f\xb8 Pause]";
        cw = tb_text(t, in, bx, y, label, live ? (paused ? TB_C_ACCENT : TB_C_TEXT) : TB_C_DIM, live ? TB_A_BOLD : 0);
        if (live) tbv_hit(hits, (tb_rect){bx, y, cw, 1}, TB_H_BUTTON, 1);
    }
    /* what it is doing, in words */
    char line[TB_PATH + 64]; /* a whole file name and the words around it */
    if (y + 1 < last) {
        tb_rgb c = TB_C_DIM;
        if (rec) {
            snprintf(line, sizeof line, "recording %s into %s", clock, tbv_base(st->file));
            c = TB_C_REC;
        } else if (paused) {
            snprintf(line, sizeof line, "paused at %s (%s)", clock, tbv_base(st->file));
            c = TB_C_ACCENT;
        } else {
            snprintf(line, sizeof line, "ready \xe2\x80\x94 r to record");
        }
        tb_text(t, in, in.x + 1, y + 1, line, c, rec ? TB_A_BOLD : 0);
    }
    /* the name for the next recording; while recording, the one thing worth saying here is a deaf microphone */
    int x = in.x + 1;
    if (y + 2 < last) {
        if (v->mic_silent) { /* two lines when the deck is narrow: it takes the name's and the format's rows */
            if (in.w >= 60) {
                tb_text(t, in, x, y + 2, "\xe2\x9a\xa0 The microphone hears nothing: press M to pick another", TB_C_REC, TB_A_BOLD);
            } else {
                tb_text(t, in, x, y + 2, "\xe2\x9a\xa0 The microphone hears nothing:", TB_C_REC, TB_A_BOLD);
                if (y + 3 < last) tb_text(t, in, x, y + 3, "  press M to pick another", TB_C_REC, TB_A_BOLD);
            }
            return;
        } else {
            x += tb_text(t, in, x, y + 2, "name ", TB_C_DIM, 0);
            if (v->edit == TB_E_NAME) edit_line(t, in, x, y + 2, v->edit_text ? v->edit_text : "", v->edit_cursor);
            else if (v->name && v->name[0]) tb_text(t, in, x, y + 2, v->name, TB_C_TEXT, 0);
            else tb_text(t, in, x, y + 2, "(automatic)", TB_C_DIM, 0);
        }
    }
    /* format and channel files, or the folder field */
    x = in.x + 1;
    if (y + 3 >= last) return;
    if (v->edit == TB_E_FOLDER) {
        x += tb_text(t, in, x, y + 3, "folder ", TB_C_DIM, 0);
        edit_line(t, in, x, y + 3, v->edit_text ? v->edit_text : "", v->edit_cursor);
        return;
    }
    x += tb_text(t, in, x, y + 3, "format ", TB_C_DIM, 0);
    char up[8];
    size_t i = 0;
    for (; st->format[i] && i + 1 < sizeof up; i++) up[i] = (st->format[i] >= 'a' && st->format[i] <= 'z') ? (char)(st->format[i] - 32) : st->format[i];
    up[i] = 0;
    int fw = tb_text(t, in, x, y + 3, up, TB_C_ACCENT, TB_A_BOLD);
    tbv_hit(hits, (tb_rect){x, y + 3, fw, 1}, TB_H_BUTTON, 3);
    x += fw + 1;
    int sw = tb_text(t, in, x, y + 3, st->stems ? "\xe2\x97\x86 channel files" : "\xe2\x97\x87 channel files", st->stems ? TB_C_ACCENT : TB_C_DIM, 0);
    tbv_hit(hits, (tb_rect){x, y + 3, sw, 1}, TB_H_BUTTON, 4);
}

/* ---------------------------------------------------------------- popups */

static void popup_row(char *out, size_t n, const tb_view *v, int i)
{
    const tb_ui_state *st = v->st;
    out[0] = 0;
    switch (v->popup) {
    case TB_POP_MIC:
        snprintf(out, n, "%s %s%s", strcmp(st->sources[i].name, st->mic_source) == 0 ? "\xe2\x97\x8f" : " ",
                 st->sources[i].label[0] ? st->sources[i].label : st->sources[i].name, st->sources[i].is_default ? "  (default)" : "");
        break;
    case TB_POP_APPS:
        if (i == 0) snprintf(out, n, "%s every app with a microphone is the call", st->call_auto ? "[x]" : "[ ]");
        else snprintf(out, n, "%s %s  %s%s", st->apps[i - 1].channel[0] ? st->apps[i - 1].channel : "-", st->apps[i - 1].label,
                      st->apps[i - 1].on_mic ? "\xe2\x97\x89 " : "", st->apps[i - 1].pinned ? "\xf0\x9f\x93\x8c" : "");
        break;
    case TB_POP_FORMATS:
    case TB_POP_CONVERT:
        snprintf(out, n, "%s %s", strcmp(st->formats[i], st->format) == 0 && v->popup == TB_POP_FORMATS ? "\xe2\x97\x8f" : " ", st->formats[i]);
        break;
    case TB_POP_LANGUAGE:
        snprintf(out, n, "%s %s  (%s)", strcmp(LANGS[i][0], st->language) == 0 ? "\xe2\x97\x8f" : " ", LANGS[i][1], LANGS[i][0]);
        break;
    case TB_POP_HELP: snprintf(out, n, "%s", HELP[i]); break;
    case TB_POP_SHARE: {
        static const char *const ITEMS[] = {"Web page (.html): player and transcript", "Video (.mp4) for chats", "Subtitles (.srt, .vtt)", "All of them"};
        snprintf(out, n, "%s", ITEMS[i]);
        break;
    }
    case TB_POP_SHARED: {
        bool page = v->share_page && v->share_page[0];
        if (page && i == 0) snprintf(out, n, "Open the page  %s", tbv_base(v->share_page));
        else snprintf(out, n, "%s", i == (page ? 1 : 0) ? "Open the folder" : "Copy the path");
        break;
    }
    case TB_POP_NONE:
    case TB_POP_CONFIRM_DELETE:
    case TB_POP_CONFIRM_TRANSCRIBE:
    default: break;
    }
}

static int popup_count(const tb_view *v)
{
    switch (v->popup) {
    case TB_POP_MIC: return v->st->nsources;
    case TB_POP_APPS: return v->st->napps + 1;
    case TB_POP_FORMATS:
    case TB_POP_CONVERT: return v->st->nformats;
    case TB_POP_LANGUAGE: return tb_lang_count();
    case TB_POP_HELP: return HELP_LINES;
    case TB_POP_SHARE: return 4;
    case TB_POP_SHARED: return v->share_page && v->share_page[0] ? 3 : 2;
    case TB_POP_NONE:
    case TB_POP_CONFIRM_DELETE:
    case TB_POP_CONFIRM_TRANSCRIBE:
    default: return 0;
    }
}

static void draw_popup(tb_term *t, tb_rect screen, const tb_view *v, tb_hits *hits)
{
    static const char *const TITLES[] = {"", "microphone", "apps", "format", "language", "keys", "delete", "save a copy as", "share", "shared", "transcribe"};
    int n = popup_count(v);
    char row[320];
    int wid = 0;
    /* the share popup opens with a line of what the files hold: dim, not an item */
    static const char SHARE_NOTE[] = "The files hold the audio and the transcript with speaker names.";
    int lead = v->popup == TB_POP_SHARE ? 1 : 0;
    if (lead) wid = (int)sizeof SHARE_NOTE - 1;
    char confirm[300];
    static const char AGAIN_NOTE[] = "The current transcript and the names you gave are replaced.";
    bool ask = v->popup == TB_POP_CONFIRM_DELETE || v->popup == TB_POP_CONFIRM_TRANSCRIBE;
    if (ask) {
        char nm[128];
        tbv_copy_cells(nm, sizeof nm, v->confirm_name ? v->confirm_name : "this recording", 100);
        if (v->popup == TB_POP_CONFIRM_DELETE) snprintf(confirm, sizeof confirm, "Move \"%s\" to the trash?", nm);
        else snprintf(confirm, sizeof confirm, "Write \"%s\" down again?", nm);
        wid = tb_utf8_cells(confirm);
        if (v->popup == TB_POP_CONFIRM_TRANSCRIBE) wid = imax(wid, (int)sizeof AGAIN_NOTE - 1);
        n = 2;
    }
    for (int i = 0; i < n && !ask; i++) {
        popup_row(row, sizeof row, v, i);
        wid = imax(wid, tb_utf8_cells(row));
    }
    wid = imax(wid, 36);
    int w = imin(wid + 6, screen.w - 2), h = imin(n + lead + 2 + (v->popup == TB_POP_CONFIRM_TRANSCRIBE ? 1 : 0), screen.h - 2);
    if (w < 8 || h < 3) return;
    tb_rect r = {screen.x + (screen.w - w) / 2, screen.y + (screen.h - h) / 2, w, h};
    tbv_clear(t, r);
    hits->clip = screen;
    tbv_hit_top(hits, screen, TB_H_NONE, 0); /* the screen under the popup does not take clicks */
    tbv_hit_top(hits, r, TB_H_NONE, 0);
    tb_box(t, r, TB_C_ACCENT, TITLES[v->popup], tb_grad(0.35f), tb_grad(0.95f));
    tb_rect in = tbv_inner(r);
    if (ask) {
        tb_text(t, in, in.x + 1, in.y, confirm, TB_C_TEXT, 0);
        if (v->popup == TB_POP_CONFIRM_TRANSCRIBE) {
            if (in.h > 1) tb_text(t, in, in.x + 1, in.y + 1, AGAIN_NOTE, TB_C_TEXT, 0);
            if (in.h > 2) tb_text(t, in, in.x + 1, in.y + 2, "t or Enter to confirm, Esc to cancel", TB_C_DIM, 0);
        } else if (in.h > 1) {
            tb_text(t, in, in.x + 1, in.y + 1, "Delete again to confirm, Esc to cancel", TB_C_DIM, 0);
        }
        return;
    }
    if (lead && in.h > 0) {
        tb_text(t, in, in.x + 1, in.y, SHARE_NOTE, TB_C_DIM, 0);
        in.y += lead;
        in.h -= lead;
    }
    int first = 0;
    if (v->popup == TB_POP_HELP) first = clampi(v->popup_sel, 0, imax(0, n - in.h));
    else if (n > in.h) first = clampi(v->popup_sel - in.h / 2, 0, n - in.h);
    for (int j = 0; j < in.h && first + j < n; j++) {
        int i = first + j;
        popup_row(row, sizeof row, v, i);
        bool sel = v->popup != TB_POP_HELP && i == v->popup_sel;
        if (sel) tb_text(t, in, in.x, in.y + j, "\xe2\x96\xb8", TB_C_ACCENT, TB_A_BOLD);
        tb_text(t, in, in.x + 2, in.y + j, row, sel ? TB_C_WHITE : TB_C_TEXT, sel ? TB_A_BOLD : 0);
        if (v->popup != TB_POP_HELP) tbv_hit_top(hits, (tb_rect){in.x, in.y + j, in.w, 1}, TB_H_POPUP_ITEM, i);
    }
}

/* ---------------------------------------------------------------- the whole screen */

static void draw_card(tb_term *t, tb_rect r, const tb_view *v)
{
    /* too small for the panels: the logo, the state with the clock (a recording stays visible), the microphone's
     * meter, the keys, and what to do. By importance when even that does not fit, centred in the rows there are. */
    enum { C_LOGO, C_GAP1, C_STATE, C_MIC, C_GAP2, C_KEYS, C_BIGGER, C_N };
    static const int PRIO[C_N] = {3, 6, 1, 2, 7, 4, 5}; /* 1 first */
    char state[96], bigger[64];
    tb_rgb sc;
    state_text(v, state, sizeof state, &sc);
    snprintf(bigger, sizeof bigger, r.w >= 22 ? "make me bigger (%dx%d)" : "bigger: %dx%d", 60, 18);
    const char *keys = v->st->state == TB_IDLE ? (r.w >= 28 ? "r record \xc2\xb7 ? help \xc2\xb7 q quit" : "r record \xc2\xb7 q quit")
                                                : (r.w >= 28 ? "r stop \xc2\xb7 p pause \xc2\xb7 q quit" : "r stop \xc2\xb7 p pause");
    bool on[C_N] = {false};
    int rows = 0;
    for (int p = 1; p <= 7 && rows < r.h; p++)
        for (int i = 0; i < C_N; i++)
            if (PRIO[i] == p && rows < r.h) {
                on[i] = true;
                rows++;
            }
    int y = r.y + (r.h - rows) / 2;
    for (int i = 0; i < C_N; i++) {
        if (!on[i]) continue;
        switch (i) {
        case C_LOGO: {
            int x = r.x + (r.w - 11) / 2;
            tb_logo_draw(t, (tb_rect){x, y, 3, 1}, v->now, v->st->state, 0.0f);
            tbv_gtext(t, r, x + 4, y, "TAPEBOX", tb_grad(0.2f), tb_grad(1.0f), TB_A_BOLD);
            break;
        }
        case C_STATE: {
            int sw = tb_utf8_cells(state);
            tb_text(t, r, r.x + (r.w > sw ? (r.w - sw) / 2 : 0), y, state, sc, TB_A_BOLD);
            break;
        }
        case C_MIC: {
            int mw = r.w - 6 > 16 ? 16 : r.w - 6;
            int x = r.x + (r.w - (mw + 4)) / 2;
            x = x < r.x ? r.x : x;
            tb_text(t, r, x, y, "MIC ", TB_C_ACCENT, TB_A_BOLD);
            if (mw > 0) mic_meter(t, r, x + 4, y, mw, v);
            break;
        }
        case C_KEYS: tb_text(t, r, r.x + (r.w - tb_utf8_cells(keys)) / 2, y, keys, TB_C_TEXT, 0); break;
        case C_BIGGER: tb_text(t, r, r.x + (r.w - tb_utf8_cells(bigger)) / 2, y, bigger, TB_C_DIM, 0); break;
        default: break; /* a blank row */
        }
        y++;
    }
}

void tb_view_draw(tb_term *t, const tb_layout *l, tb_view *v, tb_hits *hits)
{
    hits->n = 0;
    hits->clip = (tb_rect){0, 0, 0, 0};
    if (l->size == TB_TINY) {
        if (l->shown[TB_P_HEADER]) draw_card(t, l->p[TB_P_HEADER], v);
        return;
    }
    tb_rect screen = {0, 0, l->p[TB_P_FOOTER].w, l->p[TB_P_FOOTER].y + 1};
    tb_box(t, screen, tb_mix(TB_C_DIM, TB_C_ACCENT, 0.4f), NULL, TB_C_DIM, TB_C_DIM);
    hits->clip = l->p[TB_P_HEADER];
    draw_header(t, l->p[TB_P_HEADER], v, hits, l);
    if (l->shown[TB_P_DECK]) {
        hits->clip = l->p[TB_P_DECK];
        draw_deck(t, l->p[TB_P_DECK], v, hits);
    }
    if (l->shown[TB_P_LOGO]) tb_logo_draw(t, l->p[TB_P_LOGO], v->now, v->st->state, out_level(v));
    if (l->shown[TB_P_MIX]) tbv_mix_draw(t, l->p[TB_P_MIX], v, l->big_mix);
    if (l->shown[TB_P_MIXER]) tbv_mixer_draw(t, l->p[TB_P_MIXER], v, hits, l->mixer_rows);
    if (l->shown[TB_P_RES]) tbv_res_draw(t, l->p[TB_P_RES], v);
    if (l->shown[TB_P_RECS]) {
        hits->clip = l->p[TB_P_RECS];
        tbv_recs_draw(t, l->p[TB_P_RECS], v, hits);
    }
    if (l->shown[TB_P_TRANSCRIPT]) {
        hits->clip = l->p[TB_P_TRANSCRIPT];
        tbv_transcript_draw(t, l->p[TB_P_TRANSCRIPT], v, hits);
    }
    draw_footer(t, l->p[TB_P_FOOTER], v);
    if (v->popup != TB_POP_NONE) draw_popup(t, screen, v, hits);
}
