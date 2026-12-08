/* measure: what is in a sound file, for the end-to-end test.
 *   measure FILE [HZ]...
 * prints "frames N rate R channels C seconds S", "peak L R" and, for each HZ, "tone HZ L R": the
 * amplitude of that sine on each side, measured over the middle of the file (the first and last
 * fifth are left out, where things start and stop). A second word FROM:TO (fractions of the file)
 * may replace the default window: measure FILE @0.6:0.9 440
 *   measure --lag A B
 * prints "lag N": by how many frames (within 20 either way) the left side of B is late on what A's left
 * side has of it, over the middle of the files. 0 when a channel's own file lines up with the mix. */
#include <math.h>
#include <sndfile.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the whole file as stereo frames (a mono file on both sides); NULL when it cannot be read */
static float *load(const char *path, size_t *frames, SF_INFO *si)
{
    memset(si, 0, sizeof *si);
    SNDFILE *sf = sf_open(path, SFM_READ, si);
    if (!sf) {
        fprintf(stderr, "measure: %s: %s\n", path, sf_strerror(NULL));
        return NULL;
    }
    if (si->channels < 1 || si->channels > 2) {
        sf_close(sf);
        return NULL;
    }
    size_t cap = 1 << 16, n = 0;
    float *data = malloc(cap * 2 * sizeof(float));
    float block[4096 * 2];
    sf_count_t got;
    while (data && (got = sf_readf_float(sf, block, 4096)) > 0) {
        if (n + (size_t)got > cap) {
            while (n + (size_t)got > cap) cap *= 2;
            float *bigger = realloc(data, cap * 2 * sizeof(float));
            if (!bigger) {
                free(data);
                data = NULL;
                break;
            }
            data = bigger;
        }
        for (sf_count_t f = 0; f < got; f++) {
            data[2 * n] = block[f * si->channels];
            data[2 * n + 1] = block[f * si->channels + (si->channels > 1 ? 1 : 0)];
            n++;
        }
    }
    sf_close(sf);
    *frames = n;
    return data;
}

static int lag(const char *path_a, const char *path_b)
{
    SF_INFO ia, ib;
    size_t na = 0, nb = 0;
    float *a = load(path_a, &na, &ia), *b = load(path_b, &nb, &ib);
    int best = 0, rc = 1;
    if (a && b && na > 4000 && nb > 4000) {
        size_t n = na < nb ? na : nb, from = n / 5, to = n - n / 5;
        double top = -1e300;
        for (int k = -20; k <= 20; k++) {
            double sum = 0.0;
            for (size_t i = from; i < to; i++) sum += (double)a[2 * i] * (double)b[2 * (size_t)((long)i + k)];
            if (sum > top) {
                top = sum;
                best = k;
            }
        }
        printf("lag %d\n", best);
        rc = 0;
    }
    free(a);
    free(b);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    if (strcmp(argv[1], "--lag") == 0) return argc == 4 ? lag(argv[2], argv[3]) : 2;
    SF_INFO si;
    size_t n = 0;
    float *data = load(argv[1], &n, &si);
    if (!data) return 1;
    printf("frames %zu rate %d channels %d seconds %.3f\n", n, si.samplerate, si.channels, (double)n / si.samplerate);
    double from = 0.2, to = 0.8;
    int first = 2;
    if (argc > 2 && argv[2][0] == '@') {
        if (sscanf(argv[2] + 1, "%lf:%lf", &from, &to) != 2) return 2;
        first = 3;
    }
    size_t a = (size_t)((double)n * from), b = (size_t)((double)n * to);
    double pl = 0.0, pr = 0.0;
    for (size_t i = 0; i < n; i++) {
        if (fabs((double)data[2 * i]) > pl) pl = fabs((double)data[2 * i]);
        if (fabs((double)data[2 * i + 1]) > pr) pr = fabs((double)data[2 * i + 1]);
    }
    printf("peak %.4f %.4f\n", pl, pr);
    for (int k = first; k < argc; k++) {
        double hz = atof(argv[k]), w = 2.0 * M_PI * hz / si.samplerate;
        double re[2] = {0, 0}, im[2] = {0, 0};
        for (size_t i = a; i < b; i++) {
            double c = cos(w * (double)i), s = sin(w * (double)i);
            re[0] += (double)data[2 * i] * c;
            im[0] += (double)data[2 * i] * s;
            re[1] += (double)data[2 * i + 1] * c;
            im[1] += (double)data[2 * i + 1] * s;
        }
        double len = b > a ? (double)(b - a) : 1.0;
        printf("tone %g %.4f %.4f\n", hz, 2.0 * hypot(re[0], im[0]) / len, 2.0 * hypot(re[1], im[1]) / len);
    }
    free(data);
    return 0;
}
