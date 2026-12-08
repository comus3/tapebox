/* cluster: which pieces of speech are the same voice. Each piece is a direction in space (voice.h);
 * pieces pointing the same way are put together until what is left are different people. Also here:
 * how a stretch of speech is cut into pieces, and which voice a word belongs to once they are known. */
#ifndef TB_CLUSTER_H
#define TB_CLUSTER_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    float together;    /* two groups are one voice when their pieces are, on average, this alike (cosine) */
    float same;        /* and two finished groups after all when their middles are this alike */
    int want;          /* 0: as many voices as are heard; else exactly this many */
    int most;          /* never more voices than this (0: no limit) */
    double min_share;  /* a group smaller than this share of the speech is not a voice of its own... */
    double min_weight; /* ...nor one with less speech than this (the unit of `weight`) */
    double sure;       /* rows standing for less speech than this join the voices, they do not make them */
} tb_cluster_opts;

/* what told real readers apart in the tests (tests/scribe.sh); careful rather than keen: one voice
 * called two is worse to read than two rare voices called one */
#define TB_CLUSTER_DEFAULTS ((tb_cluster_opts){.together = 0.30f, .same = 0.55f, .want = 0, .most = 8, .min_share = 0.02, .min_weight = 5.0, .sure = 0.0})

/* n rows of dim values, each of length 1; weight[i]: how much speech row i stands for (seconds).
 * labels[i] gets the voice of row i, 0..k-1 in the order the voices first speak. Returns k; 0 when
 * there is nothing to group or memory ran out. */
int tb_cluster(const float *rows, size_t n, size_t dim, const float *weight, const tb_cluster_opts *o, int *labels);

/* The middle of the rows labelled `label`: the direction they point in together (length 1), each row
 * counting for its weight. Returns the weight behind it (0: no such row, out is then all zeros). */
double tb_cluster_middle(const float *rows, size_t n, size_t dim, const float *weight, const int *labels, int label, float *out);

/* a piece of speech, and whose voice it is (-1: not known) */
typedef struct {
    double start, end;
    int voice;
} tb_span;

#define TB_SPAN_MIN 0.6    /* a shorter stretch says too little about who speaks */
#define TB_SPAN_WHOLE 3.0  /* up to this a stretch is one piece */
#define TB_SPAN_WINDOW 2.0 /* longer ones: pieces of this length... */
#define TB_SPAN_HOP 1.0    /* ...every so often (the last one ends with the stretch) */

/* the pieces of the stretch start..end, at most max; returns how many */
size_t tb_spans_cut(double start, double end, tb_span *out, size_t max);
/* The voice heard at time t: of the pieces around t, the one whose middle is nearest; when no piece
 * is around t, the nearest piece within `reach` seconds; else -1. spans are in order of start. */
int tb_span_voice(const tb_span *spans, size_t n, double t, double reach);
/* A run of fewer than min_run words between other voices is somebody's breath, not a change of
 * speaker: it joins the longer of its neighbours. Words without a voice (-1) take their neighbour's. */
void tb_voices_smooth(int *voice, size_t n, size_t min_run);

#endif
