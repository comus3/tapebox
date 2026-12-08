#include "fbank.h"

#include <float.h>
#include <math.h>
#include <pthread.h>
#include <string.h>

#define HALF (TB_FBANK_FFT / 2)
#define PREEMPHASIS 0.97f
#define LOW_HZ 20.0
#define HIGH_HZ (TB_FBANK_RATE / 2.0)
#define PI 3.14159265358979323846

static struct {
    float window[TB_FBANK_FRAME];
    float cosine[HALF], sine[HALF];       /* e^(-2 pi i k / N) */
    unsigned short swap[TB_FBANK_FFT];    /* bit-reversed index */
    float weight[TB_FBANK_BINS][HALF];
    int first[TB_FBANK_BINS], last[TB_FBANK_BINS]; /* the FFT bins a band covers (last < first: none) */
} t;
static pthread_once_t once = PTHREAD_ONCE_INIT;

static double mel(double hz)
{
    return 1127.0 * log(1.0 + hz / 700.0);
}

static void tables(void)
{
    for (int i = 0; i < TB_FBANK_FRAME; i++) t.window[i] = (float)(0.54 - 0.46 * cos(2.0 * PI * i / (TB_FBANK_FRAME - 1)));
    for (int k = 0; k < HALF; k++) {
        t.cosine[k] = (float)cos(2.0 * PI * k / TB_FBANK_FFT);
        t.sine[k] = (float)-sin(2.0 * PI * k / TB_FBANK_FFT);
    }
    int bits = 0;
    while ((1 << bits) < TB_FBANK_FFT) bits++;
    for (int i = 0; i < TB_FBANK_FFT; i++) {
        int r = 0;
        for (int b = 0; b < bits; b++)
            if (i & (1 << b)) r |= 1 << (bits - 1 - b);
        t.swap[i] = (unsigned short)r;
    }
    /* triangles of equal width on the mel scale, as Kaldi lays them out */
    double low = mel(LOW_HZ), step = (mel(HIGH_HZ) - low) / (TB_FBANK_BINS + 1);
    for (int b = 0; b < TB_FBANK_BINS; b++) {
        double left = low + b * step, center = left + step, right = center + step;
        t.first[b] = HALF;
        t.last[b] = -1;
        for (int i = 0; i < HALF; i++) {
            double m = mel((double)TB_FBANK_RATE / TB_FBANK_FFT * i);
            if (m <= left || m >= right) continue;
            t.weight[b][i] = (float)(m <= center ? (m - left) / (center - left) : (right - m) / (right - center));
            if (i < t.first[b]) t.first[b] = i;
            t.last[b] = i;
        }
    }
}

/* in place, radix 2, TB_FBANK_FFT points */
static void fft(float *re, float *im)
{
    for (int i = 0; i < TB_FBANK_FFT; i++) {
        int j = t.swap[i];
        if (j > i) {
            float x = re[i];
            re[i] = re[j];
            re[j] = x;
            x = im[i];
            im[i] = im[j];
            im[j] = x;
        }
    }
    for (int size = 2; size <= TB_FBANK_FFT; size *= 2) {
        int half = size / 2, stride = TB_FBANK_FFT / size;
        for (int start = 0; start < TB_FBANK_FFT; start += size) {
            for (int k = 0; k < half; k++) {
                float c = t.cosine[k * stride], s = t.sine[k * stride];
                int a = start + k, b = a + half;
                float xr = re[b] * c - im[b] * s, xi = re[b] * s + im[b] * c;
                re[b] = re[a] - xr;
                im[b] = im[a] - xi;
                re[a] += xr;
                im[a] += xi;
            }
        }
    }
}

size_t tb_fbank_frames(size_t n)
{
    return n < TB_FBANK_FRAME ? 0 : 1 + (n - TB_FBANK_FRAME) / TB_FBANK_SHIFT;
}

size_t tb_fbank(const float *samples, size_t n, float *out)
{
    pthread_once(&once, tables);
    size_t frames = tb_fbank_frames(n);
    for (size_t f = 0; f < frames; f++) {
        float re[TB_FBANK_FFT], im[TB_FBANK_FFT];
        const float *in = samples + f * TB_FBANK_SHIFT;
        float mean = 0.0f;
        for (int i = 0; i < TB_FBANK_FRAME; i++) {
            re[i] = in[i] * 32768.0f;
            mean += re[i];
        }
        mean /= TB_FBANK_FRAME;
        for (int i = 0; i < TB_FBANK_FRAME; i++) re[i] -= mean;
        for (int i = TB_FBANK_FRAME - 1; i > 0; i--) re[i] -= PREEMPHASIS * re[i - 1];
        re[0] -= PREEMPHASIS * re[0];
        for (int i = 0; i < TB_FBANK_FRAME; i++) re[i] *= t.window[i];
        memset(re + TB_FBANK_FRAME, 0, sizeof(float) * (TB_FBANK_FFT - TB_FBANK_FRAME));
        memset(im, 0, sizeof im);
        fft(re, im);
        float power[HALF];
        for (int i = 0; i < HALF; i++) power[i] = re[i] * re[i] + im[i] * im[i];
        float *row = out + f * TB_FBANK_BINS;
        for (int b = 0; b < TB_FBANK_BINS; b++) {
            float sum = 0.0f;
            for (int i = t.first[b]; i <= t.last[b]; i++) sum += t.weight[b][i] * power[i];
            row[b] = logf(sum > FLT_EPSILON ? sum : FLT_EPSILON);
        }
    }
    return frames;
}

void tb_fbank_center(float *rows, size_t frames)
{
    if (frames == 0) return;
    for (size_t b = 0; b < TB_FBANK_BINS; b++) {
        double sum = 0.0;
        for (size_t f = 0; f < frames; f++) sum += (double)rows[f * TB_FBANK_BINS + b];
        float mean = (float)(sum / (double)frames);
        for (size_t f = 0; f < frames; f++) rows[f * TB_FBANK_BINS + b] -= mean;
    }
}
