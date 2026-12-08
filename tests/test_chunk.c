#include <math.h>
#include <stdbool.h>
#include <stddef.h>

#include "check.h"
#include "chunk.h"

static bool near(double a, double b)
{
    return fabs(a - b) < 1e-9;
}

static void test_cut(void)
{
    const tb_vspan one[] = {{0.0, 9.0}};
    /* a trailing pause counts once the whole of it is buffered, and the cut is in its middle */
    CHECK(near(tb_chunk_cut(one, 1, NULL, 0, 9.5, false), 0.0));
    CHECK(near(tb_chunk_cut(one, 1, NULL, 0, 9.7, false), 9.3));
    /* the 0.4 s gap is too short; the 0.8 s one comes after 8.6 s of speech */
    const tb_vspan three[] = {{0.0, 5.0}, {5.4, 9.0}, {9.8, 12.0}};
    CHECK(near(tb_chunk_cut(three, 3, NULL, 0, 12.0, false), 9.4));
    /* not enough speech before a short pause: wait, until the silence after it is long enough... */
    const tb_vspan short_talk[] = {{0.0, 3.0}, {4.0, 6.0}};
    CHECK(near(tb_chunk_cut(short_talk, 2, NULL, 0, 7.9, false), 0.0));
    /* ...2 s of it: what was said is not held back (a pause in the recording, somebody listening) */
    CHECK(near(tb_chunk_cut(short_talk, 2, NULL, 0, 8.0, false), 6.3));
    const tb_vspan held[] = {{0.0, 3.0}, {5.0, 6.0}};
    CHECK(near(tb_chunk_cut(held, 2, NULL, 0, 6.0, false), 4.0));
    /* or until TB_CHUNK_MAX: speech with no pause long enough (a talk, a video) */
    const tb_vspan breathless[] = {{0.0, 7.5}, {7.9, 30.0}};
    CHECK(near(tb_chunk_cut(breathless, 2, NULL, 0, 30.0, false), TB_CHUNK_MAX));
    CHECK(near(tb_chunk_cut(breathless, 2, NULL, 0, TB_CHUNK_MAX - 0.1, false), 0.0));
    const tb_vspan long_talk[] = {{0.0, 40.0}};
    CHECK(near(tb_chunk_cut(long_talk, 1, NULL, 0, 40.0, false), TB_CHUNK_MAX));
    CHECK(near(tb_chunk_cut(NULL, 0, NULL, 0, TB_CHUNK_MAX, false), TB_CHUNK_MAX));
    CHECK(near(tb_chunk_cut(NULL, 0, NULL, 0, TB_CHUNK_MAX - 1.0, false), 0.0));
    /* the live chunk comes soon enough for the first words to show within seconds */
    CHECK(TB_CHUNK_MAX <= 12.0 && TB_CHUNK_QUIET < TB_CHUNK_MAX);
    CHECK(TB_CHUNK_MAX + 1.0 <= 13.0); /* test_quietest's sound is this long */
    CHECK(near(tb_chunk_cut(NULL, 0, NULL, 0, 4.0, true), 4.0));
    CHECK(near(tb_chunk_cut(NULL, 0, NULL, 0, 0.0, true), 0.0));
    /* the recording ended: everything that is left */
    const tb_vspan little[] = {{0.5, 3.0}};
    CHECK(near(tb_chunk_cut(little, 1, NULL, 0, 4.0, true), 4.0));
}

/* speech with no pause: cut at the quietest moment of the last TB_CHUNK_QUIET seconds before TB_CHUNK_MAX */
static void test_quietest(void)
{
    enum { RATE = 1000, SECONDS = 13 };
    static float pcm[SECONDS * RATE]; /* TB_CHUNK_MAX and a second */
    size_t n = sizeof pcm / sizeof pcm[0];
    for (size_t i = 0; i < n; i++) pcm[i] = (i % 2) ? 0.5f : -0.5f; /* loud all along */
    /* a dip of 50 ms between two words, 1.3 s before the limit: the cut is in it */
    double dip = TB_CHUNK_MAX - 1.3;
    for (size_t i = (size_t)(dip * RATE); i < (size_t)((dip + 0.05) * RATE); i++) pcm[i] = 0.01f;
    const tb_vspan talk[] = {{0.0, TB_CHUNK_MAX + 1.0}};
    double cut = tb_chunk_cut(talk, 1, pcm, RATE, TB_CHUNK_MAX + 0.5, false);
    CHECK(cut >= dip && cut <= dip + 0.05);
    /* not yet at the limit: wait */
    CHECK(near(tb_chunk_cut(talk, 1, pcm, RATE, TB_CHUNK_MAX - 0.5, false), 0.0));
    /* a dip earlier than the last TB_CHUNK_QUIET seconds is not looked at */
    for (size_t i = 0; i < n; i++) pcm[i] = (i % 2) ? 0.5f : -0.5f;
    for (size_t i = 2 * RATE; i < 3 * RATE; i++) pcm[i] = 0.0f;
    cut = tb_chunk_cut(talk, 1, pcm, RATE, TB_CHUNK_MAX, false);
    CHECK(cut >= TB_CHUNK_MAX - TB_CHUNK_QUIET && cut <= TB_CHUNK_MAX);
    /* evenly loud: the latest moment (the chunk as long as it may be) */
    CHECK(tb_chunk_quietest(pcm, RATE, TB_CHUNK_MAX - TB_CHUNK_QUIET, TB_CHUNK_MAX) > TB_CHUNK_MAX - 0.05);
    /* nothing to look at: the start of the window */
    CHECK(near(tb_chunk_quietest(NULL, RATE, 3.0, 5.0), 3.0));
    CHECK(near(tb_chunk_quietest(pcm, RATE, 5.0, 5.0), 5.0));
    CHECK(near(tb_chunk_quietest(pcm, 0, 5.0, 6.0), 5.0));
    /* a pause that ends the chunk wins over the limit */
    const tb_vspan paused[] = {{0.0, 9.0}, {9.8, TB_CHUNK_MAX + 1.0}};
    CHECK(near(tb_chunk_cut(paused, 2, pcm, RATE, TB_CHUNK_MAX + 0.5, false), 9.4));
}

static void test_speech(void)
{
    const tb_vspan two[] = {{0.0, 5.0}, {5.4, 9.0}};
    CHECK(near(tb_chunk_speech(two, 2, 7.0), 6.6));
    CHECK(near(tb_chunk_speech(two, 2, 20.0), 8.6));
    CHECK(near(tb_chunk_speech(two, 2, 0.0), 0.0));
    CHECK(near(tb_chunk_speech(NULL, 0, 5.0), 0.0));
}

static void test_behind(void)
{
    double to = -1.0;
    CHECK(tb_live_behind(10.0, 131.0, &to) && near(to, 131.0));
    to = -1.0;
    CHECK(!tb_live_behind(10.0, 129.0, &to) && near(to, -1.0));
}

int main(void)
{
    test_cut();
    test_quietest();
    test_speech();
    test_behind();
    return check_result("test_chunk");
}
