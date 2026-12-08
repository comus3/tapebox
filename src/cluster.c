#include "cluster.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ROWS 3000 /* grouped pair by pair (a table of n x n); more rows than this join the groups afterwards */
#define REFINE 3

static float dot(const float *a, const float *b, size_t dim)
{
    float sum = 0.0f;
    for (size_t i = 0; i < dim; i++) sum += a[i] * b[i];
    return sum;
}

/* the most alike other group of group i */
static void nearest(const float *sim, const bool *alive, size_t m, size_t i, size_t *nn, float *nnsim)
{
    nn[i] = m;
    nnsim[i] = -2.0f;
    for (size_t k = 0; k < m; k++) {
        if (k == i || !alive[k]) continue;
        if (sim[i * m + k] > nnsim[i]) {
            nnsim[i] = sim[i * m + k];
            nn[i] = k;
        }
    }
}

/* Groups the m picked rows: the two most alike groups become one (their likeness to a third group is
 * the average over their pieces), again and again, until the most alike are less alike than
 * `together` (or `want` groups are left). group[i] gets a group number 0..count-1. */
static int agglomerate(const float *rows, const size_t *pick, size_t m, size_t dim, const tb_cluster_opts *o, int *group)
{
    float *sim = malloc(m * m * sizeof *sim), *nnsim = malloc(m * sizeof *nnsim);
    size_t *nn = malloc(m * sizeof *nn), *size = malloc(m * sizeof *size), *leader = malloc(m * sizeof *leader);
    bool *alive = malloc(m * sizeof *alive);
    int count = 0;
    if (sim && nnsim && nn && size && leader && alive) {
        for (size_t i = 0; i < m; i++) {
            for (size_t k = i; k < m; k++) {
                float s = i == k ? 1.0f : dot(rows + pick[i] * dim, rows + pick[k] * dim, dim);
                sim[i * m + k] = s;
                sim[k * m + i] = s;
            }
            alive[i] = true;
            size[i] = 1;
            leader[i] = i;
        }
        for (size_t i = 0; i < m; i++) nearest(sim, alive, m, i, nn, nnsim);
        size_t groups = m;
        while (groups > 1) {
            size_t a = m;
            for (size_t i = 0; i < m; i++)
                if (alive[i] && nn[i] < m && (a == m || nnsim[i] > nnsim[a])) a = i;
            if (a == m) break;
            if (o->want > 0 ? groups <= (size_t)o->want : nnsim[a] < o->together) break;
            size_t b = nn[a];
            float wa = (float)size[a], wb = (float)size[b];
            for (size_t k = 0; k < m; k++) {
                if (!alive[k] || k == a || k == b) continue;
                float s = (wa * sim[a * m + k] + wb * sim[b * m + k]) / (wa + wb);
                sim[a * m + k] = s;
                sim[k * m + a] = s;
            }
            size[a] += size[b];
            alive[b] = false;
            groups--;
            for (size_t i = 0; i < m; i++)
                if (leader[i] == b) leader[i] = a;
            nearest(sim, alive, m, a, nn, nnsim);
            for (size_t k = 0; k < m; k++) {
                if (!alive[k] || k == a) continue;
                if (nn[k] == a || nn[k] == b)
                    nearest(sim, alive, m, k, nn, nnsim);
                else if (sim[k * m + a] > nnsim[k]) {
                    nnsim[k] = sim[k * m + a];
                    nn[k] = a;
                }
            }
        }
        /* group numbers without holes */
        for (size_t i = 0; i < m; i++) group[i] = -1;
        for (size_t i = 0; i < m; i++) {
            if (group[leader[i]] < 0) group[leader[i]] = count++;
            group[i] = group[leader[i]];
        }
    }
    free(sim);
    free(nnsim);
    free(nn);
    free(size);
    free(leader);
    free(alive);
    return count;
}

/* each group's middle: the direction its pieces point in together (length 1), and its weight */
static void middles(const float *rows, size_t n, size_t dim, const float *weight, const int *labels, int count,
                    float *mid, double *held)
{
    memset(mid, 0, (size_t)count * dim * sizeof *mid);
    for (int c = 0; c < count; c++) held[c] = 0.0;
    for (size_t i = 0; i < n; i++) {
        if (labels[i] < 0) continue;
        float w = weight ? weight[i] : 1.0f;
        float *m = mid + (size_t)labels[i] * dim;
        for (size_t k = 0; k < dim; k++) m[k] += w * rows[i * dim + k];
        held[labels[i]] += (double)w;
    }
    for (int c = 0; c < count; c++) {
        float *m = mid + (size_t)c * dim;
        float norm = sqrtf(dot(m, m, dim));
        if (norm > 0.0f)
            for (size_t k = 0; k < dim; k++) m[k] /= norm;
    }
}

/* every row to the group whose middle it is most like (groups with held 0 are gone) */
static void assign(const float *rows, size_t n, size_t dim, const float *mid, const double *held, int count, int *labels)
{
    for (size_t i = 0; i < n; i++) {
        float best = -2.0f;
        int at = -1;
        for (int c = 0; c < count; c++) {
            if (!(held[c] > 0.0)) continue;
            float s = dot(rows + i * dim, mid + (size_t)c * dim, dim);
            if (s > best) {
                best = s;
                at = c;
            }
        }
        labels[i] = at;
    }
}

int tb_cluster(const float *rows, size_t n, size_t dim, const float *weight, const tb_cluster_opts *o, int *labels)
{
    if (n == 0 || dim == 0) return 0;
    /* the rows that make the voices: the sure ones (all of them when none is), spread over the whole
     * recording when there are more than can be grouped pair by pair */
    size_t sure = 0;
    for (size_t i = 0; i < n; i++)
        if (weight && (double)weight[i] >= o->sure) sure++;
    bool all = sure == 0;
    if (all) sure = n;
    size_t m = sure < MAX_ROWS ? sure : MAX_ROWS;
    size_t *pick = malloc(m * sizeof *pick);
    int *group = malloc(m * sizeof *group);
    float *mid = NULL;
    double *held = NULL;
    int count = 0, result = 0;
    if (pick && group) {
        size_t seen = 0, taken = 0;
        for (size_t i = 0; i < n && taken < m; i++) {
            if (!all && (double)weight[i] < o->sure) continue;
            if (seen * m / sure >= taken) pick[taken++] = i;
            seen++;
        }
        m = taken;
        count = m > 0 ? agglomerate(rows, pick, m, dim, o, group) : 0;
    }
    if (count > 0) {
        mid = malloc((size_t)count * dim * sizeof *mid);
        held = malloc((size_t)count * sizeof *held);
    }
    if (count > 0 && mid && held) {
        for (size_t i = 0; i < n; i++) labels[i] = -1;
        for (size_t i = 0; i < m; i++) labels[pick[i]] = group[i];
        middles(rows, n, dim, weight, labels, count, mid, held);
        if (o->want == 0) {
            /* a group that holds next to nothing is a cough or a laugh, not a person */
            double total = 0.0;
            int biggest = 0;
            for (int c = 0; c < count; c++) {
                total += held[c];
                if (held[c] > held[biggest]) biggest = c;
            }
            for (int c = 0; c < count; c++)
                if (c != biggest && (held[c] < o->min_share * total || held[c] < o->min_weight)) held[c] = 0.0;
        }
        for (int pass = 0; pass < REFINE; pass++) {
            assign(rows, n, dim, mid, held, count, labels);
            middles(rows, n, dim, weight, labels, count, mid, held);
        }
        /* two groups that turn out to be one voice; and never more voices than allowed */
        for (;;) {
            int a = -1, b = -1, alive = 0;
            float best = -2.0f;
            for (int c = 0; c < count; c++) {
                if (!(held[c] > 0.0)) continue;
                alive++;
                for (int d = c + 1; d < count; d++) {
                    if (!(held[d] > 0.0)) continue;
                    float s = dot(mid + (size_t)c * dim, mid + (size_t)d * dim, dim);
                    if (s > best) {
                        best = s;
                        a = c;
                        b = d;
                    }
                }
            }
            bool too_many = o->most > 0 && alive > o->most;
            if (a < 0 || !(too_many || (o->want == 0 && best >= o->same))) break;
            for (size_t i = 0; i < n; i++)
                if (labels[i] == b) labels[i] = a;
            middles(rows, n, dim, weight, labels, count, mid, held);
        }
        /* numbered in the order they first speak */
        int *number = malloc((size_t)count * sizeof *number);
        if (number) {
            for (int c = 0; c < count; c++) number[c] = -1;
            for (size_t i = 0; i < n; i++) {
                if (labels[i] < 0) continue;
                if (number[labels[i]] < 0) number[labels[i]] = result++;
                labels[i] = number[labels[i]];
            }
            free(number);
        }
    }
    free(pick);
    free(group);
    free(mid);
    free(held);
    return result;
}

double tb_cluster_middle(const float *rows, size_t n, size_t dim, const float *weight, const int *labels, int label, float *out)
{
    double held = 0.0;
    memset(out, 0, dim * sizeof *out);
    for (size_t i = 0; i < n; i++) {
        if (labels[i] != label) continue;
        float w = weight ? weight[i] : 1.0f;
        for (size_t k = 0; k < dim; k++) out[k] += w * rows[i * dim + k];
        held += (double)w;
    }
    float norm = sqrtf(dot(out, out, dim));
    if (norm > 0.0f)
        for (size_t k = 0; k < dim; k++) out[k] /= norm;
    return held;
}

size_t tb_spans_cut(double start, double end, tb_span *out, size_t max)
{
    double length = end - start;
    size_t n = 0;
    if (!(length >= TB_SPAN_MIN) || max == 0) return 0;
    if (length <= TB_SPAN_WHOLE) {
        out[n++] = (tb_span){.start = start, .end = end, .voice = -1};
        return n;
    }
    for (double at = start; n < max; at += TB_SPAN_HOP) {
        if (at + TB_SPAN_WINDOW >= end) {
            out[n++] = (tb_span){.start = end - TB_SPAN_WINDOW, .end = end, .voice = -1};
            break;
        }
        out[n++] = (tb_span){.start = at, .end = at + TB_SPAN_WINDOW, .voice = -1};
    }
    return n;
}

int tb_span_voice(const tb_span *spans, size_t n, double t, double reach)
{
    /* the first piece that starts after t: the ones around t come just before it */
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (spans[mid].start <= t)
            lo = mid + 1;
        else
            hi = mid;
    }
    int inside = -1, near = -1;
    double inside_gap = 0.0, near_gap = 0.0;
    /* pieces are at most a few seconds long and in order: looking a little way back and ahead is enough */
    size_t from = lo > 64 ? lo - 64 : 0, to = lo + 2 < n ? lo + 2 : n;
    for (size_t i = from; i < to; i++) {
        const tb_span *s = &spans[i];
        if (s->voice < 0) continue;
        if (t >= s->start && t <= s->end) {
            double gap = fabs(t - (s->start + s->end) / 2.0);
            if (inside < 0 || gap < inside_gap) {
                inside = s->voice;
                inside_gap = gap;
            }
        } else {
            double gap = t < s->start ? s->start - t : t - s->end;
            if (gap <= reach && (near < 0 || gap < near_gap)) {
                near = s->voice;
                near_gap = gap;
            }
        }
    }
    return inside >= 0 ? inside : near;
}

void tb_voices_smooth(int *voice, size_t n, size_t min_run)
{
    if (n == 0) return;
    /* words nobody was heard at: the word before, else the first known one after */
    for (size_t i = 1; i < n; i++)
        if (voice[i] < 0) voice[i] = voice[i - 1];
    for (size_t i = n - 1; i > 0; i--)
        if (voice[i - 1] < 0) voice[i - 1] = voice[i];
    for (;;) {
        /* the shortest run that is too short, joined to its longer neighbour; until none is left */
        size_t best_at = n, best_len = 0, best_prev = 0, best_next = 0;
        size_t prev_len = 0;
        for (size_t at = 0; at < n;) {
            size_t len = 1;
            while (at + len < n && voice[at + len] == voice[at]) len++;
            size_t next_len = 0;
            for (size_t k = at + len; k < n && voice[k] == voice[at + len]; k++) next_len++;
            if (len < min_run && (prev_len > 0 || next_len > 0) && (best_at == n || len < best_len)) {
                best_at = at;
                best_len = len;
                best_prev = prev_len;
                best_next = next_len;
            }
            prev_len = len;
            at += len;
        }
        if (best_at == n) break;
        int to = best_prev >= best_next ? voice[best_at - 1] : voice[best_at + best_len];
        for (size_t k = best_at; k < best_at + best_len; k++) voice[k] = to;
    }
}
