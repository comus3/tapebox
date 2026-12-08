/* uires: /proc texts read right (odd process names too), CPU and memory over samples, the disk rate and the time left. */
#include <math.h>
#include <string.h>

#include "check.h"
#include "uires.h"

static bool near(double a, double b, double eps)
{
    return fabs(a - b) <= eps;
}

static void test_parse(void)
{
    unsigned long long t = 0;
    /* field 14 utime = 150, field 15 stime = 50 */
    const char stat[] = "4242 (tapebox) S 1 4242 4242 0 -1 4194560 2530 0 0 0 150 50 0 0 20 0 5 0 123456 512000000 3000 "
                        "18446744073709551615 1 1 0 0 0 0 0 4096 0 0 0 0 17 3 0 0 0 0 0\n";
    CHECK(tb_proc_stat_ticks(stat, &t) && t == 200);
    /* a name with spaces and parentheses: the last ')' ends it */
    const char odd[] = "77 (we (ird) name) R 1 77 77 0 -1 0 0 0 0 0 7 3 0 0 20 0 1 0 1 1 1\n";
    CHECK(tb_proc_stat_ticks(odd, &t) && t == 10);
    CHECK(!tb_proc_stat_ticks("", &t) && !tb_proc_stat_ticks("12 (x", &t) && !tb_proc_stat_ticks("12 (x) S 1 2", &t));
    CHECK(!tb_proc_stat_ticks(NULL, &t));
    CHECK(!tb_proc_stat_ticks("1 (x) S 1 1 1 0 -1 0 0 0 0 0 abc 3 0", &t));
    long long pages = 0;
    CHECK(tb_proc_statm_rss("51200 3000 800 10 0 2000 0\n", &pages) && pages == 3000);
    CHECK(!tb_proc_statm_rss("51200", &pages) && !tb_proc_statm_rss("", &pages) && !tb_proc_statm_rss(NULL, &pages));
    CHECK(!tb_proc_statm_rss("x y", &pages));
}

static void test_proc(void)
{
    tb_res r;
    tb_res_init(&r);
    tb_res_proc *p = &r.proc[TB_RES_ENGINE];
    CHECK(p->pid == 0 && p->rss < 0 && !p->have);
    tb_res_proc_feed(p, 4242, true, 1000, 4096LL * 3000, 10.0, 100);
    CHECK(p->have && p->alive && p->cpu == 0.0f && p->rss == 4096LL * 3000 && p->hist.n == 0); /* one sample: no share yet */
    tb_res_proc_feed(p, 4242, true, 1050, 4096LL * 3100, 11.0, 100); /* 50 ticks of 100 a second in 1 s: half a core */
    CHECK(near(p->cpu, 50.0, 0.01) && p->hist.n == 1 && near(tb_res_ring_at(&p->hist, 0), 50.0, 0.01));
    tb_res_proc_feed(p, 4242, true, 1450, 4096LL * 3100, 12.0, 100); /* 4 cores busy */
    CHECK(near(p->cpu, 400.0, 0.01) && near(tb_res_ring_max(&p->hist), 400.0, 0.01));
    /* the clock did not move, or ticks went back: no nonsense */
    tb_res_proc_feed(p, 4242, true, 1400, 4096LL * 3100, 12.0, 100);
    CHECK(p->cpu >= 0.0f && isfinite(p->cpu));
    /* a new pid starts afresh */
    tb_res_proc_feed(p, 5000, true, 7, 4096, 13.0, 100);
    CHECK(p->pid == 5000 && p->hist.n == 0 && p->cpu == 0.0f);
    /* gone */
    tb_res_proc_feed(p, 5000, false, 0, 0, 14.0, 100);
    CHECK(!p->alive && p->cpu == 0.0f && p->rss < 0);
    /* a minute and more of samples: the ring keeps the last 60 */
    for (int i = 0; i < 200; i++) tb_res_proc_feed(p, 5000, true, (unsigned long long)i * 10, 4096, 20.0 + i, 100);
    CHECK(p->hist.n == TB_RES_HIST && near(tb_res_ring_at(&p->hist, TB_RES_HIST - 1), 10.0, 0.01));
    CHECK(tb_res_ring_at(&p->hist, -1) == 0.0f && tb_res_ring_at(&p->hist, TB_RES_HIST) == 0.0f);
    /* pid 0: no process */
    tb_res_proc_feed(p, 0, true, 5, 5, 300.0, 100);
    CHECK(p->pid == 0 && !p->alive);
}

static void test_disk(void)
{
    tb_res r;
    tb_res_init(&r);
    /* the measured rate counts only after 3 s of growth (and some real data): until then, the typical one */
    tb_res_disk_feed(&r, true, false, 0, 1.0);
    CHECK(r.bps == 0.0 && tb_res_measured(&r) == false);
    tb_res_disk_feed(&r, true, false, 125000, 2.0);
    CHECK(r.bps == 0.0 && r.disk.n == 1 && near(tb_res_ring_at(&r.disk, 0), 125000.0, 1.0));
    CHECK(near(tb_res_bps(&r, "flac", 48000, false), 125000.0, 1.0)); /* the typical flac one */
    for (int i = 3; i < 10; i++) tb_res_disk_feed(&r, true, false, 100000LL * (i - 1), (double)i);
    CHECK(tb_res_measured(&r) && near(r.bps, 800000.0 / 8.0, 1.0)); /* the average over the whole recording */
    /* paused: nothing is counted, the rate is kept as it was */
    double kept = r.bps;
    for (int i = 10; i < 30; i++) tb_res_disk_feed(&r, true, true, 800000, (double)i);
    CHECK(r.paused && r.bps == kept && near(tb_res_bps(&r, "flac", 48000, false), kept, 0.01));
    tb_res_disk_feed(&r, true, false, 1000000, 31.0); /* resumed: the pause is not counted as recording time */
    CHECK(!r.paused && r.bps > kept * 0.95);
    /* the next recording: the size drops, the rate starts again */
    tb_res_disk_feed(&r, true, false, 1000, 40.0);
    CHECK(r.size == 1000 && r.bps == 0.0);
    tb_res_disk_feed(&r, false, false, 0, 41.0);
    CHECK(!r.writing && r.bps == 0.0);
    /* only a header for seconds (silence, a buffering encoder): never "a zero rate, days left" */
    tb_res_disk_feed(&r, true, false, 0, 50.0);
    for (int i = 51; i < 60; i++) tb_res_disk_feed(&r, true, false, 44, (double)i);
    CHECK(!tb_res_measured(&r) && near(tb_res_bps(&r, "flac", 48000, false), 125000.0, 1.0));
    tb_res_disk_feed(&r, false, false, 0, 61.0);
    /* the typical rates: flac is about 1 Mbit/s stereo at 48 kHz; wav is raw 16-bit; channel files add three */
    CHECK(near(tb_res_typical_bps("flac", 48000, false), 125000.0, 1.0));
    CHECK(near(tb_res_typical_bps("wav", 48000, false), 192000.0, 1.0));
    CHECK(near(tb_res_typical_bps("wav", 44100, false), 176400.0, 1.0));
    CHECK(near(tb_res_typical_bps("flac", 48000, true), 500000.0, 1.0));
    CHECK(tb_res_typical_bps("opus", 48000, false) > 5000.0 && tb_res_typical_bps("opus", 48000, false) < 30000.0);
    CHECK(tb_res_typical_bps("mp3", 48000, false) > 10000.0 && tb_res_typical_bps("banana", 0, false) > 0.0);
    /* idle: the typical rate; recording with a measured rate: that one */
    CHECK(near(tb_res_bps(&r, "flac", 48000, false), 125000.0, 1.0));
    tb_res_disk_feed(&r, true, false, 0, 20.0);
    for (int i = 21; i <= 24; i++) tb_res_disk_feed(&r, true, false, 60000LL * (i - 20), (double)i);
    CHECK(near(tb_res_bps(&r, "flac", 48000, false), 60000.0, 1.0));
    CHECK(near(tb_res_time_left(3600LL * 125000, 125000.0), 3600.0, 0.01));
    CHECK(tb_res_time_left(-1, 125000.0) < 0.0 && tb_res_time_left(1000, 0.0) < 0.0);
    char s[32];
    tb_res_duration_text(3600.0 * 3 + 60 * 12, s, sizeof s);
    CHECK(strcmp(s, "3 h 12 min") == 0);
    tb_res_duration_text(45 * 60.0, s, sizeof s);
    CHECK(strcmp(s, "45 min") == 0);
    tb_res_duration_text(47 * 3600.0 + 59 * 60.0, s, sizeof s);
    CHECK(strcmp(s, "47 h 59 min") == 0);
    tb_res_duration_text(48 * 3600.0, s, sizeof s);
    CHECK(strcmp(s, "2 days") == 0);
    tb_res_duration_text(9.2 * 86400.0, s, sizeof s);
    CHECK(strcmp(s, "9 days") == 0);
    tb_res_duration_text(364.9 * 86400.0, s, sizeof s);
    CHECK(strcmp(s, "364 days") == 0);
    tb_res_duration_text(365 * 86400.0, s, sizeof s);
    CHECK(strcmp(s, "over a year") == 0);
    tb_res_duration_text(1e30, s, sizeof s);
    CHECK(strcmp(s, "over a year") == 0);
    tb_res_duration_text(-1.0, s, sizeof s);
    CHECK(strcmp(s, "?") == 0);
    tb_res_duration_text(NAN, s, sizeof s);
    CHECK(strcmp(s, "?") == 0);
}

int main(void)
{
    test_parse();
    test_proc();
    test_disk();
    return check_result("uires");
}
