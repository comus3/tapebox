/* splice: builds the transcriber's test recordings out of pieces of speech.
 *   splice OUT.wav AT:FILE[:GAIN]...   each FILE (any rate, any channels) starts AT seconds into OUT,
 *                                      pieces that overlap are added; OUT is 48 kHz stereo, 16 bit,
 *                                      or, named *.raw, 16 kHz mono s16le with no header (what the
 *                                      engine's live tap writes for the transcriber that follows it)
 * No converter here: the pieces must be at 48 kHz (the clips in tests/data are). */
#include <samplerate.h>
#include <sndfile.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE 48000
#define TAP_RATE 16000

/* the mix as the live tap has it: 16 kHz, mono, little-endian 16 bit */
static int write_raw(const char *path, const float *mix, size_t frames)
{
    size_t outn = frames / (RATE / TAP_RATE) + 16;
    float *out = malloc(sizeof(float) * outn);
    if (!out) return 1;
    SRC_DATA d = {.data_in = mix, .data_out = out, .input_frames = (long)frames, .output_frames = (long)outn,
                  .src_ratio = (double)TAP_RATE / RATE, .end_of_input = 1};
    int e = frames ? src_simple(&d, SRC_SINC_BEST_QUALITY, 1) : 0;
    FILE *f = e ? NULL : fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "splice: %s: %s\n", path, e ? src_strerror(e) : "cannot write");
        free(out);
        return 1;
    }
    for (long k = 0; k < d.output_frames_gen; k++) {
        float x = out[k] > 1.0f ? 1.0f : out[k] < -1.0f ? -1.0f : out[k];
        long v = lrintf(x * 32767.0f);
        unsigned char le[2] = {(unsigned char)(v & 0xff), (unsigned char)((v >> 8) & 0xff)};
        fwrite(le, 1, 2, f);
    }
    free(out);
    return fclose(f) == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: splice OUT.wav AT:FILE[:GAIN]...\n");
        return 2;
    }
    float *mix = NULL;
    size_t frames = 0;
    for (int i = 2; i < argc; i++) {
        char item[1024];
        snprintf(item, sizeof item, "%s", argv[i]);
        char *path = strchr(item, ':');
        if (!path) {
            fprintf(stderr, "splice: %s: not AT:FILE\n", argv[i]);
            return 2;
        }
        *path++ = '\0';
        char *gain_text = strrchr(path, ':');
        float gain = 1.0f;
        if (gain_text) {
            *gain_text++ = '\0';
            gain = (float)atof(gain_text);
        }
        SF_INFO info = {0};
        SNDFILE *sf = sf_open(path, SFM_READ, &info);
        if (!sf || info.samplerate != RATE || info.channels < 1 || info.channels > 2 || info.frames <= 0) {
            fprintf(stderr, "splice: %s: not a 48 kHz sound\n", path);
            return 1;
        }
        size_t at = (size_t)(atof(item) * RATE), n = (size_t)info.frames, channels = (size_t)info.channels;
        float *piece = malloc(sizeof(float) * n * channels);
        if (!piece) return 1;
        n = (size_t)sf_readf_float(sf, piece, (sf_count_t)n);
        sf_close(sf);
        if (at + n > frames) {
            float *grown = realloc(mix, sizeof(float) * (at + n));
            if (!grown) return 1;
            memset(grown + frames, 0, sizeof(float) * (at + n - frames));
            mix = grown;
            frames = at + n;
        }
        for (size_t k = 0; k < n; k++) {
            float x = channels == 2 ? (piece[2 * k] + piece[2 * k + 1]) * 0.5f : piece[k];
            mix[at + k] += gain * x;
        }
        free(piece);
    }
    size_t len = strlen(argv[1]);
    if (len > 4 && strcmp(argv[1] + len - 4, ".raw") == 0) {
        int rc = write_raw(argv[1], mix, frames);
        free(mix);
        return rc;
    }
    SF_INFO out = {.samplerate = RATE, .channels = 2, .format = SF_FORMAT_WAV | SF_FORMAT_PCM_16};
    SNDFILE *sf = sf_open(argv[1], SFM_WRITE, &out);
    if (!sf) {
        fprintf(stderr, "splice: %s: %s\n", argv[1], sf_strerror(NULL));
        return 1;
    }
    for (size_t k = 0; k < frames; k++) {
        float x = mix[k] > 1.0f ? 1.0f : mix[k] < -1.0f ? -1.0f : mix[k];
        float both[2] = {x, x};
        sf_writef_float(sf, both, 1);
    }
    sf_close(sf);
    free(mix);
    return 0;
}
