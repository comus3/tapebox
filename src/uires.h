/* uires: the numbers of the resource panel. CPU and memory of the engine, of this window and of the transcriber
 * (from the text of /proc/<pid>/stat and /proc/<pid>/statm), the rate the recording grows on disk, the time the
 * free space lasts. Pure: texts and sizes in, numbers out; the caller (ui.c) reads the files once a second.
 * Nothing allocates: the histories are fixed rings. */
#ifndef TB_UIRES_H
#define TB_UIRES_H

#include <stdbool.h>

#define TB_RES_HIST 60 /* samples a sparkline shows: a minute at one a second */
enum { TB_RES_ENGINE, TB_RES_UI, TB_RES_SCRIBE, TB_RES_PROCS };

typedef struct {
    float v[TB_RES_HIST];
    int head, n;
} tb_res_ring; /* newest last; zero-initialise */
void tb_res_ring_push(tb_res_ring *r, float v);
float tb_res_ring_at(const tb_res_ring *r, int i_from_oldest); /* 0 outside 0..n-1 */
float tb_res_ring_max(const tb_res_ring *r);

typedef struct {
    int pid;                  /* 0: no process */
    bool alive;               /* the last look found it */
    bool have;                /* a first sample is there (the CPU share needs two) */
    unsigned long long ticks; /* user + system time at the last sample, in clock ticks */
    double at;
    float cpu;                /* percent of one core over the last interval */
    long long rss;            /* resident bytes, < 0 unknown */
    tb_res_ring hist;         /* cpu per sample */
} tb_res_proc;

typedef struct {
    tb_res_proc proc[TB_RES_PROCS];
    /* the file being written */
    bool writing, paused;
    long long size;   /* at the last sample */
    double size_at;
    long long grown;  /* bytes it grew while recording (not paused) */
    double active;    /* seconds of that */
    double bps;       /* grown / active once that means something (see tb_res_measured); 0: not yet */
    tb_res_ring disk; /* bytes a second per sample while recording */
} tb_res;

void tb_res_init(tb_res *r);

/* utime + stime from the text of /proc/<pid>/stat (the name in parentheses may hold spaces and parentheses) */
bool tb_proc_stat_ticks(const char *text, unsigned long long *ticks);
/* the resident set from the text of /proc/<pid>/statm, in pages */
bool tb_proc_statm_rss(const char *text, long long *pages);

/* One look at a process: ok = its files could be read (ticks and rss are then valid). A new pid starts afresh. */
void tb_res_proc_feed(tb_res_proc *p, int pid, bool ok, unsigned long long ticks, long long rss_bytes, double now, long clk_tck);
/* One look at the recording: writing = a file is being written and size is its size now; paused: it is held
 * (nothing is counted, the rate stays). A file that shrank is a new one (the next recording): it starts again.
 * The rate is the average over the whole recording, and it counts only after 3 s and 16 KB: a header or a
 * buffering encoder at the start must not read as "a zero rate, days left". */
void tb_res_disk_feed(tb_res *r, bool writing, bool paused, long long size, double now);
/* the measured rate is there (else the typical one is used) */
bool tb_res_measured(const tb_res *r);

/* what a format usually writes, bytes a second, for a stereo mix at `rate` Hz (channel files: three more files) */
double tb_res_typical_bps(const char *format, int rate, bool stems);
/* the bytes a second to count the free space with: the measured rate once there is one, else the typical one */
double tb_res_bps(const tb_res *r, const char *format, int rate, bool stems);
/* seconds the free space lasts at bps; < 0 unknown */
double tb_res_time_left(long long free_bytes, double bps);
/* "45 min", "3 h 12 min" (under 48 h), "9 days" (under a year), "over a year", "?" */
void tb_res_duration_text(double seconds, char *out, unsigned n);

#endif
