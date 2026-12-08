#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cluster.h"

#define DIM 32

/* a small generator of its own: the same rows on every run */
static unsigned seed = 12345;
static float noise(void)
{
    seed = seed * 1103515245u + 12345u;
    return (float)((seed >> 16) & 0x7fff) / 16384.0f - 1.0f;
}

/* a row near the direction of `voice` (each voice has its own axis), of length 1 */
static void row(float *out, int voice, float spread)
{
    float norm = 0.0f;
    for (int k = 0; k < DIM; k++) {
        out[k] = (k == voice ? 1.0f : 0.0f) + spread * noise();
        norm += out[k] * out[k];
    }
    norm = sqrtf(norm);
    for (int k = 0; k < DIM; k++) out[k] /= norm;
}

static void test_voices(void)
{
    enum { N = 90 };
    static float rows[N * DIM], weight[N];
    int labels[N], truth[N];
    tb_cluster_opts o = TB_CLUSTER_DEFAULTS;
    /* three people taking turns; the second one speaks first */
    for (int i = 0; i < N; i++) {
        truth[i] = ((i / 5) + 1) % 3;
        row(rows + i * DIM, truth[i], 0.12f);
        weight[i] = 2.0f;
    }
    int k = tb_cluster(rows, N, DIM, weight, &o, labels);
    CHECK(k == 3);
    bool same = true;
    for (int i = 0; i < N; i++)
        for (int m = 0; m < N; m++)
            if ((truth[i] == truth[m]) != (labels[i] == labels[m])) same = false;
    CHECK(same);
    CHECK(labels[0] == 0 && labels[5] == 1 && labels[10] == 2); /* numbered as they first speak */

    /* told how many there are */
    o.want = 2;
    CHECK(tb_cluster(rows, N, DIM, weight, &o, labels) == 2);
    o.want = 1;
    CHECK(tb_cluster(rows, N, DIM, weight, &o, labels) == 1 && labels[N - 1] == 0);
    o.want = 0;
    o.most = 2;
    CHECK(tb_cluster(rows, N, DIM, weight, &o, labels) == 2);

    /* one voice, noisy: still one */
    o = TB_CLUSTER_DEFAULTS;
    for (int i = 0; i < N; i++) row(rows + i * DIM, 4, 0.2f);
    CHECK(tb_cluster(rows, N, DIM, weight, &o, labels) == 1);

    CHECK(tb_cluster(rows, 1, DIM, weight, &o, labels) == 1 && labels[0] == 0);
    CHECK(tb_cluster(rows, 0, DIM, weight, &o, labels) == 0);
}

static void test_small_and_unsure(void)
{
    enum { N = 62 };
    static float rows[N * DIM], weight[N];
    int labels[N];
    tb_cluster_opts o = TB_CLUSTER_DEFAULTS;
    /* two people, and one cough that sounds like nobody: too little to be a third voice */
    for (int i = 0; i < 60; i++) {
        row(rows + i * DIM, i < 30 ? 0 : 1, 0.1f);
        weight[i] = 2.0f;
    }
    row(rows + 60 * DIM, 7, 0.05f);
    row(rows + 61 * DIM, 7, 0.05f);
    weight[60] = weight[61] = 1.5f;
    CHECK(tb_cluster(rows, N, DIM, weight, &o, labels) == 2);
    CHECK(labels[60] >= 0 && labels[60] < 2);
    /* the same two rows with enough speech behind them are a voice */
    weight[60] = weight[61] = 6.0f;
    CHECK(tb_cluster(rows, N, DIM, weight, &o, labels) == 3 && labels[60] == 2 && labels[61] == 2);

    /* short pieces do not make voices, they join them */
    o.sure = 1.2;
    weight[60] = weight[61] = 0.8f;
    CHECK(tb_cluster(rows, N, DIM, weight, &o, labels) == 2);
    /* nothing but short pieces: they are all there is to go on */
    for (int i = 0; i < N; i++) weight[i] = 0.8f;
    o.min_weight = 0.0;
    o.min_share = 0.0;
    CHECK(tb_cluster(rows, N, DIM, weight, &o, labels) == 3);
}

static void test_many_rows(void)
{
    enum { N = 3600 }; /* more than are grouped pair by pair: the rest join afterwards */
    float *rows = malloc(sizeof(float) * N * DIM), *weight = malloc(sizeof(float) * N);
    int *labels = malloc(sizeof(int) * N);
    tb_cluster_opts o = TB_CLUSTER_DEFAULTS;
    CHECK(rows && weight && labels);
    if (rows && weight && labels) {
        for (int i = 0; i < N; i++) {
            row(rows + i * DIM, (i / 40) % 2, 0.1f);
            weight[i] = 2.0f;
        }
        CHECK(tb_cluster(rows, N, DIM, weight, &o, labels) == 2);
        bool right = true;
        for (int i = 0; i < N; i++)
            if (labels[i] != (i / 40) % 2) right = false;
        CHECK(right);
    }
    free(rows);
    free(weight);
    free(labels);
}

static void test_spans(void)
{
    tb_span s[16];
    CHECK(tb_spans_cut(1.0, 1.5, s, 16) == 0); /* too short to say who speaks */
    CHECK(tb_spans_cut(1.0, 3.5, s, 16) == 1 && s[0].start == 1.0 && s[0].end == 3.5 && s[0].voice == -1);
    size_t n = tb_spans_cut(10.0, 15.5, s, 16);
    CHECK(n == 5 && s[0].start == 10.0 && s[0].end == 12.0 && s[1].start == 11.0);
    CHECK(s[4].end == 15.5 && s[4].start == 13.5); /* the last piece ends with the stretch */
    CHECK(tb_spans_cut(0.0, 100.0, s, 4) == 4);
    CHECK(tb_spans_cut(5.0, 4.0, s, 16) == 0);

    tb_span v[] = {{0.0, 2.0, 0}, {1.0, 3.0, 0}, {2.0, 4.0, 1}, {3.0, 5.0, 1}, {9.0, 10.0, 2}, {20.0, 21.0, -1}};
    CHECK(tb_span_voice(v, 6, 0.5, 1.0) == 0);
    CHECK(tb_span_voice(v, 6, 2.4, 1.0) == 0);  /* nearer the middle of 1..3 than of 2..4 */
    CHECK(tb_span_voice(v, 6, 3.1, 1.0) == 1);
    CHECK(tb_span_voice(v, 6, 5.5, 1.0) == 1);  /* nobody there: the piece half a second away */
    CHECK(tb_span_voice(v, 6, 7.0, 1.0) == -1); /* too far from everybody */
    CHECK(tb_span_voice(v, 6, 7.0, 3.0) == 1 && tb_span_voice(v, 6, 7.6, 3.0) == 2);
    CHECK(tb_span_voice(v, 6, 20.5, 1.0) == -1); /* a piece nobody was given */
    CHECK(tb_span_voice(v, 0, 1.0, 1.0) == -1);
}

static void test_smooth(void)
{
    int a[] = {0, 0, 0, 1, 0, 0, 0, 0};
    tb_voices_smooth(a, 8, 3);
    for (int i = 0; i < 8; i++) CHECK(a[i] == 0);
    int b[] = {0, 0, 0, 0, 1, 1, 1, 1, 1};
    tb_voices_smooth(b, 9, 3);
    CHECK(b[3] == 0 && b[4] == 1);
    int c[] = {-1, -1, 2, 2, -1, 2, -1};
    tb_voices_smooth(c, 7, 3);
    for (int i = 0; i < 7; i++) CHECK(c[i] == 2);
    int d[] = {0, 1, 1, 1, 1, 1, 0, 0, 2, 2, 2, 2};
    tb_voices_smooth(d, 12, 3);
    CHECK(d[0] == 1 && d[6] == 1 && d[7] == 1 && d[8] == 2); /* a short run goes to its longer neighbour */
    int e[] = {0, 1};
    tb_voices_smooth(e, 2, 3);
    CHECK(e[0] == e[1]);
    int f[] = {3};
    tb_voices_smooth(f, 1, 3);
    CHECK(f[0] == 3);
    tb_voices_smooth(f, 0, 3);
}

int main(void)
{
    test_voices();
    test_small_and_unsure();
    test_many_rows();
    test_spans();
    test_smooth();
    return check_result("test_cluster");
}
