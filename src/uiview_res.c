/* the resource panel: what the engine, this window and the transcriber take (CPU, memory, the last minute),
 * how fast the recording grows on disk and how long the free space lasts */
#include <stdio.h>
#include <string.h>

#include "uiview_int.h"


static tb_rgb cpu_colour(float h, void *ctx)
{
    (void)ctx;
    return h > 0.85f ? TB_C_REC : tb_grad(0.3f + 0.6f * h);
}

/* a history ring as a one-row sparkline that ends at x_end (newest there), over `room` cells at most: one
 * sample a cell when there is room for the whole minute, else two */
static void spark(tb_term *t, int x_end, int y, int room, const tb_res_ring *ring, float scale, int stop_x)
{
    int per = room >= TB_RES_HIST ? 1 : 2;
    int cols = TB_RES_HIST / per;
    if (cols > room) cols = room;
    if (cols < 2 || x_end - cols < stop_x) return;
    float vals[TB_RES_HIST * 2];
    int n = cols * 2;
    for (int k = 0; k < n; k++) {
        int i = per == 1 ? k / 2 : k; /* one sample a cell: both dot columns */
        int samples = cols * (per == 1 ? 1 : 2);
        vals[k] = scale > 0.0f ? tb_res_ring_at(ring, ring->n - samples + i) / scale : 0.0f;
    }
    tb_braille_area(t, (tb_rect){x_end - cols, y, cols, 1}, vals, n, cpu_colour, NULL);
}

static void proc_row(tb_term *t, tb_rect in, int y, const char *name, const tb_res_proc *p, const char *none)
{
    tb_text(t, in, in.x, y, name, TB_C_ACCENT, TB_A_BOLD);
    if (!p || p->pid <= 0 || !p->alive) {
        tb_text(t, in, in.x + 8, y, none, TB_C_DIM, 0);
        return;
    }
    char num[48], rss[24];
    if (p->rss >= 0) tbv_size_text(p->rss, rss, sizeof rss);
    else snprintf(rss, sizeof rss, "?");
    snprintf(num, sizeof num, "%5.1f%% %9s", (double)p->cpu, rss);
    int nw = tb_utf8_cells(num);
    tb_text(t, in, in.x + in.w - nw, y, num, TB_C_TEXT, 0);
    float scale = tb_res_ring_max(&p->hist);
    scale = scale > 100.0f ? scale : 100.0f; /* a core is the full height; more than one stretches it */
    spark(t, in.x + in.w - nw - 1, y, in.w - 8 - nw - 2, &p->hist, scale, in.x + 8);
}

static void disk_row(tb_term *t, tb_rect in, int y, const tb_view *v)
{
    const tb_ui_state *st = v->st;
    const tb_res *r = v->res;
    tb_text(t, in, in.x, y, "disk", TB_C_ACCENT, TB_A_BOLD);
    char line[160], freet[24], left[32], rate[24];
    double bps = tb_res_bps(r, st->format, st->rate, st->stems);
    tb_res_duration_text(tb_res_time_left(v->free_bytes, bps), left, sizeof left);
    if (v->free_bytes >= 0) tbv_size_text(v->free_bytes, freet, sizeof freet);
    else snprintf(freet, sizeof freet, "?");
    bool live = st->state != TB_IDLE && r->writing;
    if (live && st->state == TB_PAUSED) { /* nothing grows: the time left stays as it was */
        snprintf(line, sizeof line, "paused \xc2\xb7 %s free \xc2\xb7 %s left", freet, left);
    } else if (live && tb_res_measured(r)) {
        tbv_size_text((long long)r->bps, rate, sizeof rate);
        snprintf(line, sizeof line, "writing %s/s \xc2\xb7 %s free \xc2\xb7 %s left", rate, freet, left);
    } else if (live) { /* the first seconds: the format's usual rate, said as an estimate */
        snprintf(line, sizeof line, "writing \xc2\xb7 %s free \xc2\xb7 ~%s left", freet, left);
    } else {
        snprintf(line, sizeof line, "%s free \xc2\xb7 %s of %s", freet, left, st->format[0] ? st->format : "sound");
    }
    bool writing = live;
    char cut[160];
    tbv_copy_cells(cut, sizeof cut, line, in.w - 8);
    tb_text(t, in, in.x + 8, y, cut, writing ? TB_C_TEXT : TB_C_DIM, 0);
}

/* the last minute of the disk rate */
static void disk_spark_row(tb_term *t, tb_rect in, int y, const tb_view *v)
{
    const tb_res *r = v->res;
    tb_text(t, in, in.x, y, "rate", TB_C_ACCENT, TB_A_BOLD);
    char num[24], sz[16];
    if (r->disk.n > 0 && r->writing) {
        tbv_size_text((long long)tb_res_ring_at(&r->disk, r->disk.n - 1), sz, sizeof sz);
        snprintf(num, sizeof num, "%s/s", sz);
    } else {
        snprintf(num, sizeof num, "--");
    }
    int nw = tb_utf8_cells(num);
    tb_text(t, in, in.x + in.w - nw, y, num, r->writing ? TB_C_TEXT : TB_C_DIM, 0);
    /* never scaled to the quietest minute: the full height is at least the format's usual rate, so a silent
     * stretch of a few bytes a second does not fill the row */
    float scale = tb_res_ring_max(&r->disk);
    float floor_ = (float)tb_res_typical_bps(v->st->format, v->st->rate, v->st->stems);
    if (scale < floor_) scale = floor_;
    spark(t, in.x + in.w - 17, y, in.w - 8 - 18, &r->disk, scale, in.x + 8);
}

static void rate_row(tb_term *t, tb_rect in, int y, const tb_view *v)
{
    const tb_ui_state *st = v->st;
    tb_text(t, in, in.x, y, "stream", TB_C_ACCENT, TB_A_BOLD);
    char line[96];
    snprintf(line, sizeof line, "dropped %llu", (unsigned long long)st->dropped);
    int x = in.x + 8;
    x += tb_text(t, in, x, y, line, st->dropped > 0 ? TB_C_REC : TB_C_DIM, st->dropped > 0 ? TB_A_BOLD : 0);
    snprintf(line, sizeof line, " \xc2\xb7 %g kHz \xc2\xb7 %s%s", st->rate / 1000.0, st->format, st->stems ? " + channel files" : "");
    tb_text(t, in, x, y, line, TB_C_DIM, 0);
}

void tbv_res_draw(tb_term *t, tb_rect r, const tb_view *v)
{
    tbv_box(t, r, "resources", NULL, false);
    tb_rect in = tbv_inner(r);
    in = (tb_rect){in.x + 1, in.y, in.w - 2, in.h};
    if (in.w < 16 || in.h < 1 || !v->res) return;
    /* the rows by importance, shown in their own order */
    enum { R_ENGINE, R_UI, R_SCRIBE, R_DISK, R_SPARK, R_RATE, R_N };
    static const int PRIO[R_N] = {R_ENGINE, R_DISK, R_UI, R_SCRIBE, R_RATE, R_SPARK};
    bool on[R_N] = {false};
    for (int k = 0; k < R_N && k < in.h; k++) on[PRIO[k]] = true;
    int y = in.y;
    for (int row = 0; row < R_N; row++) {
        if (!on[row]) continue;
        switch (row) {
        case R_ENGINE: proc_row(t, in, y, "engine", &v->res->proc[TB_RES_ENGINE], "not running"); break;
        case R_UI: proc_row(t, in, y, "window", &v->res->proc[TB_RES_UI], "?"); break;
        case R_SCRIBE: proc_row(t, in, y, "scribe", &v->res->proc[TB_RES_SCRIBE], "idle"); break;
        case R_DISK: disk_row(t, in, y, v); break;
        case R_SPARK: disk_spark_row(t, in, y, v); break;
        default: rate_row(t, in, y, v); break;
        }
        y++;
    }
}
