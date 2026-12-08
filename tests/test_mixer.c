#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "mixer.h"
#include "ring.h"

#define N 512

static float peak_of(const float *x, uint32_t n, int side)
{
    float p = 0.0f;
    for (uint32_t i = 0; i < n; i++)
        if (fabsf(x[2 * i + (uint32_t)side]) > p) p = fabsf(x[2 * i + (uint32_t)side]);
    return p;
}

static void test_ring(void)
{
    tb_ring r;
    CHECK(!tb_ring_init(&r, 12)); /* not a power of two */
    CHECK(!tb_ring_init(&r, 0));
    CHECK(tb_ring_init(&r, 8));
    float in[8] = {1, 2, 3, 4, 5, 6, 7, 8}, out[8];
    CHECK(tb_ring_space(&r) == 8 && tb_ring_avail(&r) == 0);
    CHECK(tb_ring_push(&r, in, 6) && tb_ring_avail(&r) == 6);
    CHECK(!tb_ring_push(&r, in, 3) && tb_ring_avail(&r) == 6); /* all or nothing */
    CHECK(tb_ring_pop(&r, out, 4) == 4 && out[0] == 1 && out[3] == 4);
    CHECK(tb_ring_push(&r, in, 5)); /* wraps */
    CHECK(tb_ring_pop(&r, out, 8) == 7 && out[0] == 5 && out[1] == 6 && out[2] == 1 && out[6] == 5);
    CHECK(tb_ring_push(&r, NULL, 8) && tb_ring_pop(&r, out, 8) == 8 && out[0] == 0.0f && out[7] == 0.0f); /* silence */
    CHECK(tb_ring_pop(&r, out, 8) == 0);
    /* the positions run freely past 2^32 */
    atomic_store(&r.w, 0xfffffffcu);
    atomic_store(&r.r, 0xfffffffcu);
    CHECK(tb_ring_push(&r, in, 8) && tb_ring_avail(&r) == 8 && tb_ring_space(&r) == 0);
    CHECK(tb_ring_pop(&r, out, 8) == 8 && memcmp(in, out, sizeof in) == 0);
    tb_ring_reset(&r);
    CHECK(tb_ring_avail(&r) == 0);
    tb_ring_free(&r);
    CHECK(!tb_ring_push(&r, in, 1) && tb_ring_pop(&r, out, 1) == 0); /* freed: harmless */
}

int main(void)
{
    test_ring();

    static float l[N], r[N], out[N * 2], stem_a[N * 2], stem_b[N * 2], stem_c[N * 2];
    for (int i = 0; i < N; i++) {
        l[i] = 0.25f;
        r[i] = -0.5f;
    }
    tb_mixer m;
    tb_mix_meter meter;
    tb_mix_params p = {.gain = {1.0f, 1.0f, 1.0f}, .master = 1.0f, .limiter = true};
    const float *in[TB_NCH][2] = {{l, r}, {NULL, NULL}, {NULL, NULL}};

    /* what goes in comes out, TB_LOOKAHEAD frames later, and the meters see it */
    tb_mixer_init(&m, 48000);
    tb_mixer_process(&m, &p, in, N, out, NULL, &meter);
    CHECK(out[0] == 0.0f && out[2 * (TB_LOOKAHEAD - 1)] == 0.0f);
    CHECK(fabsf(out[2 * TB_LOOKAHEAD] - 0.25f) < 1e-6f && fabsf(out[2 * TB_LOOKAHEAD + 1] + 0.5f) < 1e-6f);
    CHECK(meter.peak[0][0] == 0.25f && meter.peak[0][1] == 0.5f && meter.peak[1][0] == 0.0f);
    CHECK(fabsf(meter.out[0] - 0.25f) < 1e-6f && fabsf(meter.out[1] - 0.5f) < 1e-6f && meter.reduction == 1.0f);

    /* a fader moves over one block, without a jump */
    p.gain[0] = 0.5f;
    tb_mixer_process(&m, &p, in, N, out, NULL, &meter);
    float biggest_step = 0.0f;
    for (int i = 1; i < N; i++)
        if (fabsf(out[2 * i] - out[2 * (i - 1)]) > biggest_step) biggest_step = fabsf(out[2 * i] - out[2 * (i - 1)]);
    CHECK(biggest_step < 0.001f); /* 0.25 -> 0.125 over 512 frames */
    tb_mixer_process(&m, &p, in, N, out, NULL, &meter);
    CHECK(fabsf(out[2 * (N - 1)] - 0.125f) < 1e-5f);
    CHECK(meter.peak[0][0] == 0.25f); /* the meter is before the fader */

    /* a muted channel: out of the mix, silent in its own file; the others' files are as they came */
    p.gain[0] = 1.0f;
    p.mute[0] = true;
    const float *two[TB_NCH][2] = {{l, r}, {l, NULL}, {NULL, NULL}};
    float *stems[TB_NCH] = {stem_a, stem_b, stem_c};
    memset(stem_c, 0x7f, sizeof stem_c);
    tb_mixer_process(&m, &p, two, N, out, stems, &meter);
    tb_mixer_process(&m, &p, two, N, out, stems, &meter);
    CHECK(fabsf(out[2 * (N - 1)] - 0.25f) < 1e-5f && fabsf(out[2 * (N - 1) + 1]) < 1e-6f); /* only the call's left */
    CHECK(peak_of(stem_a, N, 0) == 0.0f && peak_of(stem_a, N, 1) == 0.0f);
    CHECK(stem_b[0] == 0.25f && stem_b[1] == 0.0f && stem_b[2 * (N - 1)] == 0.25f);
    CHECK(peak_of(stem_c, N, 0) == 0.0f); /* nothing plugged in: silence, not leftovers */
    CHECK(meter.peak[0][1] == 0.5f); /* a muted channel still shows what it hears */
    p.mute[0] = false;

    /* a channel's own file is as late as the mix: a click sits on the same frame in both */
    tb_mixer_init(&m, 48000);
    static float tick[N], quiet[N];
    memset(tick, 0, sizeof tick);
    memset(quiet, 0, sizeof quiet);
    tick[100] = 0.5f;
    const float *ticking[TB_NCH][2] = {{quiet, quiet}, {tick, tick}, {NULL, NULL}};
    tb_mixer_process(&m, &p, ticking, N, out, stems, &meter);
    CHECK(out[2 * (100 + TB_LOOKAHEAD)] == 0.5f && stem_b[2 * (100 + TB_LOOKAHEAD)] == 0.5f);
    CHECK(stem_b[2 * 100] == 0.0f && stem_b[2 * (99 + TB_LOOKAHEAD)] == 0.0f && stem_b[2 * (101 + TB_LOOKAHEAD)] == 0.0f);
    CHECK(peak_of(stem_a, N, 0) == 0.0f && peak_of(stem_c, N, 0) == 0.0f);
    /* the delay runs while no file is written, so a file never starts with sound from long ago */
    tick[100] = 0.0f;
    tick[N - 10] = 0.25f;
    tb_mixer_process(&m, &p, ticking, N, out, NULL, &meter);
    tick[N - 10] = 0.0f;
    tb_mixer_process(&m, &p, ticking, N, out, stems, &meter);
    CHECK(stem_b[2 * (TB_LOOKAHEAD - 10)] == 0.25f && out[2 * (TB_LOOKAHEAD - 10)] == 0.25f);
    tb_mixer_process(&m, &p, ticking, N, out, stems, &meter);
    CHECK(peak_of(stem_b, N, 0) == 0.0f);
    /* a block that is not a multiple of the delay: the place in it is kept */
    tick[3] = 0.125f;
    tb_mixer_process(&m, &p, ticking, 200, out, stems, &meter);
    tick[3] = 0.0f;
    tb_mixer_process(&m, &p, ticking, 200, out, stems, &meter);
    CHECK(stem_b[2 * (3 + TB_LOOKAHEAD - 200)] == 0.125f && out[2 * (3 + TB_LOOKAHEAD - 200)] == 0.125f);

    /* a broken stream (NaN, infinity) does not reach the file */
    static float bad[N];
    for (int i = 0; i < N; i++) bad[i] = i % 3 == 0 ? NAN : i % 3 == 1 ? INFINITY : 0.1f;
    const float *broken[TB_NCH][2] = {{bad, bad}, {NULL, NULL}, {NULL, NULL}};
    tb_mixer_init(&m, 48000);
    tb_mixer_process(&m, &p, broken, N, out, stems, &meter);
    bool finite = true;
    for (int i = 0; i < N * 2; i++)
        if (!isfinite(out[i]) || !isfinite(stem_a[i])) finite = false;
    CHECK(finite && fabsf(meter.peak[0][0] - 0.1f) < 1e-6f);

    /* the limiter: a sine three times too loud never passes the ceiling, and it is not just clipped flat */
    static float loud[N];
    tb_mixer_init(&m, 48000);
    p = (tb_mix_params){.gain = {3.0f, 1.0f, 1.0f}, .master = 1.0f, .limiter = true};
    const float *hot[TB_NCH][2] = {{loud, loud}, {NULL, NULL}, {NULL, NULL}};
    float top = 0.0f, low = 1.0f;
    int flat = 0;
    for (int block = 0; block < 40; block++) {
        for (int i = 0; i < N; i++) loud[i] = sinf(2.0f * (float)M_PI * 440.0f * (float)(block * N + i) / 48000.0f);
        tb_mixer_process(&m, &p, hot, N, out, NULL, &meter);
        if (meter.out[0] > top) top = meter.out[0];
        if (meter.reduction < low) low = meter.reduction;
        for (int i = 0; block > 4 && i < N; i++)
            if (fabsf(out[2 * i]) >= TB_CEILING) flat++;
    }
    CHECK(top <= TB_CEILING + 1e-6f && top > 0.85f);
    CHECK(low < 0.31f && low > 0.25f); /* about 0.891 / 3 */
    CHECK(flat < 40); /* once settled the gain does the work, the clamp only catches strays */
    /* low bass: the peaks fall for longer than the look-ahead, so the wanted gain rises frame after frame.
     * The queue of the sliding minimum must not grow past the window (it once did, and the bass got clipped). */
    tb_mixer_init(&m, 48000);
    p = (tb_mix_params){.gain = {2.0f, 1.0f, 1.0f}, .master = 1.0f, .limiter = true};
    uint32_t most = 0;
    flat = 0;
    low = 1.0f;
    for (int block = 0; block < 60; block++) {
        for (int i = 0; i < N; i++) loud[i] = sinf(2.0f * (float)M_PI * 30.0f * (float)(block * N + i) / 48000.0f);
        tb_mixer_process(&m, &p, hot, N, out, NULL, &meter);
        if (m.count > most) most = m.count;
        if (block > 10 && meter.reduction < low) low = meter.reduction;
        for (int i = 0; block > 10 && i < N; i++)
            if (fabsf(out[2 * i]) >= TB_CEILING) flat++;
    }
    CHECK(most <= TB_LOOKAHEAD + 1);
    CHECK(low < 0.4460f && low > 0.4400f); /* 0.891 / 2: the gain goes all the way down */
    CHECK(flat < 200); /* of 25000 frames: only the tops touch the ceiling (620 when the queue overflowed) */
    /* the same with a slow fall from far too loud: the gain follows it back up, it does not stay down */
    tb_mixer_init(&m, 48000);
    p = (tb_mix_params){.gain = {1.0f, 1.0f, 1.0f}, .master = 1.0f, .limiter = true};
    most = 0;
    for (int block = 0; block < 400; block++) {
        for (int i = 0; i < N; i++) {
            float t = (float)(block * N + i) / 48000.0f;
            loud[i] = t < 2.0f ? 4.0f * expf(-3.0f * t) : 0.5f; /* a decay, then steady and well under the ceiling */
        }
        tb_mixer_process(&m, &p, hot, N, out, NULL, &meter);
        if (m.count > most) most = m.count;
    }
    CHECK(most <= TB_LOOKAHEAD + 1);
    CHECK(meter.reduction > 0.99f && fabsf(out[2 * (N - 1)] - 0.5f) < 0.01f);

    /* one sudden peak in quiet sound: the gain is already down when it comes out */
    tb_mixer_init(&m, 48000);
    p.gain[0] = 1.0f;
    static float click[N];
    memset(click, 0, sizeof click);
    click[300] = 4.0f;
    const float *sudden[TB_NCH][2] = {{click, click}, {NULL, NULL}, {NULL, NULL}};
    tb_mixer_process(&m, &p, sudden, N, out, NULL, &meter);
    memset(click, 0, sizeof click);
    static float after[N * 2];
    tb_mixer_process(&m, &p, sudden, N, after, NULL, &meter);
    CHECK(out[2 * 300] == 0.0f); /* not yet out */
    float seen = fabsf(after[2 * (300 + TB_LOOKAHEAD - N)]);
    CHECK(seen <= TB_CEILING + 1e-6f && seen > 0.8f);
    /* the limiter off: no gain change, a hard stop at full scale only */
    tb_mixer_init(&m, 48000);
    p = (tb_mix_params){.gain = {3.0f, 1.0f, 1.0f}, .master = 1.0f, .limiter = false};
    for (int i = 0; i < N; i++) loud[i] = 0.3f;
    tb_mixer_process(&m, &p, hot, N, out, NULL, &meter);
    tb_mixer_process(&m, &p, hot, N, out, NULL, &meter);
    CHECK(fabsf(out[2 * 100] - 0.9f) < 1e-5f && meter.reduction == 1.0f);
    for (int i = 0; i < N; i++) loud[i] = 0.5f;
    tb_mixer_process(&m, &p, hot, N, out, NULL, &meter);
    tb_mixer_process(&m, &p, hot, N, out, NULL, &meter);
    CHECK(out[2 * 100] == 1.0f);
    /* the master fader */
    tb_mixer_init(&m, 48000);
    p = (tb_mix_params){.gain = {1.0f, 1.0f, 1.0f}, .master = 0.5f, .limiter = true};
    tb_mixer_process(&m, &p, in, N, out, NULL, &meter);
    CHECK(fabsf(out[2 * (N - 1)] - 0.125f) < 1e-6f);
    /* an empty block is nothing */
    tb_mixer_process(&m, &p, in, 0, out, NULL, &meter);
    CHECK(meter.reduction == 1.0f && meter.out[0] == 0.0f);

    /* missing blocks are time */
    const uint64_t block = 21333333; /* 1024 frames at 48 kHz */
    CHECK(tb_gap_frames(1000000000, 1000000000, block, 48000) == 0);          /* right on time */
    CHECK(tb_gap_frames(1000000000, 1000000000 + block, block, 48000) == 0);  /* one block late: jitter */
    CHECK(tb_gap_frames(1000000000, 999000000, block, 48000) == 0);           /* early */
    CHECK(tb_gap_frames(1000000000, 2000000000, block, 48000) == 48000);      /* a second went missing */
    CHECK(tb_gap_frames(0, UINT64_C(3600000000000), block, 44100) == UINT64_C(158760000)); /* an hour */
    CHECK(tb_gap_frames(1000000000, 2000000000, block, 0) == 0);
    return check_result("test_mixer");
}
