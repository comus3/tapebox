#include <math.h>
#include <stdbool.h>
#include <stdlib.h>

#include "check.h"
#include "fbank.h"

static double mel(double hz)
{
    return 1127.0 * log(1.0 + hz / 700.0);
}

/* the band a frequency falls in, worked out from the layout the header describes (20 Hz to 8 kHz, 80 bands) */
static size_t band_of(double hz)
{
    double low = mel(20.0), step = (mel(8000.0) - low) / (TB_FBANK_BINS + 1);
    return (size_t)floor((mel(hz) - low) / step - 0.5);
}

static void sine(float *out, size_t n, double hz, double level)
{
    for (size_t i = 0; i < n; i++) out[i] = (float)(level * sin(2.0 * 3.14159265358979 * hz * (double)i / TB_FBANK_RATE));
}

int main(void)
{
    static float x[TB_FBANK_RATE], rows[100 * TB_FBANK_BINS], louder[100 * TB_FBANK_BINS];
    CHECK(tb_fbank_frames(0) == 0 && tb_fbank_frames(399) == 0 && tb_fbank_frames(400) == 1);
    CHECK(tb_fbank_frames(559) == 1 && tb_fbank_frames(560) == 2 && tb_fbank_frames(16000) == 98);

    /* a tone lights up the band it is in, whichever tone it is */
    static const double tones[] = {200.0, 1000.0, 3000.0, 6000.0};
    for (size_t t = 0; t < sizeof tones / sizeof tones[0]; t++) {
        sine(x, TB_FBANK_RATE, tones[t], 0.3);
        CHECK(tb_fbank(x, TB_FBANK_RATE, rows) == 98);
        size_t best = 0;
        for (size_t b = 1; b < TB_FBANK_BINS; b++)
            if (rows[50 * TB_FBANK_BINS + b] > rows[50 * TB_FBANK_BINS + best]) best = b;
        CHECK(labs((long)best - (long)band_of(tones[t])) <= 1);
        /* and far from it there is next to nothing: over 40 dB less (9.2 in natural log) */
        size_t far = best > 40 ? 5 : 70;
        CHECK(rows[50 * TB_FBANK_BINS + best] - rows[50 * TB_FBANK_BINS + far] > 9.2f);
    }

    /* twice as loud: every band up by log(4), the picture the same */
    sine(x, 8000, 1000.0, 0.2);
    tb_fbank(x, 8000, rows);
    sine(x, 8000, 1000.0, 0.4);
    tb_fbank(x, 8000, louder);
    CHECK(fabsf(louder[10 * TB_FBANK_BINS + band_of(1000.0)] - rows[10 * TB_FBANK_BINS + band_of(1000.0)] - logf(4.0f)) < 0.01f);

    /* the mean of each band is taken out: how loud the piece is no longer counts */
    size_t frames = tb_fbank_frames(8000);
    tb_fbank_center(rows, frames);
    tb_fbank_center(louder, frames);
    float worst = 0.0f, sum = 0.0f;
    for (size_t f = 0; f < frames; f++) {
        float d = fabsf(louder[f * TB_FBANK_BINS + band_of(1000.0)] - rows[f * TB_FBANK_BINS + band_of(1000.0)]);
        if (d > worst) worst = d;
        sum += rows[f * TB_FBANK_BINS + 3];
    }
    CHECK(worst < 0.01f && fabsf(sum) < 0.01f);

    /* silence: a floor, not minus infinity */
    for (size_t i = 0; i < 8000; i++) x[i] = 0.0f;
    CHECK(tb_fbank(x, 8000, rows) == frames);
    bool finite = true;
    for (size_t i = 0; i < frames * TB_FBANK_BINS; i++)
        if (!isfinite(rows[i]) || rows[i] > -10.0f) finite = false;
    CHECK(finite);
    tb_fbank_center(rows, 0);
    CHECK(tb_fbank(x, 100, rows) == 0);
    return check_result("test_fbank");
}
