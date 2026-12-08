#include "files.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <sndfile.h>
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "conf.h"
#include "util.h"

#define BLOCK 4096

bool tb_sf_info(enum tb_format f, int rate, int channels, SF_INFO *info)
{
    memset(info, 0, sizeof *info);
    info->samplerate = rate;
    info->channels = channels;
    switch (f) {
    case TB_FMT_FLAC:
        info->format = SF_FORMAT_FLAC | SF_FORMAT_PCM_16;
        break;
    case TB_FMT_WAV:
        info->format = SF_FORMAT_RF64 | SF_FORMAT_PCM_16; /* written back as plain WAV when under 4 GB */
        break;
    case TB_FMT_OPUS:
        /* sf_format_check takes any rate, but the encoder only these: refused here, not at sf_open */
        if (rate != 8000 && rate != 12000 && rate != 16000 && rate != 24000 && rate != 48000) return false;
        info->format = SF_FORMAT_OGG | SF_FORMAT_OPUS;
        break;
    case TB_FMT_MP3: /* likewise: only the MPEG rates, 48 kHz at most */
        if (rate != 8000 && rate != 11025 && rate != 12000 && rate != 16000 && rate != 22050 && rate != 24000 &&
            rate != 32000 && rate != 44100 && rate != 48000)
            return false;
        info->format = SF_FORMAT_MPEG | SF_FORMAT_MPEG_LAYER_III;
        break;
    case TB_FMT_COUNT:
    default:
        return false;
    }
    return sf_format_check(info) != 0;
}

void tb_sf_tune(SNDFILE *sf, enum tb_format f)
{
    sf_command(sf, SFC_SET_CLIPPING, NULL, SF_TRUE);
    if (f == TB_FMT_WAV) sf_command(sf, SFC_RF64_AUTO_DOWNGRADE, NULL, SF_TRUE);
    if (f == TB_FMT_OPUS) {
        double level = 0.83; /* about 48 kbit/s a channel: clean speech and fair music */
        sf_command(sf, SFC_SET_COMPRESSION_LEVEL, &level, sizeof level);
    }
    if (f == TB_FMT_MP3) {
        int mode = SF_BITRATE_MODE_VARIABLE;
        double level = 0.25; /* a high VBR quality */
        sf_command(sf, SFC_SET_BITRATE_MODE, &mode, sizeof mode);
        sf_command(sf, SFC_SET_COMPRESSION_LEVEL, &level, sizeof level);
    }
}

static SNDFILE *open_read(const char *path, SF_INFO *si, tb_file_info *info, char *err, size_t errlen)
{
    memset(si, 0, sizeof *si);
    SNDFILE *sf = sf_open(path, SFM_READ, si);
    if (!sf) {
        snprintf(err, errlen, "cannot read %s: %s", path, sf_strerror(NULL));
        return NULL;
    }
    if (si->channels < 1 || si->channels > 16 || si->samplerate < 1) {
        snprintf(err, errlen, "cannot read %s: not a sound file this program handles", path);
        sf_close(sf);
        return NULL;
    }
    info->rate = si->samplerate;
    info->channels = si->channels;
    info->seconds = si->frames > 0 ? (double)si->frames / (double)si->samplerate : 0.0;
    return sf;
}

bool tb_file_info_read(const char *path, tb_file_info *info, char *err, size_t errlen)
{
    SF_INFO si;
    memset(info, 0, sizeof *info);
    SNDFILE *sf = open_read(path, &si, info, err, errlen);
    if (!sf) return false;
    sf_close(sf);
    return true;
}

bool tb_file_peaks(const char *path, int bins, float *out, tb_file_info *info, char *err, size_t errlen)
{
    SF_INFO si;
    memset(info, 0, sizeof *info);
    if (bins < 1) {
        snprintf(err, errlen, "a waveform needs at least one slice");
        return false;
    }
    SNDFILE *sf = open_read(path, &si, info, err, errlen);
    if (!sf) return false;
    for (int i = 0; i < bins; i++) out[i] = 0.0f;
    float *buf = calloc((size_t)BLOCK * (size_t)si.channels, sizeof(float));
    if (!buf) {
        sf_close(sf);
        snprintf(err, errlen, "out of memory");
        return false;
    }
    /* a file whose length is not in its header (cut short): count while reading */
    sf_count_t total = si.frames > 0 ? si.frames : 0, at = 0, got;
    if (total == 0) {
        while ((got = sf_readf_float(sf, buf, BLOCK)) > 0) total += got;
        sf_seek(sf, 0, SEEK_SET);
        info->seconds = (double)total / (double)si.samplerate;
    }
    while (total > 0 && (got = sf_readf_float(sf, buf, BLOCK)) > 0) {
        for (sf_count_t f = 0; f < got; f++, at++) {
            sf_count_t bin = at * bins / total;
            if (bin >= bins) bin = bins - 1;
            for (int c = 0; c < si.channels; c++) {
                float v = fabsf(buf[f * si.channels + c]);
                if (isfinite(v) && v > out[bin]) out[bin] = v;
            }
        }
    }
    free(buf);
    sf_close(sf);
    for (int i = 0; i < bins; i++)
        if (out[i] > 1.0f) out[i] = 1.0f;
    return true;
}

/* under its name, without ever replacing a file that took the name while the copy was being written */
static bool move_into_place(const char *tmp, const char *to)
{
    if (renameat2(AT_FDCWD, tmp, AT_FDCWD, to, RENAME_NOREPLACE) == 0) return true;
    if (errno != EINVAL && errno != ENOSYS) return false;
    /* a file system that only knows the plain rename: a look first is the best there is */
    struct stat st;
    if (lstat(to, &st) == 0) {
        errno = EEXIST;
        return false;
    }
    return rename(tmp, to) == 0;
}

/* The hidden copy being written, for the signal handler below (the only state shared with it). */
static char temp_path[TB_PATH];

static void drop_temp_and_die(int sig)
{
    if (temp_path[0]) unlink(temp_path); /* unlink is safe in a handler */
    signal(sig, SIG_DFL);
    raise(sig);
}

void tb_file_convert_catch_signals(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = drop_temp_and_die;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
}

bool tb_file_convert(const char *from, const char *to, char *err, size_t errlen)
{
    enum tb_format f;
    struct stat st;
    if (!tb_format_of_path(to, &f)) {
        snprintf(err, errlen, "the new name must end in .flac, .wav, .opus or .mp3");
        return false;
    }
    if (lstat(to, &st) == 0) {
        snprintf(err, errlen, "%s is already there", to);
        return false;
    }
    SF_INFO in_info, out_info;
    tb_file_info info;
    SNDFILE *in = open_read(from, &in_info, &info, err, errlen);
    if (!in) return false;
    if (!tb_sf_info(f, in_info.samplerate, in_info.channels, &out_info)) {
        snprintf(err, errlen, "cannot write %s at %d Hz with %d channels here", tb_format_name(f), in_info.samplerate,
                 in_info.channels);
        sf_close(in);
        return false;
    }
    char tmp[TB_PATH];
    const char *dot = strrchr(to, '.');
    /* written under a hidden name that keeps the extension, then renamed: a half-made copy is never taken for one */
    const char *slash = strrchr(to, '/');
    int dirlen = slash ? (int)(slash - to) + 1 : 0;
    if (snprintf(tmp, sizeof tmp, "%.*s.tapebox-%ld%s", dirlen, to, (long)getpid(), dot) >= (int)sizeof tmp) {
        snprintf(err, errlen, "that name is too long");
        sf_close(in);
        return false;
    }
    tb_copy(temp_path, sizeof temp_path, tmp);
    SNDFILE *out = sf_open(tmp, SFM_WRITE, &out_info);
    if (!out) {
        snprintf(err, errlen, "cannot make %s: %s", to, sf_strerror(NULL));
        temp_path[0] = '\0';
        sf_close(in);
        return false;
    }
    tb_sf_tune(out, f);
    float *buf = calloc((size_t)BLOCK * (size_t)in_info.channels, sizeof(float));
    bool ok = buf != NULL;
    sf_count_t got;
    while (ok && (got = sf_readf_float(in, buf, BLOCK)) > 0)
        if (sf_writef_float(out, buf, got) != got) ok = false;
    if (!ok) snprintf(err, errlen, "cannot write %s: %s", to, buf ? sf_strerror(out) : "out of memory");
    free(buf);
    sf_close(in);
    if (sf_close(out) != 0 && ok) {
        snprintf(err, errlen, "cannot finish %s", to);
        ok = false;
    }
    if (ok && !move_into_place(tmp, to)) {
        snprintf(err, errlen, "cannot name the copy %s: %s", to, strerror(errno));
        ok = false;
    }
    if (!ok) unlink(tmp);
    temp_path[0] = '\0';
    return ok;
}

/* a voice to listen to, as small as it stays clear: what a shared page carries (an hour of Opus is about
 * 13 MB). libsndfile only takes a level; these were measured: Opus 0.91 ~ 29 kbit/s, MP3 0.90 ~ 56 kbit/s CBR. */
static void tune_speech(SNDFILE *sf, enum tb_format f)
{
    if (f == TB_FMT_OPUS) {
        double level = 0.91;
        sf_command(sf, SFC_SET_COMPRESSION_LEVEL, &level, sizeof level);
    } else if (f == TB_FMT_MP3) {
        int mode = SF_BITRATE_MODE_CONSTANT;
        double level = 0.90;
        sf_command(sf, SFC_SET_BITRATE_MODE, &mode, sizeof mode);
        sf_command(sf, SFC_SET_COMPRESSION_LEVEL, &level, sizeof level);
    }
}

/* A small windowed-sinc resampler for one channel, for what a shared voice needs when the recording's rate is
 * one the encoder refuses (88.2 / 96 / 192 kHz, 7000 Hz ...): low-passed at the lower of the two Nyquists, 8
 * lobes a side, the kernel tabulated and looked up at the nearest of 128 phases (plenty for speech). It
 * streams: it keeps the input it may still need and hands out output as soon as the kernel fits. */
#define RS_LOBES 8
#define RS_PHASES 128
#define RS_OUT 4096

typedef struct {
    double step;  /* input samples per output sample */
    double scale; /* kernel width stretch: > 1 when going down in rate */
    int half;     /* kernel half width, in input samples */
    float *tab;   /* the kernel at 0 .. half, RS_PHASES per sample */
    float *in;    /* input kept: frame `base` onward */
    size_t cap, n;
    long base;    /* absolute index of in[0] */
    double pos;   /* the next output's place in the input */
} resampler;

static bool rs_init(resampler *r, int from, int to)
{
    memset(r, 0, sizeof *r);
    r->step = (double)from / to;
    r->scale = r->step > 1.0 ? r->step : 1.0;
    /* ceil(RS_LOBES * scale) in integers: the sizes below must not come from floating point (the analyzer) */
    if (from <= 0 || to <= 0) return false;
    r->half = from > to ? (int)(((long)RS_LOBES * from + to - 1) / to) : RS_LOBES;
    size_t entries = (size_t)r->half * RS_PHASES + 2;
    r->tab = calloc(entries, sizeof(float));
    r->cap = (size_t)BLOCK + 4 * (size_t)r->half + 16;
    r->in = calloc(r->cap, sizeof(float));
    if (!r->tab || !r->in) return false;
    for (size_t j = 0; j < entries; j++) {
        double u = (double)j / RS_PHASES, x = u / r->scale, w = u / r->half;
        double sinc = x < 1e-9 ? 1.0 : sin(M_PI * x) / (M_PI * x);
        double win = w >= 1.0 ? 0.0 : 0.42 + 0.5 * cos(M_PI * w) + 0.08 * cos(2.0 * M_PI * w); /* Blackman */
        r->tab[j] = (float)(sinc * win / r->scale);
    }
    return true;
}

static void rs_free(resampler *r)
{
    free(r->tab);
    free(r->in);
}

/* gives out every output sample whose kernel is inside the input so far (all of them when `flush`) */
static bool rs_run(resampler *r, SNDFILE *out, bool flush)
{
    float o[RS_OUT];
    while (true) {
        size_t k = 0;
        while (k < RS_OUT && (flush ? r->pos < (double)(r->base + (long)r->n) - 1.0 : r->pos + r->half < (double)(r->base + (long)r->n))) {
            long c = (long)floor(r->pos);
            double acc = 0.0;
            for (long i = c - r->half + 1; i <= c + r->half; i++) {
                long rel = i - r->base;
                if (rel < 0 || rel >= (long)r->n) continue;
                double u = fabs(r->pos - (double)i);
                size_t j = (size_t)(u * RS_PHASES + 0.5);
                acc += (double)r->in[rel] * (double)r->tab[j];
            }
            o[k++] = (float)acc;
            r->pos += r->step;
        }
        if (k == 0) break;
        if (sf_writef_float(out, o, (sf_count_t)k) != (sf_count_t)k) return false;
    }
    /* forget what no later output can reach */
    long drop = (long)floor(r->pos) - r->half - r->base;
    if (drop > 0) {
        if ((size_t)drop > r->n) drop = (long)r->n;
        memmove(r->in, r->in + drop, (r->n - (size_t)drop) * sizeof(float));
        r->n -= (size_t)drop;
        r->base += drop;
    }
    return true;
}

static bool rs_push(resampler *r, const float *x, size_t n, SNDFILE *out)
{
    while (n > 0) {
        size_t room = r->cap - r->n, take = n < room ? n : room;
        memcpy(r->in + r->n, x, take * sizeof(float));
        r->n += take;
        x += take;
        n -= take;
        if (!rs_run(r, out, false)) return false;
    }
    return true;
}

bool tb_file_encode_part(const char *from, const char *to, double start, double end, bool mono,
                         const volatile sig_atomic_t *stop, char *err, size_t errlen)
{
    enum tb_format f;
    if (!tb_format_of_path(to, &f)) {
        snprintf(err, errlen, "the new name must end in .flac, .wav, .opus or .mp3");
        return false;
    }
    if (stop && *stop) {
        snprintf(err, errlen, "stopped");
        return false;
    }
    SF_INFO in_info, out_info;
    tb_file_info info;
    SNDFILE *in = open_read(from, &in_info, &info, err, errlen);
    if (!in) return false;
    int ch = in_info.channels, och = mono ? 1 : ch;
    /* a rate the format refuses (Opus takes five, MP3 up to 48 kHz): a voice is brought to 48 kHz */
    bool direct = tb_sf_info(f, in_info.samplerate, och, &out_info);
    bool resample = !direct && och == 1 && (f == TB_FMT_OPUS || f == TB_FMT_MP3) && tb_sf_info(f, 48000, 1, &out_info);
    if (!direct && !resample) {
        snprintf(err, errlen, "cannot write %s at %d Hz with %d channels here", tb_format_name(f), in_info.samplerate, och);
        sf_close(in);
        return false;
    }
    resampler rs;
    memset(&rs, 0, sizeof rs);
    if (resample && !rs_init(&rs, in_info.samplerate, 48000)) {
        rs_free(&rs);
        snprintf(err, errlen, "out of memory");
        sf_close(in);
        return false;
    }
    float *buf = calloc((size_t)BLOCK * (size_t)ch, sizeof(float));
    if (!buf) {
        snprintf(err, errlen, "out of memory");
        rs_free(&rs);
        sf_close(in);
        return false;
    }
    bool ok = true;
    sf_count_t skip = start > 0.0 ? (sf_count_t)(start * in_info.samplerate + 0.5) : 0, got;
    /* a file that cannot seek (or whose length is unknown) is read up to the start instead */
    if (skip > 0 && sf_seek(in, skip, SEEK_SET) < 0) {
        while (skip > 0 && ok && (got = sf_readf_float(in, buf, skip < BLOCK ? skip : BLOCK)) > 0) {
            skip -= got;
            ok = !(stop && *stop);
        }
    }
    sf_count_t left = end > 0.0 ? (sf_count_t)((end - (start > 0.0 ? start : 0.0)) * in_info.samplerate + 0.5) : -1;
    SNDFILE *out = ok ? sf_open(to, SFM_WRITE, &out_info) : NULL;
    if (ok && !out) {
        snprintf(err, errlen, "cannot make %s: %s", to, sf_strerror(NULL));
        free(buf);
        rs_free(&rs);
        sf_close(in);
        return false;
    }
    if (out) {
        tb_sf_tune(out, f);
        if (mono) tune_speech(out, f);
    }
    while (ok && left != 0 && (got = sf_readf_float(in, buf, left > 0 && left < BLOCK ? left : BLOCK)) > 0) {
        if (stop && *stop) {
            ok = false;
            break;
        }
        if (mono && ch > 1) /* the mean of the channels, in place: frame i only ever reads frames >= i */
            for (sf_count_t i = 0; i < got; i++) {
                float sum = 0.0f;
                for (int c = 0; c < ch; c++) sum += buf[i * ch + c];
                buf[i] = sum / (float)ch;
            }
        bool wrote = resample ? rs_push(&rs, buf, (size_t)got, out) : sf_writef_float(out, buf, got) == got;
        if (!wrote) {
            snprintf(err, errlen, "cannot write %s: %s", to, sf_strerror(out));
            ok = false;
        }
        if (left > 0) left -= got;
    }
    if (ok && resample && !rs_run(&rs, out, true)) {
        snprintf(err, errlen, "cannot write %s: %s", to, sf_strerror(out));
        ok = false;
    }
    if (stop && *stop) {
        snprintf(err, errlen, "stopped");
        ok = false;
    }
    rs_free(&rs);
    free(buf);
    sf_close(in);
    if (out && sf_close(out) != 0 && ok) {
        snprintf(err, errlen, "cannot finish %s", to);
        ok = false;
    }
    if (!ok) unlink(to);
    return ok;
}
