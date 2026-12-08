#include <math.h>
#include <sndfile.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "audio.h"
#include "check.h"

static char dir[] = "/tmp/tapebox-test-audio-XXXXXX";

/* a tone of `hz` on the left, the same on the right when stereo */
static bool tone(const char *path, int rate, int channels, double hz, double seconds)
{
    SF_INFO info = {.samplerate = rate, .channels = channels, .format = SF_FORMAT_WAV | SF_FORMAT_PCM_16};
    SNDFILE *sf = sf_open(path, SFM_WRITE, &info);
    if (!sf) return false;
    long frames = (long)(seconds * rate);
    for (long i = 0; i < frames; i++) {
        float x[2];
        x[0] = x[1] = (float)(0.5 * sin(2.0 * 3.14159265358979 * hz * (double)i / rate));
        sf_writef_float(sf, x, 1);
    }
    sf_close(sf);
    return true;
}

static void test_read(void)
{
    char path[128], err[256] = "";
    static float out[40000];
    size_t got = 0;
    /* 48 kHz stereo comes out as 16 kHz mono: the same length, the same tone */
    snprintf(path, sizeof path, "%s/tone48.wav", dir);
    CHECK(tone(path, 48000, 2, 440.0, 2.0));
    tb_audio *a = tb_audio_open(path, err, sizeof err);
    CHECK(a != NULL);
    if (a) {
        CHECK(fabs(tb_audio_seconds(a) - 2.0) < 0.001);
        /* in small bites, as a long file is read */
        size_t total = 0, bite = 0;
        bool ok = true;
        do {
            ok = tb_audio_read(a, out + total, 5000, &bite, err, sizeof err);
            total += bite;
        } while (ok && bite == 5000 && total + 5000 <= sizeof out / sizeof out[0]);
        CHECK(ok && labs((long)total - 32000) < 64);
        int crossings = 0;
        float peak = 0.0f;
        for (size_t i = 1; i < total; i++) {
            if (out[i - 1] < 0.0f && out[i] >= 0.0f) crossings++;
            if (i > 1000 && i + 1000 < total && fabsf(out[i]) > peak) peak = fabsf(out[i]);
        }
        CHECK(abs(crossings - 880) <= 2);
        CHECK(peak > 0.48f && peak < 0.52f);
        CHECK(tb_audio_read(a, out, 100, &got, err, sizeof err) && got == 0); /* over: nothing more, no error */
        tb_audio_close(a);
    }
    unlink(path);

    /* already 16 kHz: sample for sample */
    snprintf(path, sizeof path, "%s/tone16.wav", dir);
    CHECK(tone(path, 16000, 1, 1000.0, 0.5));
    a = tb_audio_open(path, err, sizeof err);
    CHECK(a != NULL);
    if (a) {
        CHECK(tb_audio_read(a, out, 40000, &got, err, sizeof err) && got == 8000);
        CHECK(fabsf(out[4] - 0.5f) < 0.001f); /* a quarter of the 16-sample period: the top */
        tb_audio_close(a);
    }
    unlink(path);

    /* 44.1 kHz: a ratio that is not a whole number */
    snprintf(path, sizeof path, "%s/tone44.wav", dir);
    CHECK(tone(path, 44100, 1, 440.0, 1.0));
    a = tb_audio_open(path, err, sizeof err);
    CHECK(a != NULL);
    if (a) {
        CHECK(tb_audio_read(a, out, 40000, &got, err, sizeof err) && labs((long)got - 16000) < 64);
        tb_audio_close(a);
    }
    unlink(path);

    CHECK(tb_audio_open("/nonexistent-tapebox/x.wav", err, sizeof err) == NULL && err[0]);
    snprintf(path, sizeof path, "%s/not-sound.wav", dir);
    FILE *f = fopen(path, "w");
    if (f) {
        fputs("this is no sound at all", f);
        fclose(f);
    }
    CHECK(tb_audio_open(path, err, sizeof err) == NULL);
    unlink(path);
    tb_audio_close(NULL);
}

static void test_quietest(void)
{
    static float x[16000];
    for (size_t i = 0; i < 16000; i++) x[i] = (i >= 9000 && i < 9800) ? 0.001f : 0.3f * (float)sin((double)i * 0.3);
    size_t at = tb_audio_quietest(x, 16000, 0, 640);
    CHECK(at >= 9300 && at <= 9500);
    /* only looked for from `from` on */
    at = tb_audio_quietest(x, 16000, 12000, 640);
    CHECK(at >= 12000 && at < 16000);
    CHECK(tb_audio_quietest(x, 16000, 15800, 640) == 16000); /* no room for a stretch */
    CHECK(tb_audio_quietest(x, 16000, 16000, 640) == 16000);
    CHECK(tb_audio_quietest(x, 16000, 0, 0) == 16000);
}

int main(void)
{
    if (!mkdtemp(dir)) return 1;
    test_read();
    test_quietest();
    rmdir(dir);
    return check_result("test_audio");
}
