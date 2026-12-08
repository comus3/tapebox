#include "resample.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#define RATE_MIN 8000
#define RATE_MAX 384000
#define BETA 8.0
/* the coefficients of one odd ratio (47999 -> 16000 has 16000 phases): past this it is not worth the memory */
#define MOST_TAPS 8192 /* 384 kHz down to 8 kHz, the longest pair, needs 4815 */
#define MOST_COEFS (UINT64_C(16) << 20)

struct tb_resampler {
    int L, M;          /* up by L, down by M */
    int T;             /* taps per phase */
    float *coef;       /* L phases of T taps, each reversed so that it runs over the history oldest first */
    float *hist;       /* the last T input frames, twice over (2T): one window is always contiguous */
    int w;             /* where the next frame goes in hist */
    int64_t d;         /* where the next output falls past the newest input, in steps of 1/L input frame */
};

static int gcd(int a, int b)
{
    while (b) {
        int t = a % b;
        a = b;
        b = t;
    }
    return a;
}

/* the modified Bessel function of the first kind, order 0 (the Kaiser window's), by its series */
static double bessel_i0(double x)
{
    double sum = 1.0, term = 1.0, q = x * x / 4.0;
    for (int k = 1; k < 200; k++) {
        term *= q / ((double)k * (double)k);
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}

tb_resampler *tb_resampler_new(int in_rate, int out_rate)
{
    if (in_rate < RATE_MIN || in_rate > RATE_MAX || out_rate < RATE_MIN || out_rate > RATE_MAX) return NULL;
    int g = gcd(in_rate, out_rate);
    int L = out_rate / g, M = in_rate / g;
    double low = in_rate < out_rate ? in_rate : out_rate;
    /* Kaiser's length for about 80 dB (A - 8 = 72) over a transition 0.05 of the lower rate either side of
     * the cut, counted at the input rate: 301 taps per phase for 48 kHz -> 16 kHz */
    double width = 2.0 * M_PI * 0.05 * low / in_rate;
    double taps = ceil(72.0 / (2.285 * width));
    /* counted up rather than converted, so that the sizes below are whole numbers from the start (the
     * analyzer will not have an allocation sized by floating-point arithmetic) */
    if (!(taps <= MOST_TAPS)) return NULL;
    int T = 2;
    while (T < taps) T++;
    if ((uint64_t)T * (uint64_t)L > MOST_COEFS) return NULL;

    tb_resampler *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    size_t n = (size_t)T * (size_t)L;
    r->coef = malloc(n * sizeof *r->coef);
    r->hist = calloc((size_t)T * 2, sizeof *r->hist);
    double *h = malloc(n * sizeof *h);
    if (!r->coef || !r->hist || !h) {
        free(h);
        tb_resampler_free(r);
        return NULL;
    }
    r->L = L;
    r->M = M;
    r->T = T;
    r->d = L; /* the first output falls on the first input */

    /* the prototype, at the rate in * L */
    double fc = 0.45 * low / ((double)in_rate * L); /* cycles per sample */
    double mid = (double)(n - 1) / 2.0, i0b = bessel_i0(BETA);
    for (size_t i = 0; i < n; i++) {
        double x = (double)i - mid;
        double s = x == 0.0 ? 2.0 * fc : sin(2.0 * M_PI * fc * x) / (M_PI * x);
        double u = n > 1 ? 2.0 * (double)i / (double)(n - 1) - 1.0 : 0.0;
        double win = bessel_i0(BETA * sqrt(fmax(0.0, 1.0 - u * u))) / i0b;
        h[i] = s * win;
    }
    /* each phase on its own passes a constant through unchanged: no ripple at the rate of the phases */
    for (int p = 0; p < L; p++) {
        double sum = 0.0;
        for (int t = 0; t < T; t++) sum += h[(size_t)p + (size_t)t * (size_t)L];
        if (sum == 0.0) sum = 1.0;
        for (int t = 0; t < T; t++)
            r->coef[(size_t)p * (size_t)T + (size_t)(T - 1 - t)] = (float)(h[(size_t)p + (size_t)t * (size_t)L] / sum);
    }
    free(h);
    return r;
}

void tb_resampler_free(tb_resampler *r)
{
    if (!r) return;
    free(r->coef);
    free(r->hist);
    free(r);
}

size_t tb_resampler_max_out(const tb_resampler *r, size_t n_in)
{
    return (size_t)((uint64_t)n_in * (uint64_t)r->L / (uint64_t)r->M) + 2;
}

size_t tb_resampler_run(tb_resampler *r, const float *in, size_t n_in, float *out)
{
    size_t made = 0;
    const int T = r->T;
    for (size_t i = 0; i < n_in; i++) {
        r->hist[r->w] = in[i];
        r->hist[r->w + T] = in[i];
        const float *x = r->hist + r->w + 1; /* the window, oldest first, the newest last */
        r->d -= r->L;
        while (r->d < r->L) {
            const float *c = r->coef + (size_t)r->d * (size_t)T;
            float acc = 0.0f;
            for (int t = 0; t < T; t++) acc += c[t] * x[t];
            out[made++] = acc;
            r->d += r->M;
        }
        r->w = r->w + 1 == T ? 0 : r->w + 1;
    }
    return made;
}
