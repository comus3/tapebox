#include "logo.h"

#include <math.h>
#include <string.h>

#include "uicolor.h"

/* ---------------------------------------------------------------- the cassette's shape (model units) */

#define CW 10.0 /* width, height, depth */
#define CH 6.2
#define CD 1.1
#define HOLE_R 0.95
#define HOLE_X 2.55
#define HOLE_Y 0.55
#define K2 22.0 /* the viewer's distance */
#define PI 3.14159265358979323846

static const char RAMP[] = " .,-~:;=!*#$@";
#define RAMP_N ((int)sizeof RAMP - 1)

enum kind { K_BODY, K_LABEL, K_WINDOW, K_FOOT, K_EDGE, K_REEL };

static bool in_hole(double x, double y)
{
    double a = x + HOLE_X, b = x - HOLE_X, c = y - HOLE_Y;
    return a * a + c * c < HOLE_R * HOLE_R || b * b + c * c < HOLE_R * HOLE_R;
}

static enum kind kind_front(double x, double y)
{
    if (-1.3 < x && x < 1.3 && 0.05 < y && y < 1.05) return K_WINDOW;
    if (-4.4 < x && x < 4.4 && -0.35 < y && y < 2.35) return K_LABEL;
    if (y < -1.6 && fabs(x) < 3.2 + (y + 3.1) * 0.6) return K_FOOT;
    return K_BODY;
}

/* ---------------------------------------------------------------- the canvas */

typedef struct {
    int cols, rows;
    double k1;
    double ca, sa, cb, sb; /* tilt (around x) and spin (around y) */
    enum tb_state st;
    float level;
    float z[TB_LOGO_CASSETTE_H][TB_LOGO_CASSETTE_W]; /* 1/z of what is drawn there (0: nothing) */
    char ch[TB_LOGO_CASSETTE_H][TB_LOGO_CASSETTE_W];
    tb_rgb col[TB_LOGO_CASSETTE_H][TB_LOGO_CASSETTE_W];
} canvas;

static tb_rgb kind_colour(const canvas *c, enum kind k, double lum)
{
    float t = (float)((lum + 1.0) / 2.0);
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    bool rec = c->st == TB_RECORDING;
    switch (k) {
    case K_LABEL: return tb_mix(tb_grad(0.95f), TB_C_WHITE, 0.15f * t);
    case K_WINDOW: return tb_mix((tb_rgb){30, 20, 50}, tb_grad(0.5f), t * 0.6f);
    case K_REEL: return rec ? tb_mix(TB_C_REC, TB_C_WHITE, 0.3f * c->level) : tb_grad(0.75f);
    case K_EDGE:
        if (rec) return tb_mix(tb_grad(0.4f + 0.5f * t), TB_C_REC, 0.55f);
        return tb_grad(0.15f + 0.75f * t);
    case K_BODY:
    case K_FOOT:
    default: return tb_grad(0.15f + 0.75f * t);
    }
}

/* one surface point: rotated, projected, kept when it is the nearest in its cell */
static void plot(canvas *c, double x, double y, double z, double nx, double ny, double nz, enum kind k)
{
    double x1 = x * c->cb + z * c->sb, z1 = -x * c->sb + z * c->cb;
    double y2 = y * c->ca - z1 * c->sa, z2 = y * c->sa + z1 * c->ca;
    double nx1 = nx * c->cb + nz * c->sb, nz1 = -nx * c->sb + nz * c->cb;
    double ny2 = ny * c->ca - nz1 * c->sa, nz2 = ny * c->sa + nz1 * c->ca;
    double ooz = 1.0 / (z2 + K2);
    double fx = (double)c->cols / 2.0 + c->k1 * ooz * x1, fy = (double)c->rows / 2.0 - c->k1 * ooz * y2 * 0.5;
    if (!(fx > -1.0 && fx < (double)c->cols && fy > -1.0 && fy < (double)c->rows)) return;
    int xp = (int)fx, yp = (int)fy; /* truncation toward zero, as the reference: -0.5 lands in cell 0 */
    if (xp < 0 || yp < 0 || xp >= c->cols || yp >= c->rows || ooz <= (double)c->z[yp][xp]) return;
    double lum = nx1 * 0.0 + ny2 * 0.7 + nz2 * -0.7; /* the light comes from above, in front */
    c->z[yp][xp] = (float)ooz;
    int li = (int)((lum + 0.15) * 9.0);
    li = li < 0 ? 0 : li > RAMP_N - 1 ? RAMP_N - 1 : li;
    c->ch[yp][xp] = li ? RAMP[li] : '.';
    c->col[yp][xp] = kind_colour(c, k, lum);
}

/* the front and back faces: a rounded rectangle with the two reel windows cut out */
static void faces(canvas *c)
{
    const double step = 0.07;
    for (double y = -CH / 2; y <= CH / 2; y += step)
        for (double x = -CW / 2; x <= CW / 2; x += step) {
            double cx = fmax(fabs(x) - (CW / 2 - 0.5), 0.0), cy = fmax(fabs(y) - (CH / 2 - 0.5), 0.0);
            if (cx * cx + cy * cy > 0.25 || in_hole(x, y)) continue;
            plot(c, x, y, CD / 2, 0, 0, 1, kind_front(x, y));
            plot(c, x, y, -CD / 2, 0, 0, -1, K_BODY);
        }
}

/* a point of the outline: a superellipse, close to a rounded rectangle */
static void outline(int i, int n, double *px, double *py)
{
    double a = 2.0 * PI * (double)i / (double)n, co = cos(a), si = sin(a);
    *px = (CW / 2) * copysign(pow(fabs(co), 0.18), co);
    *py = (CH / 2) * copysign(pow(fabs(si), 0.18), si);
}

/* the sides, and the walls of the reel windows */
static void edges(canvas *c)
{
    const int n = 900;
    double px, py, qx, qy;
    outline(0, n, &px, &py);
    for (int i = 0; i < n; i++) {
        outline((i + 1) % n, n, &qx, &qy);
        double tx = qx - px, ty = qy - py, l = hypot(tx, ty);
        if (!(l > 0.0)) l = 1.0;
        for (double z = -CD / 2; z <= CD / 2; z += 0.12) plot(c, px, py, z, ty / l, -tx / l, 0, K_EDGE);
        px = qx;
        py = qy;
    }
    for (int h = 0; h < 2; h++) {
        double hx = h ? HOLE_X : -HOLE_X;
        for (int i = 0; i < 140; i++) {
            double a = 2.0 * PI * (double)i / 140.0;
            for (double z = -CD / 2; z <= CD / 2; z += 0.14)
                plot(c, hx + HOLE_R * cos(a), HOLE_Y + HOLE_R * sin(a), z, -cos(a), -sin(a), 0, K_EDGE);
        }
    }
}

/* the hubs inside the windows: a ring with 6 teeth, turned by `angle` */
static void reels(canvas *c, double angle)
{
    for (int h = 0; h < 2; h++) {
        double hx = h ? HOLE_X : -HOLE_X;
        for (double r = 0.18; r < 0.78; r += 0.07) {
            int cnt = (int)(40.0 * r) + 8;
            for (int i = 0; i < cnt; i++) {
                double a = 2.0 * PI * (double)i / (double)cnt;
                if (r > 0.42 || cos(6.0 * (a - angle)) > 0.55) plot(c, hx + r * cos(a), HOLE_Y + r * sin(a), 0.05, 0, 0, 1, K_REEL);
            }
        }
    }
}

/* a phase that stays precise however long the clock has run */
static double phase(double now, double speed)
{
    return fmod(now * speed, 2.0 * PI);
}

static void cassette(tb_term *t, tb_rect clip, int x0, int y0, int cols, int rows, double now, enum tb_state st, float level)
{
    canvas c;
    if (cols > TB_LOGO_CASSETTE_W) cols = TB_LOGO_CASSETTE_W;
    if (rows > TB_LOGO_CASSETTE_H) rows = TB_LOGO_CASSETTE_H;
    if (cols < 1 || rows < 1) return;
    memset(&c, 0, sizeof c);
    c.cols = cols;
    c.rows = rows;
    c.st = st;
    c.level = level;
    c.k1 = fmin((double)cols * K2 * 0.82 / CW, (double)rows * K2 * 0.82 * 2.0 / CH);
    double tilt, spin, reel;
    if (st == TB_RECORDING) {
        spin = phase(now, 1.6);
        reel = phase(now, 6.0);
        tilt = 0.35 + 0.1 * sin(phase(now, 0.9));
    } else if (st == TB_PAUSED) { /* facing you, rocking: the spin's wobble of the reference, as a function of time */
        spin = 0.12 * sin(phase(now, 5.0));
        reel = 0.0;
        tilt = 0.35 + 0.05 * sin(phase(now, 7.0));
    } else {
        spin = phase(now, 0.55);
        reel = phase(now, 0.8);
        tilt = 0.35 + 0.15 * sin(phase(now, 0.4));
    }
    c.ca = cos(tilt);
    c.sa = sin(tilt);
    c.cb = cos(spin);
    c.sb = sin(spin);
    faces(&c);
    edges(&c);
    reels(&c, reel);
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < cols; x++) {
            if (c.z[y][x] <= 0.0f) continue;
            char g[2] = {c.ch[y][x], 0};
            tb_text(t, clip, x0 + x, y0 + y, g, c.col[y][x], 0);
        }
}

/* ---------------------------------------------------------------- the names */

static const char *const FONT[7][5] = {
    {"#####", "  #  ", "  #  ", "  #  ", "  #  "}, /* T */
    {" ### ", "#   #", "#####", "#   #", "#   #"}, /* A */
    {"#### ", "#   #", "#### ", "#    ", "#    "}, /* P */
    {"#####", "#    ", "#### ", "#    ", "#####"}, /* E */
    {"#### ", "#   #", "#### ", "#   #", "#### "}, /* B */
    {" ### ", "#   #", "#   #", "#   #", " ### "}, /* O */
    {"#   #", " # # ", "  #  ", " # # ", "#   #"}, /* X */
};

static tb_rgb wave_colour(double wave, bool rec)
{
    tb_rgb c = tb_grad((float)(0.3 + 0.65 * wave));
    return rec ? tb_mix(c, TB_C_REC, 0.5f) : c;
}

static void wordmark(tb_term *t, tb_rect clip, int x0, int y0, double now, bool rec)
{
    double sp = phase(now, rec ? 4.0 : 1.6);
    for (int row = 0; row < TB_LOGO_WORD_H; row++)
        for (int i = 0; i < 7; i++)
            for (int j = 0; j < 5; j++) {
                if (FONT[i][row][j] != '#') continue;
                int gx = i * 6 + j;
                double wave = 0.5 + 0.5 * sin((double)gx * 0.18 - sp + (double)row * 0.3);
                tb_text(t, clip, x0 + gx, y0 + row, "\xe2\x96\x88", wave_colour(wave, rec), 0); /* █ */
            }
}

static void spaced_name(tb_term *t, tb_rect clip, int x0, int y, double now)
{
    static const char NAME[] = "T A P E B O X";
    double sp = phase(now, 3.0);
    for (int i = 0; NAME[i]; i++) {
        if (NAME[i] == ' ') continue;
        char g[2] = {NAME[i], 0};
        double wave = 0.5 + 0.5 * sin((double)i * 0.5 - sp);
        tb_text(t, clip, x0 + i, y, g, tb_grad((float)(0.3 + 0.65 * wave)), TB_A_BOLD);
    }
}

static void line(tb_term *t, tb_rect clip, int x0, int y, double now, enum tb_state st)
{
    static const char *const SPIN[4] = {"\xe2\x97\x90", "\xe2\x97\x93", "\xe2\x97\x91", "\xe2\x97\x92"}; /* ◐◓◑◒ */
    bool rec = st == TB_RECORDING;
    int k = (int)fmod(now * (rec ? 8.0 : 3.0), 4.0);
    k = k < 0 ? 0 : k > 3 ? 3 : k;
    tb_text(t, clip, x0, y, SPIN[k], rec ? TB_C_REC : tb_grad(0.8f), 0);
    static const char NAME[] = "TAPEBOX";
    double sp = phase(now, 3.0);
    for (int i = 0; NAME[i]; i++) {
        char g[2] = {NAME[i], 0};
        double wave = 0.5 + 0.5 * sin((double)i * 0.9 - sp);
        tb_text(t, clip, x0 + 2 + i, y, g, tb_grad((float)(0.3 + 0.65 * wave)), TB_A_BOLD);
    }
}

/* ---------------------------------------------------------------- forms */

enum tb_logo_form tb_logo_form(int w, int h)
{
    if (w >= TB_LOGO_WORD_W && h >= 7 + TB_LOGO_WORD_H + 1) return TB_LOGO_LARGE;
    if (w >= 30 && h >= 12) return TB_LOGO_MEDIUM;
    if (w >= 9 && h >= 1) return TB_LOGO_LINE;
    if (w >= 3 && h >= 1) return TB_LOGO_GLYPH;
    return TB_LOGO_NONE;
}

int tb_logo_rows(enum tb_logo_form f)
{
    switch (f) {
    case TB_LOGO_LARGE: return TB_LOGO_CASSETTE_H + 1 + TB_LOGO_WORD_H;
    case TB_LOGO_MEDIUM: return 13;
    case TB_LOGO_LINE:
    case TB_LOGO_GLYPH: return 1;
    case TB_LOGO_NONE:
    default: return 0;
    }
}

int tb_logo_cols(enum tb_logo_form f)
{
    switch (f) {
    case TB_LOGO_LARGE: return TB_LOGO_CASSETTE_W;
    case TB_LOGO_MEDIUM: return 30;
    case TB_LOGO_LINE: return 9;
    case TB_LOGO_GLYPH: return 3;
    case TB_LOGO_NONE:
    default: return 0;
    }
}

bool tb_logo_animated(enum tb_logo_form f)
{
    return f == TB_LOGO_LARGE || f == TB_LOGO_MEDIUM || f == TB_LOGO_LINE;
}

void tb_logo_draw(tb_term *t, tb_rect r, double now, enum tb_state st, float level)
{
    if (!isfinite(now)) now = 0.0;
    if (!(level > 0.0f)) level = 0.0f;
    if (level > 1.0f) level = 1.0f;
    bool rec = st == TB_RECORDING;
    switch (tb_logo_form(r.w, r.h)) {
    case TB_LOGO_LARGE: {
        int cols = r.w < TB_LOGO_CASSETTE_W ? r.w : TB_LOGO_CASSETTE_W;
        int rows = r.h - TB_LOGO_WORD_H - 1;
        rows = rows > TB_LOGO_CASSETTE_H ? TB_LOGO_CASSETTE_H : rows;
        int y = r.y + (r.h - (rows + 1 + TB_LOGO_WORD_H)) / 2;
        cassette(t, r, r.x + (r.w - cols) / 2, y, cols, rows, now, st, level);
        wordmark(t, r, r.x + (r.w - TB_LOGO_WORD_W) / 2, y + rows + 1, now, rec);
        break;
    }
    case TB_LOGO_MEDIUM: {
        int gap = r.h >= 13 ? 1 : 0;
        int y = r.y + (r.h - (12 + gap)) / 2;
        cassette(t, r, r.x + (r.w - 30) / 2, y, 30, 11, now, st, level);
        spaced_name(t, r, r.x + (r.w - 13) / 2, y + 11 + gap, now);
        break;
    }
    case TB_LOGO_LINE: line(t, r, r.x + (r.w - 9) / 2, r.y + (r.h - 1) / 2, now, st); break;
    case TB_LOGO_GLYPH: {
        int x = r.x + (r.w - 3) / 2, y = r.y + (r.h - 1) / 2;
        tb_text(t, r, x, y, "\xe2\x97\x89", TB_C_ACCENT, 0);
        tb_text(t, r, x + 1, y, "\xe2\x96\xb8", rec ? TB_C_REC : TB_C_TEXT, 0);
        tb_text(t, r, x + 2, y, "\xe2\x97\x89", TB_C_ACCENT, 0);
        break;
    }
    case TB_LOGO_NONE:
    default: break;
    }
}
