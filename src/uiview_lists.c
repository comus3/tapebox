/* the recordings list with its waveform, and the transcript */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "uiview_int.h"

static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }

static const unsigned LEFT_DOT[4] = {0x01, 0x02, 0x04, 0x40};
static const unsigned RIGHT_DOT[4] = {0x08, 0x10, 0x20, 0x80};

/* A waveform symmetric around the middle, two dot columns per cell. Played part (up to `played`, 0..1)
 * bright, the rest dim. A silent stretch still draws a thin line. */
static void braille_wave(tb_term *t, tb_rect r, const float *peaks, int npeaks, float played)
{
    if (r.w <= 0 || r.h <= 0) return;
    for (int cx = 0; cx < r.w; cx++) {
        float half[2];
        for (int s = 0; s < 2; s++) {
            float m = 0.0f;
            if (npeaks > 0) { /* the peaks under this dot column: the biggest one */
                int a = (int)((long long)(cx * 2 + s) * npeaks / (r.w * 2));
                int b = (int)((long long)(cx * 2 + s + 1) * npeaks / (r.w * 2));
                if (b <= a) b = a + 1;
                for (int i = a; i < b && i < npeaks; i++) m = peaks[i] > m ? peaks[i] : m;
            }
            if (!(m > 0.0f)) m = 0.0f;
            if (m > 1.0f) m = 1.0f;
            half[s] = m * (float)r.h * 2.0f;
            if (half[s] < 0.5f) half[s] = 0.5f;
        }
        float f = (float)cx / (float)(r.w > 1 ? r.w - 1 : 1);
        tb_rgb col = f <= played ? tb_grad(0.45f + 0.5f * f) : tb_mix(TB_C_DIM, TB_C_HEARD, 0.4f);
        float mid = (float)r.h * 2.0f - 0.5f;
        for (int cy = 0; cy < r.h; cy++) {
            unsigned bits = 0;
            for (int k = 0; k < 4; k++) {
                float row = (float)(cy * 4 + k);
                if (fabsf(row - mid) <= half[0]) bits |= LEFT_DOT[k];
                if (fabsf(row - mid) <= half[1]) bits |= RIGHT_DOT[k];
            }
            if (!bits) continue;
            unsigned cp = 0x2800u + bits;
            char g[4] = {(char)(0xE0 | (cp >> 12)), (char)(0x80 | ((cp >> 6) & 0x3F)), (char)(0x80 | (cp & 0x3F)), 0};
            tb_put(t, r.x + cx, r.y + cy, g, col, 0);
        }
    }
}

void tbv_recs_draw(tb_term *t, tb_rect r, tb_view *v, tb_hits *hits)
{
    const tb_recs *recs = v->recs;
    int count = recs ? recs->n : 0;
    char extra[16];
    snprintf(extra, sizeof extra, "%d", count);
    tbv_box(t, r, "recordings", extra, v->focus == TB_FOCUS_LIST);
    tb_rect in = tbv_inner(r);
    if (in.w < 8 || in.h < 1) return;

    /* the bottom block (play head, waveform, status line) when there is room for it */
    int whh = 0, block = 0;
    if (in.h >= 7) {
        whh = imax(2, imin(8, in.h - 2 - 10)); /* the list gets 10 rows before the waveform grows past 2 */
        block = whh + 2;
    }
    int rows = in.h - block;
    if (rows < 1) rows = 1, block = 0;

    /* the rows: the recording being made first (not one of recs), then the files; scroll counts all of them */
    int off = v->live_row ? 1 : 0, nrows = count + off;
    if (nrows == 0) {
        tb_text(t, in, in.x + 1, in.y, "no recordings yet", TB_C_DIM, 0);
    } else {
        if (count > 0) {
            if (v->sel < 0) v->sel = 0;
            if (v->sel >= count) v->sel = count - 1;
        }
        int vsel = v->live_sel ? 0 : v->sel + off;
        if (vsel < v->scroll) v->scroll = vsel;
        if (vsel >= v->scroll + rows) v->scroll = vsel - rows + 1;
        if (v->scroll > nrows - rows) v->scroll = nrows - rows;
        if (v->scroll < 0) v->scroll = 0;
    }
    bool meta = in.w >= 36;
    int name_w = meta ? in.w - 2 - 22 : in.w - 3;
    for (int j = 0; j < rows && v->scroll + j < nrows; j++) {
        int vi = v->scroll + j, i = vi - off, y = in.y + j;
        if (i < 0) { /* the recording being made */
            bool lsel = v->live_sel, lhot = lsel && v->focus == TB_FOCUS_LIST;
            char lname[64], clock[24];
            tb_clock(v->live_secs > 0.0 ? v->live_secs : 0.0, clock, sizeof clock);
            snprintf(lname, sizeof lname, "* Recording now  %s", clock);
            if (lhot)
                for (int k = 0; k < in.w; k++) tb_text(t, in, in.x + k, y, " ", tb_grad(0.8f), TB_A_REVERSE);
            tb_text(t, in, in.x, y, lsel ? "\xe2\x96\xb8" : " ", lhot ? tb_grad(0.8f) : TB_C_DIM, lhot ? TB_A_REVERSE | TB_A_BOLD : 0);
            tb_text(t, (tb_rect){in.x + 2, y, imax(1, in.w - 2), 1}, in.x + 2, y, lname, lhot ? tb_grad(0.8f) : TB_C_REC, lhot ? TB_A_REVERSE | TB_A_BOLD : TB_A_BOLD);
            tbv_hit(hits, (tb_rect){in.x, y, in.w, 1}, TB_H_REC_ROW, -1);
            continue;
        }
        const tb_rec *rec = &recs->items[i];
        bool sel = !v->live_sel && i == v->sel;
        tb_rect nc = {in.x + 2, y, imax(1, name_w), 1};
        bool hot = sel && v->focus == TB_FOCUS_LIST; /* the bar is only for a list that has focus */
        if (hot)
            for (int k = 0; k < in.w; k++) tb_text(t, in, in.x + k, y, " ", tb_grad(0.8f), TB_A_REVERSE);
        tb_text(t, in, in.x, y, sel ? "\xe2\x96\xb8" : " ", hot ? tb_grad(0.8f) : TB_C_DIM, hot ? TB_A_REVERSE | TB_A_BOLD : 0);
        tb_text(t, nc, in.x + 2, y, rec->name, hot ? tb_grad(0.8f) : sel ? TB_C_DIM : TB_C_TEXT, hot ? TB_A_REVERSE | TB_A_BOLD : 0);
        if (meta) {
            char len[24], size[24], line[96];
            if (rec->seconds < 0.0) snprintf(len, sizeof len, "--:--");
            else tb_clock(rec->seconds, len, sizeof len);
            tbv_size_text(rec->size, size, sizeof size);
            snprintf(line, sizeof line, "%6s %-4s %8s %s%s", len, rec->ext, size, rec->stems ? "\xe2\x97\x88" : " ", rec->transcript[0] ? "\xe2\x9c\x8e" : " ");
            tb_text(t, in, in.x + 2 + name_w + 1, y, line, hot ? tb_grad(0.8f) : TB_C_DIM, hot ? TB_A_REVERSE : 0);
        }
        tbv_hit(hits, (tb_rect){in.x, y, in.w, 1}, TB_H_REC_ROW, i);
    }
    if (block == 0) return;

    int wy = in.y + rows + 1, ww = in.w - 2;
    tb_rect wave = {in.x + 1, wy, ww, whh};
    float played = v->len > 0.0 ? (float)(v->pos / v->len) : 0.0f;
    if (!(played > 0.0f)) played = 0.0f;
    if (played > 1.0f) played = 1.0f;
    if (count == 0) return;
    if (v->live_sel) { /* the recording being made: nothing to play or draw yet */
        tb_text(t, wave, wave.x, wave.y + whh / 2, "recording in progress", TB_C_DIM, 0);
        return;
    }
    if (v->npeaks > 0 && v->peaks) braille_wave(t, wave, v->peaks, v->npeaks, v->playing ? played : 0.0f);
    else tb_text(t, wave, wave.x, wave.y + whh / 2, "no waveform yet", TB_C_DIM, 0);
    if (v->playing && ww > 0) {
        int hx = wave.x + (int)(played * (float)(ww - 1));
        tb_text(t, in, hx, wy - 1, "\xe2\x96\xbc", TB_C_WHITE, 0);
    }
    tbv_hit(hits, (tb_rect){wave.x, wy - 1, wave.w, whh + 1}, TB_H_WAVE, 0);
    char pos[24], len[24], line[96];
    tb_clock(v->playing ? v->pos : 0.0, pos, sizeof pos);
    const tb_rec *rec = &recs->items[v->sel];
    double total = v->len > 0.0 ? v->len : rec->seconds;
    if (total < 0.0) snprintf(len, sizeof len, "--:--");
    else tb_clock(total, len, sizeof len);
    snprintf(line, sizeof line, "%s %s / %s", v->playing ? (v->play_paused ? "\xe2\x8f\xb8" : "\xe2\x96\xb6") : "\xe2\x96\xa0", pos, len);
    int x = in.x + 1;
    x += tb_text(t, in, x, wy + whh, line, tb_grad(0.9f), TB_A_BOLD) + 2;
    if (rec->stems) {
        snprintf(line, sizeof line, "L listen: %s", v->listen && v->listen[0] ? v->listen : "mix");
        tb_text(t, in, x, wy + whh, line, TB_C_DIM, 0);
    }
}

/* ---------------------------------------------------------------- transcript */

static unsigned hash_id(const char *s)
{
    unsigned h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

static tb_rgb speaker_colour(const tb_speaker *sp)
{
    return tb_grad(0.45f + 0.5f * (float)(hash_id(sp->id) % 100u) / 100.0f); /* stable per voice */
}

/* the bytes of the next row of `s` that fit in `width` cells: broken at a space when there is one */
static size_t wrap_row(const char *s, int width, size_t *skip)
{
    int cells = 0;
    size_t i = 0, last_space = 0;
    bool have_space = false;
    *skip = 0;
    while (s[i]) {
        int len = (unsigned char)s[i] < 0x80 ? 1 : (unsigned char)s[i] >= 0xF0 ? 4 : (unsigned char)s[i] >= 0xE0 ? 3 : (unsigned char)s[i] >= 0xC0 ? 2 : 1;
        char b[5] = {0};
        for (int k = 0; k < len && s[i + (size_t)k]; k++) b[k] = s[i + (size_t)k];
        int w = tb_utf8_cells(b);
        if (cells + w > width) {
            if (have_space && last_space > 0) {
                *skip = 1;
                return last_space;
            }
            return i > 0 ? i : (size_t)len;
        }
        if (s[i] == ' ' && i > 0) {
            last_space = i;
            have_space = true;
        }
        cells += w;
        i += strlen(b) ? strlen(b) : 1;
    }
    return i;
}

/* the rows a line takes at this width (at least one) */
static int rows_of(const tb_line *ln, int tw)
{
    const char *s = ln->text ? ln->text : "";
    while (*s == ' ') s++;
    int rows = 0;
    do {
        size_t skip, n = wrap_row(s, tw, &skip);
        s += n + skip;
        rows++;
    } while (*s && rows < 1000);
    return rows;
}

void tbv_transcript_draw(tb_term *t, tb_rect r, tb_view *v, tb_hits *hits)
{
    char extra[96] = "";
    const tb_transcript *tr = v->tr;
    if (v->auto_tr) { /* every new recording is written down by itself */
        const char *lang = v->st && v->st->language[0] && strcmp(v->st->language, "auto") != 0 ? v->st->language : "";
        snprintf(extra, sizeof extra, "auto-transcribe on%s%s", lang[0] ? " \xc2\xb7 " : "", lang);
    }
    if (v->tr_live) { /* what is said so far: the badge, and how far behind the recording it is */
        snprintf(extra, sizeof extra, "\xe2\x97\x8f live");
        if (v->live_behind >= 5) {
            size_t n = strlen(extra);
            snprintf(extra + n, sizeof extra - n, " \xc2\xb7 %d s behind", v->live_behind);
        }
    }
    tbv_box(t, r, "transcript", extra, v->focus == TB_FOCUS_TRANSCRIPT);
    tb_rect in = tbv_inner(r);
    if (in.w < 20 || in.h < 1) return;
    int y = in.y;
    if (v->scribe_pct >= 0) { /* the transcriber at work: progress bar */
        char line[96];
        snprintf(line, sizeof line, "%s %3d%% %s", v->scribe_finishing ? "finishing\xe2\x80\xa6" : "writing down", v->scribe_pct, v->scribe_msg ? v->scribe_msg : "");
        int cw = tb_text(t, in, in.x + 1, y, line, tb_grad(0.9f), 0);
        int bw = in.w - 3 - cw;
        if (bw > 2) tb_hbar(t, (tb_rect){in.x + cw + 2, y, bw, 1}, (float)v->scribe_pct / 100.0f, tb_grad(0.7f));
        y++;
    }
    if (tr && y < in.y + in.h) { /* what this transcript is: language, who, how much, when */
        char sum[200], nm[64] = "", len[24];
        if (in.w >= 70) tbv_copy_cells(nm, sizeof nm - 4, tr->recording, 28);
        tb_clock(tr->seconds, len, sizeof len);
        snprintf(sum, sizeof sum, "%s%s%s%s%d speaker%s \xc2\xb7 %zu line%s \xc2\xb7 %s%s%s", nm, nm[0] ? " \xc2\xb7 " : "",
                 tr->language_name[0] ? tr->language_name : tr->language, tr->language_name[0] || tr->language[0] ? " \xc2\xb7 " : "",
                 tr->nspeakers, tr->nspeakers == 1 ? "" : "s", tr->nlines, tr->nlines == 1 ? "" : "s", len, tr->made[0] ? " \xc2\xb7 made " : "",
                 tr->made);
        char cut[200];
        tbv_ellipsize(cut, sizeof cut, sum, in.w - 2);
        tb_text(t, in, in.x + 1, y, cut, tb_grad(0.8f), 0);
        y++;
    }
    if ((!tr || tr->nlines == 0) && v->tr_live) {
        if (y < in.y + in.h) tb_text(t, in, in.x + 1, y, "listening\xe2\x80\xa6 nothing written down yet", TB_C_DIM, 0);
        return;
    }
    if (tr && tr->nlines == 0) { /* a transcript exists and nobody speaks in it: say so, as the .txt does */
        if (y < in.y + in.h) tb_text(t, in, in.x + 1, y, "Nobody speaks in this recording.", TB_C_TEXT, TB_A_BOLD);
        return;
    }
    if (!tr || tr->nlines == 0) {
        if (y < in.y + in.h) tb_text(t, in, in.x + 1, y, "no transcript yet: press t to write this recording down", TB_C_DIM, 0);
        return;
    }
    int last = in.y + in.h;
    int tw = imin(in.w - 14, 300);
    if (tw < 8) return;
    long first = v->tr_scroll;
    if (first < 0) first = 0;
    if ((size_t)first >= tr->nlines) first = (long)tr->nlines - 1;
    if (v->tr_live) { /* the newest line is the one that matters: the last that fits is in view, as at the end of a log */
        int avail = last - y, rows = 0;
        long i = (long)tr->nlines - 1;
        for (; i >= 0; i--) {
            int nr = rows_of(&tr->lines[i], tw);
            if (rows + nr > avail && i != (long)tr->nlines - 1) break;
            rows += nr;
        }
        first = i + 1;
    } else if (v->tr_sel >= 0 && (size_t)v->tr_sel < tr->nlines) { /* the selected line stays on screen, as in the list */
        if (v->tr_sel < first) first = v->tr_sel;
        int avail = last - y, rows = 0;
        long i = v->tr_sel;
        for (; i >= 0; i--) { /* walk up from the selection while its lines fit */
            int nr = rows_of(&tr->lines[i], tw);
            if (rows + nr > avail && i != v->tr_sel) break;
            rows += nr;
        }
        if (first < i + 1) first = i + 1;
    }
    v->tr_scroll = (int)first;
    for (size_t i = (size_t)first; i < tr->nlines && y < last; i++) {
        const tb_line *ln = &tr->lines[i];
        const tb_speaker *sp = ln->speaker >= 0 && ln->speaker < tr->nspeakers ? &tr->speakers[ln->speaker] : NULL;
        bool sel = !v->tr_live && (int)i == v->tr_sel;
        /* one row per line, each with its time (a click plays that very line, and the live view and the
         * finished one look alike); the name only where the voice changes, and on the first row in view */
        bool named = sp && (i == (size_t)first || tr->lines[i - 1].speaker != ln->speaker);
        int y0 = y;
        char tm[24], seg[1300];
        tb_clock(ln->start, tm, sizeof tm);
        if (named) tb_text(t, (tb_rect){in.x + 1, y, 6, 1}, in.x + 1, y, sp->name, speaker_colour(sp), TB_A_BOLD);
        bool hot = sel && v->focus == TB_FOCUS_TRANSCRIPT;
        if (sel) tb_text(t, in, in.x, y, "\xe2\x96\xb8", hot ? tb_grad(0.8f) : TB_C_DIM, TB_A_BOLD);
        tb_text(t, in, in.x + 8, y, tm, TB_C_DIM, 0);
        const char *s = ln->text ? ln->text : "";
        while (*s == ' ') s++;
        do {
            size_t skip, n = wrap_row(s, tw, &skip);
            if (n >= sizeof seg) n = sizeof seg - 1;
            memcpy(seg, s, n);
            seg[n] = 0;
            if (hot) {
                for (int k = 8; k < in.w; k++) tb_text(t, in, in.x + k, y, " ", tb_grad(0.8f), TB_A_REVERSE);
                tb_text(t, in, in.x + 8, y, y == y0 ? tm : "", tb_grad(0.8f), TB_A_REVERSE);
            }
            tb_text(t, in, in.x + 14, y, seg, hot ? tb_grad(0.8f) : (sel || v->tr_live) ? TB_C_DIM : TB_C_TEXT, hot ? TB_A_REVERSE | TB_A_BOLD : 0);
            s += n + skip;
            y++;
        } while (*s && y < last);
        if (v->tr_live) continue; /* the lines of a recording still being made: nothing to rename or play yet */
        if (named) tbv_hit(hits, (tb_rect){in.x + 1, y0, 6, 1}, TB_H_SPEAKER, ln->speaker);
        tbv_hit(hits, (tb_rect){in.x + 8, y0, in.w - 9, y - y0}, TB_H_TLINE, (int)i);
    }
}
