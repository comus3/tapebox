#include "writer.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sndfile.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "files.h"
#include "resample.h"
#include "ring.h"
#include "util.h"

#define RING_SAMPLES (1u << 20) /* 524288 stereo frames: about 11 s at 48 kHz */
#define CHUNK_FRAMES 4096u
#define NFILES (1 + TB_NCH)
/* the tap: two mono queues (the microphone, the others), as many seconds as the stereo ones */
#define TAP_RING (RING_SAMPLES / 2)
#define NTAPS 2
#define TAP_RT_BLOCK 1024u /* the real-time side downmixes through this many samples at a time */
#define TAP_OUT_MAX (2u * CHUNK_FRAMES + 8u) /* a chunk at 8 kHz made 16 kHz, and a little room */
#define TAP_SECOND ((uint64_t)TB_TAP_RATE * 2u) /* bytes in a second of a tap file (s16le mono) */
#define TAP_KEEP_DEFAULT 300.0                   /* TAPEBOX_LIVE_KEEP: seconds of each tap file kept on the disk */
#define TAP_FREE_STEP (30u * TAP_SECOND)         /* what is older is freed by this much at a time */
#define TAP_HARD_CAP (1200u * TAP_SECOND)        /* on a filesystem that cannot free the start of a file: 20 min */

struct tb_writer {
    tb_ring ring[NFILES]; /* 0 the mix, 1.. the channels */
    SNDFILE *file[NFILES];
    int fd[NFILES]; /* ours to close: the files are made by us (never written over) and handed to the library */
    atomic_bool stem[TB_NCH];
    atomic_bool running, quit, failed;
    _Atomic uint64_t pushed, dropped;
    pthread_t thread;
    pthread_mutex_t lock; /* the error text */
    char error[256];
    int fail_fd;
    bool wav;
    float chunk[CHUNK_FRAMES * 2];

    /* the tap. Paths and descriptors are the main thread's before the start and after the stop, the
     * writer thread's in between; tapping is what the real-time side looks at. */
    tb_ring tap_ring[NTAPS]; /* 0 the microphone, 1 the others */
    char tap_path[NTAPS][TB_PATH];
    int tap_fd[NTAPS];
    tb_resampler *tap_rs[NTAPS];
    atomic_bool tapping;
    _Atomic uint64_t tap_dropped;
    uint64_t tap_written[NTAPS], tap_freed[NTAPS], tap_keep; /* bytes: the writer thread's */
    bool tap_no_holes;
    float tap_rt[TAP_RT_BLOCK];         /* the real-time side's own */
    float tap_in[CHUNK_FRAMES];         /* the writer thread's own, from here on */
    float tap_out[TAP_OUT_MAX];
    unsigned char tap_bytes[TAP_OUT_MAX * 2];
};

bool tb_format_supported(enum tb_format f, int rate)
{
    SF_INFO info;
    return tb_sf_info(f, rate, 2, &info);
}

tb_writer *tb_writer_new(void)
{
    tb_writer *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->fail_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    for (int i = 0; i < NFILES; i++) w->fd[i] = -1;
    for (int k = 0; k < NTAPS; k++) w->tap_fd[k] = -1;
    pthread_mutex_init(&w->lock, NULL);
    for (int i = 0; i < NFILES; i++) {
        if (!tb_ring_init(&w->ring[i], RING_SAMPLES)) {
            tb_writer_free(w);
            return NULL;
        }
    }
    for (int k = 0; k < NTAPS; k++) {
        if (!tb_ring_init(&w->tap_ring[k], TAP_RING)) {
            tb_writer_free(w);
            return NULL;
        }
    }
    return w;
}

void tb_writer_free(tb_writer *w)
{
    if (!w) return;
    tb_writer_stop(w);
    for (int i = 0; i < NFILES; i++) tb_ring_free(&w->ring[i]);
    for (int k = 0; k < NTAPS; k++) tb_ring_free(&w->tap_ring[k]);
    if (w->fail_fd >= 0) close(w->fail_fd);
    pthread_mutex_destroy(&w->lock);
    free(w);
}

static void fail(tb_writer *w, const char *what, const char *why)
{
    pthread_mutex_lock(&w->lock);
    if (!w->error[0]) snprintf(w->error, sizeof w->error, "%s: %s", what, why);
    pthread_mutex_unlock(&w->lock);
    if (!atomic_exchange(&w->failed, true) && w->fail_fd >= 0) {
        uint64_t one = 1;
        if (write(w->fail_fd, &one, sizeof one) < 0) { /* the flag above is what counts */
        }
    }
}

/* both tap files go, or neither: the follower reads them side by side */
static void tap_close(tb_writer *w)
{
    atomic_store(&w->tapping, false);
    for (int k = 0; k < NTAPS; k++) {
        if (w->tap_fd[k] >= 0) close(w->tap_fd[k]); /* raw bytes that only grow: nothing left to finish */
        w->tap_fd[k] = -1;
    }
}

static bool write_all(int fd, const unsigned char *p, size_t n)
{
    while (n > 0) {
        ssize_t got = write(fd, p, n);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return false;
        p += got;
        n -= (size_t)got;
    }
    return true;
}

/* What is old in a tap file goes from the disk while the call goes on: an hour would be 115 MB a file. The file keeps
 * its length (the follower reads by offset and counts the seconds from it); its start becomes a hole. The follower
 * skips ahead once it is two minutes behind (chunk.h), so what is older than tap_keep is never read again. A
 * filesystem that cannot make holes keeps all of it, up to TAP_HARD_CAP: then the live copy stops (the recording
 * is written down at its end, as without one). */
static void tap_free(tb_writer *w, int k)
{
    uint64_t keep = w->tap_keep, step = keep < TAP_FREE_STEP ? keep : TAP_FREE_STEP;
    if (step == 0) step = 1;
    if (w->tap_written[k] < w->tap_freed[k] + keep + step) return;
    uint64_t upto = (w->tap_written[k] - keep) & ~(uint64_t)4095; /* whole blocks */
    if (!w->tap_no_holes && upto > w->tap_freed[k]) {
        if (fallocate(w->tap_fd[k], FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)w->tap_freed[k], (off_t)(upto - w->tap_freed[k])) == 0) {
            w->tap_freed[k] = upto;
            return;
        }
        w->tap_no_holes = true;
    }
    if (w->tap_no_holes && w->tap_written[k] >= TAP_HARD_CAP) {
        fprintf(stderr, "tapebox: the live copy for the transcriber stopped: this filesystem cannot free its start\n");
        tap_close(w);
    }
}

/* TAPEBOX_LIVE_KEEP: a second to a day (below about 150 s a follower that falls behind may read silence) */
static uint64_t tap_keep_bytes(void)
{
    const char *v = getenv("TAPEBOX_LIVE_KEEP");
    char *end = NULL;
    double s = v && v[0] ? strtod(v, &end) : TAP_KEEP_DEFAULT;
    if (v && v[0] && (end == v || *end != '\0' || !isfinite(s))) s = TAP_KEEP_DEFAULT;
    s = s < 1.0 ? 1.0 : s > 86400.0 ? 86400.0 : s;
    return (uint64_t)s * TAP_SECOND;
}

/* one tap queue through its resampler into its file (16-bit little-endian, whatever this machine is) */
static bool drain_tap(tb_writer *w, int k)
{
    bool any = false;
    for (;;) {
        uint32_t got = tb_ring_pop(&w->tap_ring[k], w->tap_in, CHUNK_FRAMES);
        if (got == 0) break;
        any = true;
        if (!atomic_load(&w->tapping) || !w->tap_rs[k]) continue; /* keep emptying, write nothing more */
        size_t made = tb_resampler_run(w->tap_rs[k], w->tap_in, got, w->tap_out);
        for (size_t i = 0; i < made; i++) {
            float x = w->tap_out[i];
            x = x > 1.0f ? 1.0f : x < -1.0f ? -1.0f : x;
            uint16_t v = (uint16_t)(int16_t)lrintf(x * 32767.0f);
            w->tap_bytes[2 * i] = (unsigned char)(v & 0xffu);
            w->tap_bytes[2 * i + 1] = (unsigned char)(v >> 8);
        }
        if (!write_all(w->tap_fd[k], w->tap_bytes, made * 2)) {
            /* the transcriber loses its live copy, the recording goes on: it is written down at the end */
            fprintf(stderr, "tapebox: the live copy for the transcriber stopped: %s\n", strerror(errno));
            tap_close(w);
            continue;
        }
        w->tap_written[k] += made * 2;
        tap_free(w, k);
    }
    return any;
}

/* empty the queues into the files; returns whether anything was written */
static bool drain(tb_writer *w)
{
    bool any = false;
    for (int i = 0; i < NFILES; i++) {
        for (;;) {
            uint32_t got = tb_ring_pop(&w->ring[i], w->chunk, CHUNK_FRAMES * 2);
            if (got == 0) break;
            any = true;
            if (!w->file[i] || atomic_load(&w->failed)) continue; /* keep emptying, write nothing more */
            sf_count_t frames = (sf_count_t)(got / 2);
            if (sf_writef_float(w->file[i], w->chunk, frames) != frames) fail(w, "cannot write", sf_strerror(w->file[i]));
        }
    }
    for (int k = 0; k < NTAPS; k++)
        if (drain_tap(w, k)) any = true;
    return any;
}

static void *writer_main(void *arg)
{
    tb_writer *w = arg;
    const struct timespec nap = {0, 20 * 1000 * 1000};
    int ticks = 0;
    while (!atomic_load(&w->quit)) {
        if (!drain(w)) nanosleep(&nap, NULL);
        if (w->wav && ++ticks >= 100) { /* a WAV cut short by a crash still knows its length */
            ticks = 0;
            for (int i = 0; i < NFILES; i++)
                if (w->file[i]) sf_command(w->file[i], SFC_UPDATE_HEADER_NOW, NULL, 0);
        }
    }
    drain(w);
    return NULL;
}

/* The file is made here or not at all: a name was chosen because it was free, and if something took it since
 * (a copy, a rename), that file is left alone. */
static SNDFILE *open_file(const char *path, enum tb_format f, int rate, int *fd_out, char *err, size_t errlen)
{
    SF_INFO info;
    *fd_out = -1;
    if (!tb_sf_info(f, rate, 2, &info)) {
        snprintf(err, errlen, "cannot write %s at %d Hz here", tb_format_name(f), rate);
        return NULL;
    }
    int fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) {
        snprintf(err, errlen, "cannot make %s: %s", path, strerror(errno));
        return NULL;
    }
    SNDFILE *sf = sf_open_fd(fd, SFM_WRITE, &info, SF_FALSE);
    if (!sf) {
        snprintf(err, errlen, "cannot make %s: %s", path, sf_strerror(NULL));
        close(fd);
        unlink(path); /* ours, and empty */
        return NULL;
    }
    tb_sf_tune(sf, f);
    *fd_out = fd;
    return sf;
}

static void close_files(tb_writer *w)
{
    for (int i = 0; i < NFILES; i++) {
        if (w->file[i]) {
            if (sf_close(w->file[i]) != 0) fail(w, "cannot finish the file", "close failed");
            w->file[i] = NULL;
        }
        if (w->fd[i] >= 0) {
            if (close(w->fd[i]) != 0) fail(w, "cannot finish the file", strerror(errno));
            w->fd[i] = -1;
        }
    }
    for (int ch = 0; ch < TB_NCH; ch++) atomic_store(&w->stem[ch], false);
}

static void tap_end(tb_writer *w)
{
    tap_close(w);
    for (int k = 0; k < NTAPS; k++) {
        tb_resampler_free(w->tap_rs[k]);
        w->tap_rs[k] = NULL;
        w->tap_path[k][0] = '\0';
    }
}

/* The tap's files, made new (a file left by an earlier try of the same name is written over), private.
 * Anything wrong: no tap, and the recording goes on without it. */
static void tap_begin(tb_writer *w, int rate)
{
    if (!w->tap_path[0][0] || !w->tap_path[1][0]) return;
    w->tap_keep = tap_keep_bytes();
    w->tap_no_holes = false;
    for (int k = 0; k < NTAPS; k++) {
        w->tap_written[k] = w->tap_freed[k] = 0;
        w->tap_rs[k] = tb_resampler_new(rate, TB_TAP_RATE);
        if (!w->tap_rs[k] || tb_resampler_max_out(w->tap_rs[k], CHUNK_FRAMES) > TAP_OUT_MAX) {
            tap_close(w);
            return;
        }
        w->tap_fd[k] = open(w->tap_path[k], O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (w->tap_fd[k] < 0) {
            tap_close(w);
            return;
        }
    }
    atomic_store(&w->tapping, true);
}

void tb_writer_set_tap(tb_writer *w, const char *mic_path, const char *them_path)
{
    if (atomic_load(&w->running)) return;
    if (!tb_copy(w->tap_path[0], TB_PATH, mic_path) || !tb_copy(w->tap_path[1], TB_PATH, them_path))
        w->tap_path[0][0] = w->tap_path[1][0] = '\0'; /* cut short: a wrong name is no tap */
}

bool tb_writer_tapping(const tb_writer *w)
{
    return atomic_load(&w->tapping);
}

uint64_t tb_writer_tap_dropped(const tb_writer *w)
{
    return atomic_load(&w->tap_dropped);
}

void tb_writer_push_tap(tb_writer *w, float *const stems[TB_NCH], const float gain[TB_NCH], uint32_t n)
{
    if (n == 0 || !atomic_load(&w->running) || !atomic_load(&w->tapping)) return;
    /* both queues get the block or neither does: the two files stay the same length */
    if (tb_ring_space(&w->tap_ring[0]) < n || tb_ring_space(&w->tap_ring[1]) < n) {
        atomic_fetch_add(&w->tap_dropped, n);
        return;
    }
    const float *mic = stems ? stems[TB_CH_MIC] : NULL, *call = stems ? stems[TB_CH_CALL] : NULL,
                *other = stems ? stems[TB_CH_OTHER] : NULL;
    const float gm = 0.5f * gain[TB_CH_MIC], gc = 0.5f * gain[TB_CH_CALL], go = 0.5f * gain[TB_CH_OTHER];
    /* the only writer of these queues, so the room seen above is still there piece by piece */
    for (uint32_t at = 0; at < n; at += TAP_RT_BLOCK) {
        uint32_t m = n - at < TAP_RT_BLOCK ? n - at : TAP_RT_BLOCK;
        for (uint32_t i = 0; i < m; i++) {
            size_t j = 2 * (size_t)(at + i);
            w->tap_rt[i] = mic ? (mic[j] + mic[j + 1]) * gm : 0.0f;
        }
        tb_ring_push(&w->tap_ring[0], w->tap_rt, m);
        for (uint32_t i = 0; i < m; i++) {
            size_t j = 2 * (size_t)(at + i);
            float v = 0.0f;
            if (call) v += (call[j] + call[j + 1]) * gc;
            if (other) v += (other[j] + other[j + 1]) * go;
            w->tap_rt[i] = v;
        }
        tb_ring_push(&w->tap_ring[1], w->tap_rt, m);
    }
}

bool tb_writer_start(tb_writer *w, const tb_file_plan *plan, char *err, size_t errlen)
{
    if (atomic_load(&w->running)) {
        snprintf(err, errlen, "already recording");
        return false;
    }
    pthread_mutex_lock(&w->lock);
    w->error[0] = '\0';
    pthread_mutex_unlock(&w->lock);
    atomic_store(&w->failed, false);
    atomic_store(&w->quit, false);
    atomic_store(&w->pushed, 0);
    atomic_store(&w->dropped, 0);
    if (w->fail_fd >= 0) {
        uint64_t old;
        if (read(w->fail_fd, &old, sizeof old) < 0) { /* nothing was pending */
        }
    }
    for (int i = 0; i < NFILES; i++) tb_ring_reset(&w->ring[i]);
    for (int k = 0; k < NTAPS; k++) tb_ring_reset(&w->tap_ring[k]);
    atomic_store(&w->tap_dropped, 0);
    w->wav = plan->format == TB_FMT_WAV;
    w->file[0] = open_file(plan->path, plan->format, plan->rate, &w->fd[0], err, errlen);
    bool ok = w->file[0] != NULL;
    for (int ch = 0; ok && ch < TB_NCH; ch++) {
        if (!plan->stem[ch][0]) continue;
        w->file[1 + ch] = open_file(plan->stem[ch], plan->format, plan->rate, &w->fd[1 + ch], err, errlen);
        ok = w->file[1 + ch] != NULL;
    }
    if (ok) tap_begin(w, plan->rate);
    if (ok && pthread_create(&w->thread, NULL, writer_main, w) != 0) {
        snprintf(err, errlen, "cannot start the writer thread");
        ok = false;
    }
    if (!ok) {
        tap_end(w);
        for (int i = 0; i < NFILES; i++) {
            if (!w->file[i]) continue;
            sf_close(w->file[i]);
            w->file[i] = NULL;
            close(w->fd[i]);
            w->fd[i] = -1;
            unlink(i == 0 ? plan->path : plan->stem[i - 1]); /* no empty leftovers */
        }
        return false;
    }
    for (int ch = 0; ch < TB_NCH; ch++) atomic_store(&w->stem[ch], w->file[1 + ch] != NULL);
    atomic_store(&w->running, true);
    return true;
}

bool tb_writer_running(const tb_writer *w)
{
    return atomic_load(&w->running);
}

bool tb_writer_has_stem(const tb_writer *w, int ch)
{
    return ch >= 0 && ch < TB_NCH && atomic_load(&w->stem[ch]);
}

void tb_writer_push(tb_writer *w, const float *mix, float *const stems[TB_NCH], uint32_t n)
{
    if (n == 0 || !atomic_load(&w->running)) return;
    /* every file gets the block or none does: the files stay the same length */
    uint32_t samples = n * 2;
    bool room = tb_ring_space(&w->ring[0]) >= samples;
    for (int ch = 0; room && ch < TB_NCH; ch++)
        if (atomic_load(&w->stem[ch]) && tb_ring_space(&w->ring[1 + ch]) < samples) room = false;
    if (!room) {
        atomic_fetch_add(&w->dropped, n);
        return;
    }
    tb_ring_push(&w->ring[0], mix, samples);
    for (int ch = 0; ch < TB_NCH; ch++)
        if (atomic_load(&w->stem[ch])) tb_ring_push(&w->ring[1 + ch], mix && stems ? stems[ch] : NULL, samples);
    atomic_fetch_add(&w->pushed, n);
}

void tb_writer_stop(tb_writer *w)
{
    if (!atomic_exchange(&w->running, false)) return;
    atomic_store(&w->quit, true);
    pthread_join(w->thread, NULL);
    close_files(w);
    tap_end(w);
}

uint64_t tb_writer_pushed(const tb_writer *w)
{
    return atomic_load(&w->pushed);
}

uint64_t tb_writer_dropped(const tb_writer *w)
{
    return atomic_load(&w->dropped);
}

void tb_writer_error(tb_writer *w, char *out, size_t n)
{
    pthread_mutex_lock(&w->lock);
    snprintf(out, n, "%s", w->error);
    pthread_mutex_unlock(&w->lock);
}

uint32_t tb_writer_room(const tb_writer *w)
{
    return tb_ring_space(&w->ring[0]) / 2;
}

int tb_writer_fail_fd(const tb_writer *w)
{
    return w->fail_fd;
}
