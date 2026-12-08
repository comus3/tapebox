#include "uires.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void tb_res_ring_push(tb_res_ring *r, float v)
{
    r->v[r->head] = v;
    r->head = (r->head + 1) % TB_RES_HIST;
    if (r->n < TB_RES_HIST) r->n++;
}

float tb_res_ring_at(const tb_res_ring *r, int i)
{
    if (i < 0 || i >= r->n) return 0.0f;
    int first = (r->head - r->n + TB_RES_HIST) % TB_RES_HIST;
    return r->v[(first + i) % TB_RES_HIST];
}

float tb_res_ring_max(const tb_res_ring *r)
{
    float m = 0.0f;
    for (int i = 0; i < r->n; i++) m = fmaxf(m, tb_res_ring_at(r, i));
    return m;
}

static void proc_reset(tb_res_proc *p, int pid)
{
    memset(p, 0, sizeof *p);
    p->pid = pid;
    p->rss = -1;
}

void tb_res_init(tb_res *r)
{
    memset(r, 0, sizeof *r);
    for (int i = 0; i < TB_RES_PROCS; i++) proc_reset(&r->proc[i], 0);
}

/* the next whitespace-separated number; false when there is none */
static bool next_ull(const char **s, unsigned long long *out)
{
    const char *p = *s;
    while (*p == ' ') p++;
    if (*p < '0' || *p > '9') return false;
    char *end;
    errno = 0;
    unsigned long long v = strtoull(p, &end, 10);
    if (errno != 0 || (*end != ' ' && *end != '\n' && *end != '\0')) return false;
    *out = v;
    *s = end;
    return true;
}

/* skips one field of any text */
static bool skip_field(const char **s)
{
    const char *p = *s;
    while (*p == ' ') p++;
    if (*p == '\0' || *p == '\n') return false;
    while (*p && *p != ' ' && *p != '\n') p++;
    *s = p;
    return true;
}

bool tb_proc_stat_ticks(const char *text, unsigned long long *ticks)
{
    if (!text) return false;
    const char *p = strrchr(text, ')'); /* the name may hold anything: it ends at the last ')' */
    if (!p) return false;
    p++;
    for (int field = 3; field < 14; field++) /* state .. cmajflt */
        if (!skip_field(&p)) return false;
    unsigned long long ut, st;
    if (!next_ull(&p, &ut) || !next_ull(&p, &st)) return false;
    *ticks = ut + st;
    return true;
}

bool tb_proc_statm_rss(const char *text, long long *pages)
{
    if (!text) return false;
    const char *p = text;
    unsigned long long size, rss;
    if (!next_ull(&p, &size) || !next_ull(&p, &rss) || rss > (unsigned long long)(1LL << 50)) return false;
    *pages = (long long)rss;
    return true;
}

void tb_res_proc_feed(tb_res_proc *p, int pid, bool ok, unsigned long long ticks, long long rss_bytes, double now, long clk_tck)
{
    if (pid != p->pid) proc_reset(p, pid);
    if (pid <= 0 || !ok) {
        p->alive = false;
        p->have = false;
        p->cpu = 0.0f;
        p->rss = -1;
        return;
    }
    p->alive = true;
    p->rss = rss_bytes;
    if (p->have) {
        double dt = now - p->at;
        if (dt > 0.0 && ticks >= p->ticks && clk_tck > 0) {
            double cpu = (double)(ticks - p->ticks) / (double)clk_tck / dt * 100.0;
            p->cpu = (float)(cpu > 1e5 ? 1e5 : cpu);
            tb_res_ring_push(&p->hist, p->cpu);
        } else {
            p->cpu = 0.0f; /* the clock stood still or the count went back: no share this time */
        }
    }
    p->have = true;
    p->ticks = ticks;
    p->at = now;
}

#define WARMUP_S 3.0
#define WARMUP_BYTES 16384

void tb_res_disk_feed(tb_res *r, bool writing, bool paused, long long size, double now)
{
    if (!writing) {
        r->writing = r->paused = false;
        r->bps = 0.0;
        return;
    }
    if (!r->writing || size < r->size) { /* a new file: measure from here */
        r->writing = true;
        r->paused = paused;
        r->size = size;
        r->size_at = now;
        r->grown = 0;
        r->active = 0.0;
        r->bps = 0.0;
        return;
    }
    double dt = now - r->size_at;
    if (!(dt > 0.0)) return;
    bool resumed = r->paused && !paused;
    r->paused = paused;
    if (resumed) { /* the interval spans the pause: it is not recording time, count from here */
        r->size = size;
        r->size_at = now;
        return;
    }
    if (!paused) { /* the time since the last look counts as recording when it is recording now */
        r->grown += size - r->size;
        r->active += dt;
        tb_res_ring_push(&r->disk, (float)((double)(size - r->size) / dt));
        if (r->active >= WARMUP_S && r->grown >= WARMUP_BYTES) r->bps = (double)r->grown / r->active;
    }
    r->size = size;
    r->size_at = now;
}

bool tb_res_measured(const tb_res *r)
{
    return r->writing && r->bps > 0.0;
}

double tb_res_typical_bps(const char *format, int rate, bool stems)
{
    double hz = rate > 0 ? rate : 48000.0;
    double per;
    if (format && strcmp(format, "wav") == 0) per = hz * 2.0 * 2.0;        /* 16-bit stereo, raw */
    else if (format && strcmp(format, "opus") == 0) per = 12000.0;         /* about 48 kbit/s a channel */
    else if (format && strcmp(format, "mp3") == 0) per = 24000.0;          /* high VBR, about 192 kbit/s */
    else per = 125000.0 * hz / 48000.0;                                   /* flac: about 1 Mbit/s for speech and music */
    return stems ? per * 4.0 : per;                                       /* the mix and three channel files */
}

double tb_res_bps(const tb_res *r, const char *format, int rate, bool stems)
{
    if (tb_res_measured(r)) return r->bps;
    return tb_res_typical_bps(format, rate, stems);
}

double tb_res_time_left(long long free_bytes, double bps)
{
    if (free_bytes < 0 || !(bps > 0.0)) return -1.0;
    return (double)free_bytes / bps;
}

void tb_res_duration_text(double s, char *out, unsigned n)
{
    if (n == 0) return;
    if (!(s >= 0.0)) {
        snprintf(out, n, "?");
    } else if (s >= 365.0 * 86400.0) {
        snprintf(out, n, "over a year");
    } else if (s >= 48.0 * 3600.0) { /* days, not "123 h": always 2 or more */
        snprintf(out, n, "%d days", (int)(s / 86400.0));
    } else if (s >= 3600.0) {
        int m = (int)(s / 60.0);
        snprintf(out, n, "%d h %d min", m / 60, m % 60);
    } else {
        snprintf(out, n, "%d min", (int)(s / 60.0));
    }
}
