#include "audio.h"

#include <samplerate.h>
#include <sndfile.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHUNK 4096
#define MAX_CHANNELS 16

struct tb_audio {
    SNDFILE *sf;
    SF_INFO info;
    SRC_STATE *converter; /* NULL: the file already is at 16 kHz */
    double ratio;
    float *raw;           /* CHUNK frames as the file has them */
    float mono[CHUNK];
    size_t have, used;    /* of mono: read from the file, taken by the converter */
    bool ended;           /* the file gave its last frame */
    bool drained;         /* and the converter its last sample */
};

void tb_audio_close(tb_audio *a)
{
    if (!a) return;
    if (a->converter) src_delete(a->converter);
    if (a->sf) sf_close(a->sf);
    free(a->raw);
    free(a);
}

tb_audio *tb_audio_open(const char *path, char *err, size_t errlen)
{
    tb_audio *a = calloc(1, sizeof *a);
    if (!a) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    a->sf = sf_open(path, SFM_READ, &a->info);
    if (!a->sf) {
        snprintf(err, errlen, "%s: %s", path, sf_strerror(NULL));
        tb_audio_close(a);
        return NULL;
    }
    if (a->info.channels < 1 || a->info.channels > MAX_CHANNELS || a->info.samplerate < 1000) {
        snprintf(err, errlen, "%s: not a sound this program reads (%d channels at %d Hz)", path, a->info.channels,
                 a->info.samplerate);
        tb_audio_close(a);
        return NULL;
    }
    a->raw = malloc(sizeof(float) * CHUNK * (size_t)a->info.channels);
    if (!a->raw) {
        snprintf(err, errlen, "out of memory");
        tb_audio_close(a);
        return NULL;
    }
    if (a->info.samplerate != TB_AUDIO_RATE) {
        int failed = 0;
        a->ratio = (double)TB_AUDIO_RATE / a->info.samplerate;
        /* speech for a recogniser: the medium converter is far better than the models can hear */
        a->converter = src_new(SRC_SINC_MEDIUM_QUALITY, 1, &failed);
        if (!a->converter) {
            snprintf(err, errlen, "%s: %s", path, src_strerror(failed));
            tb_audio_close(a);
            return NULL;
        }
    }
    return a;
}

double tb_audio_seconds(const tb_audio *a)
{
    return a->info.frames > 0 ? (double)a->info.frames / a->info.samplerate : 0.0;
}

/* the next frames of the file, as one channel */
static bool refill(tb_audio *a, char *err, size_t errlen)
{
    sf_count_t n = sf_readf_float(a->sf, a->raw, CHUNK);
    a->used = 0;
    a->have = 0;
    if (n <= 0) {
        if (sf_error(a->sf) != SF_ERR_NO_ERROR) {
            snprintf(err, errlen, "reading the sound failed: %s", sf_strerror(a->sf));
            return false;
        }
        a->ended = true;
        return true;
    }
    size_t channels = (size_t)a->info.channels;
    float scale = 1.0f / (float)a->info.channels;
    for (size_t i = 0; i < (size_t)n; i++) {
        float sum = 0.0f;
        for (size_t c = 0; c < channels; c++) sum += a->raw[i * channels + c];
        a->mono[i] = sum * scale;
    }
    a->have = (size_t)n;
    return true;
}

bool tb_audio_read(tb_audio *a, float *out, size_t max, size_t *got, char *err, size_t errlen)
{
    size_t done = 0;
    while (done < max && !a->drained) {
        if (a->used == a->have && !a->ended && !refill(a, err, errlen)) return false;
        if (!a->converter) {
            size_t n = a->have - a->used;
            if (n > max - done) n = max - done;
            memcpy(out + done, a->mono + a->used, n * sizeof(float));
            a->used += n;
            done += n;
            if (a->ended && a->used == a->have) a->drained = true;
            continue;
        }
        SRC_DATA d = {0};
        d.data_in = a->mono + a->used;
        d.input_frames = (long)(a->have - a->used);
        d.data_out = out + done;
        d.output_frames = (long)(max - done > 1 << 20 ? 1 << 20 : max - done);
        d.end_of_input = a->ended;
        d.src_ratio = a->ratio;
        int failed = src_process(a->converter, &d);
        if (failed) {
            snprintf(err, errlen, "changing the sample rate failed: %s", src_strerror(failed));
            return false;
        }
        a->used += (size_t)d.input_frames_used;
        done += (size_t)d.output_frames_gen;
        if (a->ended && a->used == a->have && d.output_frames_gen == 0) a->drained = true;
    }
    *got = done;
    return true;
}

size_t tb_audio_quietest(const float *samples, size_t n, size_t from, size_t span)
{
    if (span == 0 || from >= n || n - from < span) return n;
    double energy = 0.0;
    for (size_t i = from; i < from + span; i++) energy += (double)samples[i] * (double)samples[i];
    double best = energy;
    size_t at = from;
    for (size_t i = from + span; i < n; i++) {
        energy += (double)samples[i] * (double)samples[i] - (double)samples[i - span] * (double)samples[i - span];
        if (energy < best) {
            best = energy;
            at = i - span + 1;
        }
    }
    return at + span / 2;
}
