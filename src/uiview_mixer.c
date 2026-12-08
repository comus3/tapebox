/* the mix graph and the mixer strips */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "uiview_int.h"

#define MAX_COLS 256 /* a history ring holds 512 values: two dot columns per cell */

static const char *const STRIP_NAME[TB_STRIPS] = {"MIC", "CALL", "OTHER", "RECORDING"};

const char *tbv_strip_name(int i) { return i >= 0 && i < TB_STRIPS ? STRIP_NAME[i] : ""; }

typedef struct {
    bool rec; /* this column went into the file */
} mix_ctx;

/* red-tinted gradient where it went into the file, blue where it was only heard */
static tb_rgb mix_colour(float h, void *ctx)
{
    const mix_ctx *m = ctx;
    if (m->rec) return tb_mix(tb_grad(0.3f + 0.7f * h), TB_C_REC, 0.2f);
    return tb_mix(TB_C_HEARD, TB_C_DIM, 0.3f);
}

#define LEVEL_HZ 25.0 /* the engine's level lines a second: every history ring moves at this pace */

static tb_rgb lane_colour(float h, void *ctx)
{
    const float *base = ctx;
    return tb_grad(*base + 0.35f * h);
}

/* under the big mix: the seconds back from now, a tick every 2 s */
static void time_axis(tb_term *t, tb_rect in, int y)
{
    tb_rect row = {in.x, y, in.w, 1};
    for (int x = in.x; x < in.x + in.w; x++) tb_text(t, row, x, y, "\xe2\x94\x80", TB_C_DIM, 0);
    double per_cell = 2.0 / LEVEL_HZ;
    int first = in.x + in.w - (in.w < MAX_COLS ? in.w : MAX_COLS); /* the history reaches this far back, no further */
    tb_text(t, row, in.x + in.w - 3, y, "now", TB_C_TEXT, 0);
    for (int k = 1;; k++) {
        int x = in.x + in.w - 1 - (int)lround(2.0 * k / per_cell);
        if (x < in.x + 4 || x < first) break;
        char lab[24];
        snprintf(lab, sizeof lab, "\xe2\x94\xb4-%ds", 2 * k);
        tb_text(t, row, x, y, lab, TB_C_DIM, 0);
    }
}

/* a channel's last seconds as a lane of the big mix */
static void lane(tb_term *t, tb_rect r, const tb_hist *h, const char *name, float base)
{
    tb_text(t, r, r.x, r.y + r.h - 1, name, tb_grad(base + 0.3f), TB_A_BOLD);
    int cols = r.w - 7 < MAX_COLS ? r.w - 7 : MAX_COLS;
    if (cols < 1 || !h) return;
    float vals[MAX_COLS * 2];
    int n = cols * 2;
    for (int i = 0; i < n; i++) vals[i] = tb_hist_at(h, h->n - n + i);
    tb_braille_area(t, (tb_rect){r.x + r.w - cols, r.y, cols, r.h}, vals, n, lane_colour, &base);
}

void tbv_mix_draw(tb_term *t, tb_rect r, const tb_view *v, bool big)
{
    tbv_box(t, r, "mix", "red = in the file \xc2\xb7 blue = heard", false);
    tb_rect in = tbv_inner(r);
    if (in.w < 2 || in.h < 1 || !v->mix) return;
    in = (tb_rect){in.x + 1, in.y, in.w - 2, in.h}; /* a blank column inside the frame, as every panel */
    if (in.w < 2) return;
    if (big && in.h >= 10 && in.w >= 30) { /* a time axis and a lane per channel under the mix; the lanes grow with it */
        int lh = (in.h - 1) / 6;
        lh = lh < 1 ? 1 : lh > 4 ? 4 : lh;
        int mixh = in.h - 1 - 3 * lh;
        time_axis(t, in, in.y + mixh);
        static const char *const LANE[3] = {"MIC", "CALL", "OTHER"};
        for (int i = 0; i < 3; i++)
            lane(t, (tb_rect){in.x, in.y + mixh + 1 + i * lh, in.w, lh}, v->spark ? &v->spark[i] : NULL, LANE[i], 0.25f + 0.2f * (float)i);
        in.h = mixh;
    }
    int cols = in.w < MAX_COLS ? in.w : MAX_COLS;
    int x0 = in.x + in.w - cols; /* newest on the right */
    float vals[MAX_COLS * 2];
    int n = cols * 2;
    float top = 0.0f;
    for (int i = 0; i < n; i++) {
        vals[i] = tb_hist_at(v->mix, v->mix->n - n + i);
        top = vals[i] > top ? vals[i] : top;
    }
    if (top < 0.005f) { /* nothing heard yet: say what the box is for instead of an empty frame */
        const char *hint = v->st->state == TB_IDLE ? "press r to record \xe2\x80\x94 the mix draws here" : "silence";
        char cut[96];
        tbv_ellipsize(cut, sizeof cut, hint, in.w);
        int hy = in.y + (in.h - 1) / 2;
        tb_text(t, in, in.x + (in.w - tb_utf8_cells(cut)) / 2, hy, cut, TB_C_DIM, 0);
        if (in.h >= 3) /* the floor the trace rises from */
            for (int x = in.x; x < in.x + in.w; x++) tb_text(t, in, x, in.y + in.h - 1, "\xe2\x95\x8c", tb_mix(TB_C_DIM, TB_C_HEARD, 0.3f), 0);
    }
    for (int c = 0; c < cols && top >= 0.005f; c++) {
        mix_ctx m = {true};
        if (v->mix_rec) m.rec = tb_hist_at(v->mix_rec, v->mix_rec->n - n + c * 2) > 0.5f || tb_hist_at(v->mix_rec, v->mix_rec->n - n + c * 2 + 1) > 0.5f;
        tb_braille_area(t, (tb_rect){x0 + c, in.y, 1, in.h}, vals + c * 2, 2, mix_colour, &m);
    }
    if (v->gr_db > 0.05f) { /* the limiter at work: a thin orange line from the top */
        int len = 1 + (int)(v->gr_db * 0.7f);
        if (len > 8) len = 8;
        int x = in.x + in.w - 4 - len;
        x += tb_text(t, in, x, in.y, "GR ", TB_C_LIMITER, 0);
        for (int i = 0; i < len; i++) tb_text(t, in, x + i, in.y, "\xe2\x96\x94", TB_C_LIMITER, 0);
    }
}

typedef struct {
    bool muted;
} meter_ctx;

static tb_rgb meter_colour(float h, void *ctx)
{
    const meter_ctx *m = ctx;
    if (m->muted) return TB_C_GREY;
    if (h > 0.92f) return TB_C_REC;
    return tb_grad(0.25f + 0.75f * h);
}

/* one meter bar of width w: eighths, gradient, flat when the mic is asleep, grey when muted (still moving), and
 * the peak hold mark in the top of an empty cell */
static void meter_bar(tb_term *t, tb_rect in, int x, int my, int w, int mh, const tb_ballistic *bal, bool asleep, bool muted)
{
    meter_ctx mc = {muted};
    float fill = bal && bal->seen && !asleep ? tb_meter_fill(bal->level) : 0.0f;
    tb_vbar(t, (tb_rect){x, my, w, mh}, fill, meter_colour, &mc);
    if (bal && bal->seen && !asleep && !muted) {
        float pf = tb_meter_fill(bal->peak);
        if (pf > 0.0f) {
            int row = (int)(pf * (float)mh);
            if (row > mh - 1) row = mh - 1;
            if (fill * (float)mh <= (float)row) /* the cell is empty: the hold mark sits there */
                for (int k = 0; k < w; k++) tb_text(t, in, x + k, my + (mh - 1 - row), "\xe2\x96\x94", TB_C_WHITE, 0);
        }
    }
}

static void who_text(const tb_view *v, int i, bool asleep, char *out, size_t n, bool *dim)
{
    const tb_ui_state *st = v->st;
    out[0] = 0;
    *dim = true;
    if (i == TB_STRIP_MIC) {
        if (asleep) snprintf(out, n, "opens when you record");
        else if (st->mic_label[0]) snprintf(out, n, "%s", st->mic_label);
        else if (st->mic_source[0]) snprintf(out, n, "%s", st->mic_source);
        else snprintf(out, n, "no microphone");
        return;
    }
    if (i == TB_STRIP_OUT) {
        snprintf(out, n, "limiter %s", st->limiter ? "on" : "off");
        return;
    }
    const char *want = i == TB_STRIP_CALL ? "call" : "other";
    tb_buf b;
    tb_buf_init(&b, out, n);
    for (int a = 0; a < st->napps; a++) {
        const tb_ui_app *app = &st->apps[a];
        if (strcmp(app->channel, want) != 0) continue;
        if (b.len > 0) tb_buf_add(&b, ", ");
        tb_buf_add(&b, app->label);
        if (app->on_mic) tb_buf_add(&b, " \xe2\x97\x89");
        if (app->pinned) tb_buf_add(&b, " \xf0\x9f\x93\x8c");
    }
    if (b.len == 0) snprintf(out, n, "nothing plugged in");
    else *dim = false;
}

/* the microphone choice, as a line that can be clicked (and M) */
static void mic_line(tb_term *t, tb_rect clip, const tb_view *v, int x, int y, int w, bool focus, tb_hits *hits)
{
    const tb_ui_state *st = v->st;
    const char *label = st->mic_label[0] ? st->mic_label : strcmp(st->mic_source, "default") == 0 ? "System default" : st->mic_source[0] ? st->mic_source : "none";
    const char *pre = w >= 24 ? "Microphone: " : "Mic: ";
    char cut[128], who[256];
    int room = w - tb_utf8_cells(pre) - 2;
    tbv_copy_cells(cut, sizeof cut, label, room > 1 ? room : 1);
    snprintf(who, sizeof who, "%s%s \xe2\x96\xbe", pre, cut);
    int ww = tb_text(t, clip, x, y, who, TB_C_TEXT, focus ? TB_A_BOLD : 0);
    tbv_hit(hits, (tb_rect){x, y, (ww > w ? ww : w), 1}, TB_H_BUTTON, 7);
}

static void strip_draw(tb_term *t, tb_rect panel, const tb_view *v, int i, int x, int sw, int mh, tb_hits *hits)
{
    /* a strip writes only inside its own columns (one blank column stays between strips) */
    tb_rect in = {x, panel.y, sw - 1, panel.h};
    const tb_ui_state *st = v->st;
    const tb_ballistic *bal = v->bal ? &v->bal[i] : NULL;
    bool focus = v->focus == TB_FOCUS_STRIP && v->strip == i;
    bool muted = i < 3 && st->ch[i].mute;
    bool any_mic = false;
    for (int a = 0; a < st->napps; a++) any_mic = any_mic || st->apps[a].on_mic;
    bool asleep = i == TB_STRIP_MIC && st->state == TB_IDLE && !any_mic;
    float vol = i < 3 ? st->ch[i].volume : st->master;
    int y = in.y;

    /* the focused strip: its name in reverse video on a bar across the strip */
    if (focus) {
        for (int k = 0; k < sw - 1; k++) tb_text(t, in, x + k, y, " ", TB_C_FOCUS, TB_A_REVERSE);
        tb_text(t, in, x, y, STRIP_NAME[i], TB_C_FOCUS, TB_A_REVERSE | TB_A_BOLD);
    } else tb_text(t, in, x, y, STRIP_NAME[i], muted ? TB_C_GREY : TB_C_ACCENT, TB_A_BOLD);
    if (bal && bal->clip && sw >= 11) { /* the clip mark stays until clicked */
        int cx = x + 9;
        int cw = tb_text(t, in, cx, y, sw >= 16 ? "\xe2\x96\xb2" "clip" : "\xe2\x96\xb2", TB_C_CLIP, TB_A_BOLD);
        tbv_hit(hits, (tb_rect){cx, y, cw, 1}, TB_H_BUTTON, 10 + i);
    }

    /* the meter: a wide strip shows the two sides as two bars, a narrow one a single bar */
    meter_ctx mc = {muted};
    int my = y + 1;
    bool two = sw >= 22 && v->bal2 != NULL;
    int mw = two ? 7 : sw >= 8 ? 3 : 2;
    if (two) {
        meter_bar(t, in, x, my, 3, mh, &v->bal2[i][0], asleep, muted);
        meter_bar(t, in, x + 4, my, 3, mh, &v->bal2[i][1], asleep, muted);
    } else {
        meter_bar(t, in, x, my, mw, mh, bal, asleep, muted);
    }
    static const float TICK[5] = {0.0f, -6.0f, -12.0f, -24.0f, -48.0f};
    static const char *const TICK_TXT[5] = {"0", "-6", "-12", "-24", "-48"};
    if (sw >= 10)
        for (int k = 0; k < 5; k++) {
            int row = (int)lroundf((1.0f - tb_meter_fill(TICK[k])) * (float)(mh - 1));
            tb_text(t, in, x + mw + 1, my + row, TICK_TXT[k], TB_C_DIM, 0);
        }
    char txt[64];
    if (muted) snprintf(txt, sizeof txt, "muted");
    else if (asleep || !bal || !bal->seen) snprintf(txt, sizeof txt, "--");
    else snprintf(txt, sizeof txt, "%5.1f", (double)bal->level);
    if (sw >= 15) tb_text(t, in, x + mw + 6, my + mh / 2, txt, muted ? TB_C_GREY : TB_C_TEXT, 0);

    /* the fader line: ━━━●── */
    int fy = my + mh + 1, fw = sw - 4 > 3 ? sw - 4 : 3;
    float pos = tb_db_to_fader(vol);
    int kn = (int)(pos * (float)(fw - 1));
    for (int k = 0; k < kn; k++) tb_text(t, in, x + k, fy, "\xe2\x94\x81", muted ? TB_C_GREY : tb_grad(0.6f), 0);
    tb_text(t, in, x + kn, fy, "\xe2\x97\x8f", focus ? TB_C_WHITE : TB_C_ACCENT, 0);
    for (int k = kn + 1; k < fw; k++) tb_text(t, in, x + k, fy, "\xe2\x94\x80", TB_C_DIM, 0);
    tbv_hit(hits, (tb_rect){x, fy, fw, 1}, TB_H_FADER, i);
    if (vol <= TB_VOL_MIN + 0.01f) snprintf(txt, sizeof txt, "off");
    else snprintf(txt, sizeof txt, "%+.1f dB", (double)vol);
    tb_text(t, in, x, fy + 1, txt, TB_C_TEXT, focus ? TB_A_BOLD : 0);
    int bx = x + tb_utf8_cells(txt) + 1; /* the toggle goes after the number, and only where it fits */
    if (bx + 3 > x + sw - 1) {
        /* no room: the keys and the strip's colour still tell */
    } else if (i < 3) {
        int bw = tb_text(t, in, bx, fy + 1, "[M]", muted ? TB_C_REC : TB_C_DIM, muted ? TB_A_BOLD : 0);
        tbv_hit(hits, (tb_rect){bx, fy + 1, bw, 1}, TB_H_MUTE, i);
    } else {
        int bw = tb_text(t, in, bx, fy + 1, "[L]", st->limiter ? TB_C_LIMITER : TB_C_DIM, st->limiter ? TB_A_BOLD : 0);
        tbv_hit(hits, (tb_rect){bx, fy + 1, bw, 1}, TB_H_BUTTON, 5);
    }

    /* the last ten seconds */
    int cols = sw - 4 > MAX_COLS ? MAX_COLS : sw - 4;
    if (cols > 0 && v->spark) {
        float vals[MAX_COLS * 2];
        int n = cols * 2;
        for (int k = 0; k < n; k++) vals[k] = tb_hist_at(&v->spark[i], v->spark[i].n - n + k);
        tb_braille_area(t, (tb_rect){x, fy + 2, cols, 1}, vals, n, meter_colour, &mc);
    }

    /* who is plugged in */
    char who[256];
    bool dim;
    if (i == TB_STRIP_MIC) {
        mic_line(t, in, v, x, fy + 3, sw - 1, focus, hits);
    } else {
        who_text(v, i, asleep, who, sizeof who, &dim);
        tb_text(t, in, x, fy + 3, who, dim ? TB_C_DIM : TB_C_TEXT, 0);
    }
    if (i == TB_STRIP_OUT) {
        int gx = x + tb_text(t, in, x, fy + 4, "GR ", TB_C_DIM, 0);
        if (v->gr_db > 0.05f) {
            int len = 1 + (int)(v->gr_db * 0.7f);
            for (int k = 0; k < len && k < 8; k++) tb_text(t, in, gx + k, fy + 4, "\xe2\x96\x81", TB_C_LIMITER, 0);
        } else {
            tb_text(t, in, gx, fy + 4, "\xe2\x80\x93", TB_C_DIM, 0);
        }
    }
}

/* ---------------------------------------------------------------- the mixer as rows (short and narrow screens) */

static const char *const ROW_NAME[TB_STRIPS] = {"MIC", "CALL", "OTHER", "OUT"};

/* a meter as a horizontal bar: gradient along it, grey when muted, a dim track where it is empty, the hold mark */
static void hmeter(tb_term *t, tb_rect clip, int x, int y, int w, const tb_ballistic *bal, bool asleep, bool muted)
{
    float fill = bal && bal->seen && !asleep ? tb_meter_fill(bal->level) : 0.0f;
    float peak = bal && bal->seen && !asleep && !muted ? tb_meter_fill(bal->peak) : 0.0f;
    int pk = peak > fill ? (int)(peak * (float)w) : -1;
    for (int k = 0; k < w; k++) {
        if (x + k < clip.x || x + k >= clip.x + clip.w || y < clip.y || y >= clip.y + clip.h) continue;
        float f = fill * (float)w - (float)k;
        if (f >= 0.125f) {
            float pos = (float)k / (float)(w > 1 ? w - 1 : 1);
            tb_rgb c = muted ? TB_C_GREY : pos > 0.92f ? TB_C_REC : tb_grad(0.25f + 0.75f * pos);
            tb_hbar(t, (tb_rect){x + k, y, 1, 1}, f > 1.0f ? 1.0f : f, c);
        } else {
            tb_text(t, clip, x + k, y, k == pk ? "\xe2\x94\x82" : "\xe2\x95\x8c", k == pk ? TB_C_WHITE : TB_C_DIM, 0);
        }
    }
}

typedef struct {
    bool focus, muted, asleep;
    float vol;
} strip_flags;

static strip_flags flags_of(const tb_view *v, int i)
{
    const tb_ui_state *st = v->st;
    strip_flags f;
    f.focus = v->focus == TB_FOCUS_STRIP && v->strip == i;
    f.muted = i < 3 && st->ch[i].mute;
    bool any_mic = false;
    for (int a = 0; a < st->napps; a++) any_mic = any_mic || st->apps[a].on_mic;
    f.asleep = i == TB_STRIP_MIC && st->state == TB_IDLE && !any_mic;
    f.vol = i < 3 ? st->ch[i].volume : st->master;
    return f;
}

/* the fader line ━━━●── with its click region, then "+0.0 dB" and the strip's toggle; returns nothing */
static void fader_line(tb_term *t, tb_rect clip, const tb_view *v, int i, int x, int y, int fw, int room, tb_hits *hits, strip_flags f)
{
    if (fw >= 3) {
        float pos = tb_db_to_fader(f.vol);
        int kn = (int)(pos * (float)(fw - 1));
        for (int k = 0; k < kn; k++) tb_text(t, clip, x + k, y, "\xe2\x94\x81", f.muted ? TB_C_GREY : tb_grad(0.6f), 0);
        tb_text(t, clip, x + kn, y, "\xe2\x97\x8f", f.focus ? TB_C_WHITE : TB_C_ACCENT, 0);
        for (int k = kn + 1; k < fw; k++) tb_text(t, clip, x + k, y, "\xe2\x94\x80", TB_C_DIM, 0);
        tbv_hit(hits, (tb_rect){x, y, fw, 1}, TB_H_FADER, i);
        x += fw + 1;
        room -= fw + 1;
    }
    char txt[32];
    if (f.vol <= TB_VOL_MIN + 0.01f) snprintf(txt, sizeof txt, "off");
    else snprintf(txt, sizeof txt, "%+.1f dB", (double)f.vol);
    if (room < 8) return;
    tb_text(t, clip, x, y, txt, TB_C_TEXT, f.focus ? TB_A_BOLD : 0);
    if (room < 12) return;
    int bx = x + 9;
    if (i < 3) {
        int bw = tb_text(t, clip, bx, y, "[M]", f.muted ? TB_C_REC : TB_C_DIM, f.muted ? TB_A_BOLD : 0);
        tbv_hit(hits, (tb_rect){bx, y, bw, 1}, TB_H_MUTE, i);
    } else {
        int bw = tb_text(t, clip, bx, y, "[L]", v->st->limiter ? TB_C_LIMITER : TB_C_DIM, v->st->limiter ? TB_A_BOLD : 0);
        tbv_hit(hits, (tb_rect){bx, y, bw, 1}, TB_H_BUTTON, 5);
    }
}

/* one channel in one row (name, meter, level, fader, dB, toggle) or two (the meter alone on the first) */
static void hstrip(tb_term *t, tb_rect in, const tb_view *v, int i, int y, bool two, tb_hits *hits)
{
    const tb_ballistic *bal = v->bal ? &v->bal[i] : NULL;
    strip_flags f = flags_of(v, i);
    tb_rect clip = {in.x, y, in.w, two ? 2 : 1};
    hits->clip = clip;
    if (f.focus) {
        for (int k = 0; k < 5; k++) tb_text(t, clip, in.x + k, y, " ", TB_C_FOCUS, TB_A_REVERSE);
        tb_text(t, clip, in.x, y, ROW_NAME[i], TB_C_FOCUS, TB_A_REVERSE | TB_A_BOLD);
    } else tb_text(t, clip, in.x, y, ROW_NAME[i], f.muted ? TB_C_GREY : TB_C_ACCENT, TB_A_BOLD);
    if (bal && bal->clip) {
        tb_text(t, clip, in.x + 5, y, "\xe2\x96\xb2", TB_C_CLIP, TB_A_BOLD);
        tbv_hit(hits, (tb_rect){in.x + 5, y, 1, 1}, TB_H_BUTTON, 10 + i);
    }
    char lv[16];
    if (f.muted) snprintf(lv, sizeof lv, "muted");
    else if (f.asleep || !bal || !bal->seen) snprintf(lv, sizeof lv, "    --");
    else snprintf(lv, sizeof lv, "%6.1f", (double)bal->level);
    int x = in.x + 7, end = in.x + in.w;
    if (two) {
        int mw = end - 7 - x - 1;
        if (mw > 0) hmeter(t, clip, x, y, mw, bal, f.asleep, f.muted);
        tb_text(t, clip, end - 6, y, lv, f.muted ? TB_C_GREY : TB_C_TEXT, 0);
        int room = end - x;
        int fw = room - 13 > 48 ? 48 : room - 13;
        fader_line(t, clip, v, i, x, y + 1, fw, room, hits, f);
        return;
    }
    int rest = end - x - 7 - 1 - 13;
    int mw = rest * 45 / 100, fw = rest - mw - 1;
    if (mw < 2) mw = rest > 2 ? rest : 0; /* too narrow for both: the meter alone */
    if (mw > 0) hmeter(t, clip, x, y, mw, bal, f.asleep, f.muted);
    x += mw;
    tb_text(t, clip, x, y, lv, f.muted ? TB_C_GREY : TB_C_TEXT, 0);
    x += 7;
    if (mw < rest) fader_line(t, clip, v, i, x, y, fw, end - x, hits, f);
}

static void mixer_rows(tb_term *t, tb_rect in, const tb_view *v, tb_hits *hits)
{
    if (in.w < 12 || in.h < 1) return;
    bool two = in.h >= TB_STRIPS * 2 + 1;
    int step = two ? 2 : 1;
    for (int i = 0; i < TB_STRIPS && i * step < in.h; i++) hstrip(t, in, v, i, in.y + i * step, two && i * step + 1 < in.h, hits);
    int y = in.y + TB_STRIPS * step;
    if (y < in.y + in.h) {
        hits->clip = (tb_rect){in.x, y, in.w, 1};
        mic_line(t, hits->clip, v, in.x, y, in.w, v->focus == TB_FOCUS_STRIP && v->strip == TB_STRIP_MIC, hits);
    }
}

void tbv_mixer_draw(tb_term *t, tb_rect r, const tb_view *v, tb_hits *hits, bool rows)
{
    tbv_box(t, r, "mixer", "Tab: next strip", v->focus == TB_FOCUS_STRIP);
    tb_rect in = tbv_inner(r);
    if (rows) {
        mixer_rows(t, (tb_rect){in.x + 1, in.y, in.w - 2, in.h}, v, hits);
        return;
    }
    if (in.w < TB_STRIPS * 8 || in.h < 4) return;
    int mh = in.h - 7;
    if (mh < 1) mh = 1;
    int sw = (in.w - 2) / TB_STRIPS;
    for (int i = 0; i < TB_STRIPS; i++) {
        hits->clip = (tb_rect){in.x + 1 + i * sw, in.y, sw - 1, in.h};
        strip_draw(t, in, v, i, in.x + 1 + i * sw, sw, mh, hits);
    }
}
