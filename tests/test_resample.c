#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "resample.h"

/* n_in frames of a sine through a new resampler, in blocks of `block`; the output in a fresh buffer */
static float *run_sine(int in_rate, int out_rate, double hz, double amp, size_t n_in, size_t block, size_t *n_out)
{
    *n_out = 0;
    tb_resampler *r = tb_resampler_new(in_rate, out_rate);
    CHECK(r != NULL);
    if (!r) return NULL;
    float *in = malloc(n_in * sizeof *in);
    float *out = malloc((tb_resampler_max_out(r, n_in) + 1) * sizeof *out);
    CHECK(in != NULL && out != NULL);
    if (!in || !out) {
        free(in);
        free(out);
        tb_resampler_free(r);
        return NULL;
    }
    for (size_t i = 0; i < n_in; i++) in[i] = (float)(amp * sin(2.0 * M_PI * hz * (double)i / in_rate));
    for (size_t at = 0; at < n_in; at += block) {
        size_t take = n_in - at < block ? n_in - at : block;
        size_t room = tb_resampler_max_out(r, take);
        size_t got = tb_resampler_run(r, in + at, take, out + *n_out);
        CHECK(got <= room);
        *n_out += got;
    }
    free(in);
    tb_resampler_free(r);
    return out;
}

static double rms(const float *x, size_t from, size_t to)
{
    double s = 0.0;
    for (size_t i = from; i < to; i++) s += (double)x[i] * (double)x[i];
    return to > from ? sqrt(s / (double)(to - from)) : 0.0;
}

static void test_sine_kept(void)
{
    size_t n = 0;
    float *out = run_sine(48000, 16000, 1000.0, 0.5, 96000, 256, &n);
    if (!out) return;
    CHECK(n > 31000);
    size_t from = 1600; /* past the first 0.1 s */
    int crossings = 0;
    for (size_t i = from + 1; i < n; i++)
        if ((out[i - 1] < 0.0f) != (out[i] < 0.0f)) crossings++;
    double seconds = (double)(n - from - 1) / 16000.0;
    double hz = crossings / 2.0 / seconds;
    CHECK(fabs(hz - 1000.0) <= 1.0);
    double level = rms(out, from, n);
    CHECK(fabs(20.0 * log10(level / (0.5 / sqrt(2.0)))) <= 0.1);
    free(out);
}

static void test_no_alias(void)
{
    const double tones[] = {9000.0, 12000.0, 20000.0};
    for (size_t t = 0; t < sizeof tones / sizeof tones[0]; t++) {
        size_t n = 0;
        float *out = run_sine(48000, 16000, tones[t], 0.5, 48000, 256, &n);
        if (!out) return;
        CHECK(rms(out, 1600, n) < 0.5 * pow(10.0, -60.0 / 20.0));
        free(out);
    }
}

static void test_blocks_do_not_matter(void)
{
    size_t a = 0, b = 0;
    float *whole = run_sine(48000, 16000, 700.0, 0.4, 30001, 30001, &a);
    float *bits = run_sine(48000, 16000, 700.0, 0.4, 30001, 7, &b);
    CHECK(whole && bits && a == b && a > 0 && memcmp(whole, bits, a * sizeof(float)) == 0);
    free(whole);
    free(bits);
    /* a ratio with many phases too */
    whole = run_sine(44100, 16000, 700.0, 0.4, 30001, 30001, &a);
    bits = run_sine(44100, 16000, 700.0, 0.4, 30001, 7, &b);
    CHECK(whole && bits && a == b && a > 0 && memcmp(whole, bits, a * sizeof(float)) == 0);
    free(whole);
    free(bits);
}

static void test_44100(void)
{
    size_t n = 0;
    float *out = run_sine(44100, 16000, 1000.0, 0.5, 44100 * 3, 512, &n);
    if (!out) return;
    CHECK(n >= 48000 - 2 && n <= 48000 + 2);
    CHECK(fabs(20.0 * log10(rms(out, 1600, n) / (0.5 / sqrt(2.0)))) <= 0.1);
    free(out);
    /* up as well as down */
    out = run_sine(8000, 16000, 1000.0, 0.5, 8000, 100, &n);
    if (!out) return;
    CHECK(n >= 16000 - 2 && n <= 16000 + 2);
    CHECK(fabs(20.0 * log10(rms(out, 1600, n) / (0.5 / sqrt(2.0)))) <= 0.1);
    free(out);
}

static void test_bad_rates(void)
{
    CHECK(tb_resampler_new(0, 16000) == NULL);
    CHECK(tb_resampler_new(48000, 1000000) == NULL);
    CHECK(tb_resampler_new(7999, 16000) == NULL);
    tb_resampler_free(NULL);
    /* the farthest pair of rates is still made */
    tb_resampler *r = tb_resampler_new(384000, 8000);
    CHECK(r != NULL);
    tb_resampler_free(r);
}

int main(void)
{
    test_sine_kept();
    test_no_alias();
    test_blocks_do_not_matter();
    test_44100();
    test_bad_rates();
    return check_result("test_resample");
}
