/* term: cell grids, the frame diff, drawing helpers. See term.h. */
#include "term.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* A cell costs at most: cursor move (14) + SGR with every attribute and both colours (46) + a glyph (4). */
#define CELL_MAX 64
#define FRAME_SLACK 128 /* sync begin/end, the clear of a full repaint, the NUL */
#define SIZE_MAX_CELLS 10000

static const tb_rgb STOPS[5] = {{40, 10, 70}, {110, 40, 200}, {190, 70, 230}, {255, 110, 200}, {120, 220, 255}};

/* ---- UTF-8 ---- */

/* Decodes one character at s (s[0] != 0); returns the bytes it takes (>= 1). Invalid bytes: U+FFFD, 1 byte. */
static int utf8_decode(const char *s, uint32_t *cp)
{
    const unsigned char *u = (const unsigned char *)s;
    int n;
    uint32_t c, min;
    if (u[0] < 0x80) {
        *cp = u[0];
        return 1;
    }
    if (u[0] >= 0xC2 && u[0] <= 0xDF) { n = 2; c = u[0] & 0x1Fu; min = 0x80; }
    else if (u[0] >= 0xE0 && u[0] <= 0xEF) { n = 3; c = u[0] & 0x0Fu; min = 0x800; }
    else if (u[0] >= 0xF0 && u[0] <= 0xF4) { n = 4; c = u[0] & 0x07u; min = 0x10000; }
    else goto bad;
    for (int i = 1; i < n; i++) {
        if ((u[i] & 0xC0) != 0x80) goto bad; /* also catches the terminating NUL */
        c = (c << 6) | (u[i] & 0x3Fu);
    }
    if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) goto bad;
    *cp = c;
    return n;
bad:
    *cp = 0xFFFD;
    return 1;
}

/* Display width of a code point: enough for the glyphs and labels we draw, not a full wcwidth. */
static int cp_width(uint32_t c)
{
    if (c < 0x20 || (c >= 0x7F && c < 0xA0)) return 0;
    if ((c >= 0x0300 && c <= 0x036F) || (c >= 0x200B && c <= 0x200F) || (c >= 0xFE00 && c <= 0xFE0F) ||
        (c >= 0x20D0 && c <= 0x20FF) || c == 0xFEFF)
        return 0;
    if ((c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF && c != 0x303F) ||
        (c >= 0xAC00 && c <= 0xD7A3) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE6F) ||
        (c >= 0xFF00 && c <= 0xFF60) || (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1F64F) ||
        (c >= 0x1F900 && c <= 0x1F9FF) || (c >= 0x20000 && c <= 0x3FFFD))
        return 2;
    return 1;
}

int tb_utf8_cells(const char *s)
{
    int n = 0;
    while (s && *s) {
        uint32_t cp;
        int len = utf8_decode(s, &cp);
        n += cp_width(cp);
        s += len;
    }
    return n;
}

/* ---- grids ---- */

static void cell_blank(tb_cell *c)
{
    memset(c, 0, sizeof *c);
    c->ch[0] = ' ';
}

static void grid_free(tb_grid *g)
{
    free(g->cells);
    g->cells = NULL;
    g->w = g->h = 0;
}

static bool grid_alloc(tb_grid *g, int w, int h)
{
    g->cells = calloc((size_t)w * (size_t)h, sizeof *g->cells);
    if (!g->cells) return false;
    g->w = w;
    g->h = h;
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) cell_blank(&g->cells[i]);
    return true;
}

static bool term_alloc(tb_term *t, int w, int h)
{
    if (w < 1 || h < 1 || w > SIZE_MAX_CELLS || h > SIZE_MAX_CELLS) return false;
    size_t cap = (size_t)w * (size_t)h * CELL_MAX + FRAME_SLACK;
    tb_term n;
    memset(&n, 0, sizeof n);
    n.out = malloc(cap);
    if (!n.out || !grid_alloc(&n.front, w, h) || !grid_alloc(&n.back, w, h)) {
        free(n.out);
        grid_free(&n.front);
        grid_free(&n.back);
        return false;
    }
    n.out_cap = cap;
    n.out[0] = '\0';
    n.default_bg = t->default_bg;
    n.full = true;
    *t = n;
    return true;
}

bool tb_term_init(tb_term *t, int w, int h)
{
    memset(t, 0, sizeof *t);
    return term_alloc(t, w, h);
}

bool tb_term_resize(tb_term *t, int w, int h)
{
    tb_term old = *t;
    if (!term_alloc(t, w, h)) {
        *t = old;
        return false;
    }
    free(old.out);
    grid_free(&old.front);
    grid_free(&old.back);
    return true;
}

void tb_term_free(tb_term *t)
{
    free(t->out);
    grid_free(&t->front);
    grid_free(&t->back);
    memset(t, 0, sizeof *t);
}

void tb_term_clear(tb_term *t)
{
    for (size_t i = 0; i < (size_t)t->back.w * (size_t)t->back.h; i++) cell_blank(&t->back.cells[i]);
}

/* ---- the frame ---- */

typedef struct {
    bool valid;
    tb_rgb fg, bg;
    bool bg_set;
    uint8_t attr;
} sgr_state;

static char *put_num(char *o, unsigned v)
{
    if (v >= 100) *o++ = (char)('0' + v / 100);
    if (v >= 10) *o++ = (char)('0' + v / 10 % 10);
    *o++ = (char)('0' + v % 10);
    return o;
}

static char *put_str(char *o, const char *s)
{
    size_t n = strlen(s);
    memcpy(o, s, n);
    return o + n;
}

static char *put_rgb(char *o, unsigned sel, tb_rgb c)
{
    o = put_num(o, sel);
    o = put_str(o, ";2;");
    o = put_num(o, c.r);
    *o++ = ';';
    o = put_num(o, c.g);
    *o++ = ';';
    o = put_num(o, c.b);
    return o;
}

/* Moves the terminal's graphic state to the cell's with one SGR sequence (or none). A space shows no
 * foreground, so it keeps whatever colour is set: runs of blanks cost nothing. */
static char *sgr_to(char *o, sgr_state *cur, const tb_cell *c)
{
    bool blank = c->ch[0] == ' ' && c->ch[1] == '\0' && !(c->attr & (TB_A_UNDER | TB_A_REVERSE));
    bool reset = !cur->valid || cur->attr != c->attr;
    char *start = o;
    char *p = put_str(o, "\x1b[");
    char *params = p;
    if (reset) {
        *p++ = '0';
        if (c->attr & TB_A_BOLD) p = put_str(p, ";1");
        if (c->attr & TB_A_DIM) p = put_str(p, ";2");
        if (c->attr & TB_A_UNDER) p = put_str(p, ";4");
        if (c->attr & TB_A_REVERSE) p = put_str(p, ";7");
        *p++ = ';';
        p = put_rgb(p, 38, c->fg);
        cur->fg = c->fg;
        if (c->bg_set) {
            *p++ = ';';
            p = put_rgb(p, 48, c->bg);
        }
        cur->bg = c->bg;
        cur->bg_set = c->bg_set;
        cur->attr = c->attr;
        cur->valid = true;
    } else {
        if (!blank && memcmp(&cur->fg, &c->fg, sizeof c->fg) != 0) {
            p = put_rgb(p, 38, c->fg);
            cur->fg = c->fg;
        }
        if (c->bg_set != cur->bg_set || (c->bg_set && memcmp(&cur->bg, &c->bg, sizeof c->bg) != 0)) {
            if (p != params) *p++ = ';';
            if (c->bg_set) p = put_rgb(p, 48, c->bg);
            else p = put_num(p, 49);
            cur->bg = c->bg;
            cur->bg_set = c->bg_set;
        }
    }
    if (p == params) return start; /* nothing to say */
    *p++ = 'm';
    return p;
}

size_t tb_term_frame(tb_term *t)
{
    char *o = t->out;
    char *end = t->out + t->out_cap - FRAME_SLACK; /* room for the closing sequence is always left */
    sgr_state cur = {0};
    int w = t->back.w, h = t->back.h;
    int cx = -1, cy = -1;
    o = put_str(o, "\x1b[?2026h");
    if (t->full) o = put_str(o, "\x1b[0m\x1b[2J");
    for (int y = 0; y < h; y++) {
        const tb_cell *b = &t->back.cells[(size_t)y * (size_t)w];
        tb_cell *f = &t->front.cells[(size_t)y * (size_t)w];
        for (int x = 0; x < w; x++) {
            if (b[x].ch[0] == '\0') continue; /* the right half of a wide character: drawn with its left half */
            if (!t->full && memcmp(&b[x], &f[x], sizeof b[x]) == 0) continue;
            if (o > end) goto done; /* cannot happen with the buffer's sizing; never write past it */
            if (cx != x || cy != y) {
                o = put_str(o, "\x1b[");
                o = put_num(o, (unsigned)y + 1u);
                *o++ = ';';
                o = put_num(o, (unsigned)x + 1u);
                *o++ = 'H';
            }
            o = sgr_to(o, &cur, &b[x]);
            size_t len = strlen(b[x].ch);
            memcpy(o, b[x].ch, len);
            o += len;
            cx = x + ((x + 1 < w && b[x + 1].ch[0] == '\0') ? 2 : 1);
            cy = y;
            if (cx >= w) cx = -1; /* the cursor waits at the margin: always address the next row */
        }
    }
done:
    o = put_str(o, "\x1b[?2026l");
    *o = '\0';
    memcpy(t->front.cells, t->back.cells, (size_t)w * (size_t)h * sizeof *t->back.cells);
    t->full = false;
    t->out_len = (size_t)(o - t->out);
    return t->out_len;
}

/* ---- drawing ---- */

static tb_rect rect_clip(tb_rect a, tb_rect b) /* intersection; w/h 0 when empty. 64-bit: callers pass anything */
{
    int64_t x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
    int64_t ax1 = (int64_t)a.x + a.w, bx1 = (int64_t)b.x + b.w, ay1 = (int64_t)a.y + a.h, by1 = (int64_t)b.y + b.h;
    int64_t x1 = ax1 < bx1 ? ax1 : bx1, y1 = ay1 < by1 ? ay1 : by1;
    tb_rect r = {0, 0, 0, 0};
    if (a.w <= 0 || a.h <= 0 || b.w <= 0 || b.h <= 0 || x1 <= x0 || y1 <= y0) return r;
    r.x = (int)x0;
    r.y = (int)y0;
    r.w = (int)(x1 - x0);
    r.h = (int)(y1 - y0);
    return r;
}

static tb_rect grid_rect(const tb_term *t)
{
    tb_rect r = {0, 0, t->back.w, t->back.h};
    return r;
}

static tb_cell *cell_at(tb_term *t, int x, int y)
{
    return &t->back.cells[(size_t)y * (size_t)t->back.w + (size_t)x];
}

/* About to overwrite (x,y): if it is half of a wide character, the other half becomes a space. */
static void unwide(tb_term *t, int x, int y)
{
    tb_cell *c = cell_at(t, x, y);
    if (c->ch[0] == '\0' && x > 0) {
        tb_cell *p = cell_at(t, x - 1, y);
        memset(p->ch, 0, sizeof p->ch);
        p->ch[0] = ' ';
    } else if (x + 1 < t->back.w && c[1].ch[0] == '\0') {
        memset(c[1].ch, 0, sizeof c[1].ch);
        c[1].ch[0] = ' ';
    }
}

/* One glyph (len bytes, wd cells wide) at (x,y) if it fits in clip (and so in the grid). Returns wd or 0. */
static int put_glyph(tb_term *t, tb_rect clip, int x, int y, const char *g, size_t len, int wd, tb_rgb fg, uint8_t attr)
{
    tb_rect c = rect_clip(clip, grid_rect(t));
    if (y < c.y || y >= c.y + c.h || x < c.x || x + wd > c.x + c.w) return 0;
    for (int i = 0; i < wd; i++) unwide(t, x + i, y);
    tb_cell *cell = cell_at(t, x, y);
    memset(cell->ch, 0, sizeof cell->ch);
    memcpy(cell->ch, g, len);
    cell->fg = fg;
    cell->attr = attr;
    if (wd == 2) {
        tb_cell *r = cell_at(t, x + 1, y);
        memset(r->ch, 0, sizeof r->ch);
        r->fg = fg;
        r->attr = attr;
    }
    return wd;
}

/* Writes a string; col advances even where the clip hides the text, so a left-clipped label stays aligned. */
static int text_grad(tb_term *t, tb_rect clip, int x, int y, const char *s, tb_rgb from, tb_rgb to, uint8_t attr)
{
    int total = tb_utf8_cells(s), col = 0, written = 0;
    tb_rect c = rect_clip(clip, grid_rect(t));
    while (*s) {
        uint32_t cp;
        int len = utf8_decode(s, &cp);
        int wd = cp_width(cp);
        const char *g = s;
        char bad[4] = "?";
        if (cp == 0xFFFD && len == 1 && (unsigned char)*s >= 0x80) {
            g = bad;
            wd = 1;
        }
        s += len;
        if (wd == 0) continue;
        if ((int64_t)x + col >= (int64_t)c.x + c.w) break;
        float f = total > 1 ? (float)col / (float)(total - 1) : 0.0f;
        if (x + col >= c.x)
            written += put_glyph(t, c, x + col, y, g, g == bad ? 1 : (size_t)len, wd, tb_mix(from, to, f), attr);
        col += wd;
    }
    return written;
}

void tb_put(tb_term *t, int x, int y, const char *utf8, tb_rgb fg, uint8_t attr)
{
    tb_text(t, grid_rect(t), x, y, utf8, fg, attr);
}

int tb_text(tb_term *t, tb_rect clip, int x, int y, const char *utf8, tb_rgb fg, uint8_t attr)
{
    if (!utf8) return 0;
    return text_grad(t, clip, x, y, utf8, fg, fg, attr);
}

void tb_fill_bg(tb_term *t, tb_rect r, tb_rgb bg)
{
    r = rect_clip(r, grid_rect(t));
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w; x++) {
            tb_cell *c = cell_at(t, x, y);
            c->bg = bg;
            c->bg_set = true;
        }
}

void tb_box_ex(tb_term *t, tb_rect r, tb_rgb border, const char *title, tb_rgb title_from, tb_rgb title_to, bool heavy)
{
    if (r.w < 2 || r.h < 2) return;
    tb_rect all = grid_rect(t);
    int x1 = r.x + r.w - 1, y1 = r.y + r.h - 1;
    for (int x = r.x + 1; x < x1; x++) {
        tb_text(t, all, x, r.y, heavy ? "\xe2\x94\x81" : "\xe2\x94\x80", border, 0); /* ─ ━ */
        tb_text(t, all, x, y1, heavy ? "\xe2\x94\x81" : "\xe2\x94\x80", border, 0);
    }
    for (int y = r.y + 1; y < y1; y++) {
        tb_text(t, all, r.x, y, heavy ? "\xe2\x94\x83" : "\xe2\x94\x82", border, 0); /* │ ┃ */
        tb_text(t, all, x1, y, heavy ? "\xe2\x94\x83" : "\xe2\x94\x82", border, 0);
    }
    tb_text(t, all, r.x, r.y, heavy ? "\xe2\x94\x8f" : "\xe2\x95\xad", border, 0); /* ╭ ┏ */
    tb_text(t, all, x1, r.y, heavy ? "\xe2\x94\x93" : "\xe2\x95\xae", border, 0);  /* ╮ */
    tb_text(t, all, r.x, y1, heavy ? "\xe2\x94\x97" : "\xe2\x95\xb0", border, 0);  /* ╰ */
    tb_text(t, all, x1, y1, heavy ? "\xe2\x94\x9b" : "\xe2\x95\xaf", border, 0);   /* ╯ */
    if (title && *title) {
        tb_rect line = {r.x + 2, r.y, r.w - 4, 1}; /* leaves the corner and one rule cell on each side */
        tb_text(t, line, r.x + 2, r.y, " ", border, 0);
        int n = tb_utf8_cells(title);
        text_grad(t, line, r.x + 3, r.y, title, title_from, title_to, TB_A_BOLD);
        tb_text(t, line, r.x + 3 + n, r.y, " ", border, 0);
    }
}

void tb_box(tb_term *t, tb_rect r, tb_rgb border, const char *title, tb_rgb title_from, tb_rgb title_to)
{
    tb_box_ex(t, r, border, title, title_from, title_to, false);
}

tb_rgb tb_mix(tb_rgb a, tb_rgb b, float t)
{
    if (!(t > 0.0f)) t = 0.0f; /* NaN too */
    if (t > 1.0f) t = 1.0f;
    tb_rgb o;
    o.r = (uint8_t)((float)a.r + ((float)b.r - (float)a.r) * t + 0.5f);
    o.g = (uint8_t)((float)a.g + ((float)b.g - (float)a.g) * t + 0.5f);
    o.b = (uint8_t)((float)a.b + ((float)b.b - (float)a.b) * t + 0.5f);
    return o;
}

tb_rgb tb_grad(float t)
{
    if (!(t > 0.0f)) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    float s = t * 4.0f;
    int i = (int)s;
    if (i > 3) i = 3;
    return tb_mix(STOPS[i], STOPS[i + 1], s - (float)i);
}

static float clamp01(float v)
{
    if (!(v > 0.0f)) return 0.0f;
    return v > 1.0f ? 1.0f : v;
}

static tb_rgb colour_at(tb_rgb (*color)(float, void *), void *ctx, float height)
{
    return color ? color(height, ctx) : tb_grad(height);
}

/* dot bits by row from the top: left column dots 1,2,3,7; right column dots 4,5,6,8 */
static const unsigned LEFT_DOT[4] = {0x01, 0x02, 0x04, 0x40};
static const unsigned RIGHT_DOT[4] = {0x08, 0x10, 0x20, 0x80};

void tb_braille_area(tb_term *t, tb_rect r, const float *v, int n, tb_rgb (*color)(float, void *), void *ctx)
{
    tb_rect all = grid_rect(t);
    if (r.w <= 0 || r.h <= 0 || r.h > SIZE_MAX_CELLS) return;
    for (int cx = 0; cx < r.w; cx++) {
        int dots[2] = {0, 0}; /* dots lit in the left / right dot column of this cell column, from the bottom */
        for (int s = 0; s < 2; s++) {
            int i = cx * 2 + s;
            if (v && i < n) dots[s] = (int)ceilf(clamp01(v[i]) * (float)(4 * r.h));
        }
        for (int cy = 0; cy < r.h; cy++) {
            int below = (r.h - 1 - cy) * 4; /* dot rows under this cell */
            unsigned bits = 0;
            for (int k = 0; k < 4; k++) { /* k = dot row from the top; its height from the bottom is below + 3 - k */
                if (dots[0] > below + 3 - k) bits |= LEFT_DOT[k];
                if (dots[1] > below + 3 - k) bits |= RIGHT_DOT[k];
            }
            if (!bits) continue;
            uint32_t cp = 0x2800u + bits;
            char g[4] = {(char)(0xE0 | (cp >> 12)), (char)(0x80 | ((cp >> 6) & 0x3F)), (char)(0x80 | (cp & 0x3F)), 0};
            float height = ((float)(r.h - 1 - cy) + 0.5f) / (float)r.h;
            put_glyph(t, all, r.x + cx, r.y + cy, g, 3, 1, colour_at(color, ctx, height), 0);
        }
    }
}

static const char *const VEIGHTH[8] = {"\xe2\x96\x81", "\xe2\x96\x82", "\xe2\x96\x83", "\xe2\x96\x84",
                                       "\xe2\x96\x85", "\xe2\x96\x86", "\xe2\x96\x87", "\xe2\x96\x88"}; /* ▁..█ */
static const char *const HEIGHTH[8] = {"\xe2\x96\x8f", "\xe2\x96\x8e", "\xe2\x96\x8d", "\xe2\x96\x8c",
                                       "\xe2\x96\x8b", "\xe2\x96\x8a", "\xe2\x96\x89", "\xe2\x96\x88"}; /* ▏..█ */

/* eighths to draw out of 8*cells: rounded, but a non-zero fill always shows something */
static int eighths(float fill, int cells)
{
    float f = clamp01(fill);
    int e = (int)lroundf(f * 8.0f * (float)cells);
    if (e == 0 && f > 0.0f) e = 1;
    return e;
}

void tb_vbar(tb_term *t, tb_rect r, float fill, tb_rgb (*color)(float, void *), void *ctx)
{
    tb_rect all = grid_rect(t);
    if (r.w <= 0 || r.h <= 0 || r.h > SIZE_MAX_CELLS) return;
    int total = eighths(fill, r.h);
    for (int cy = 0; cy < r.h; cy++) {
        int j = r.h - 1 - cy; /* cells under this one */
        int e = total - 8 * j;
        if (e < 0) e = 0;
        if (e > 8) e = 8;
        tb_rgb c = colour_at(color, ctx, ((float)j + 0.5f) / (float)r.h);
        for (int cx = 0; cx < r.w; cx++) {
            if (e == 0) put_glyph(t, all, r.x + cx, r.y + cy, " ", 1, 1, c, 0);
            else put_glyph(t, all, r.x + cx, r.y + cy, VEIGHTH[e - 1], 3, 1, c, 0);
        }
    }
}

void tb_hbar(tb_term *t, tb_rect r, float fill, tb_rgb fg)
{
    tb_rect all = grid_rect(t);
    if (r.w <= 0 || r.h <= 0 || r.w > SIZE_MAX_CELLS) return;
    int total = eighths(fill, r.w);
    for (int cx = 0; cx < r.w; cx++) {
        int e = total - 8 * cx;
        if (e < 0) e = 0;
        if (e > 8) e = 8;
        for (int cy = 0; cy < r.h; cy++) {
            if (e == 0) put_glyph(t, all, r.x + cx, r.y + cy, " ", 1, 1, fg, 0);
            else put_glyph(t, all, r.x + cx, r.y + cy, HEIGHTH[e - 1], 3, 1, fg, 0);
        }
    }
}
