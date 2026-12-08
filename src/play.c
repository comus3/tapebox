#include "play.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pipewire/pipewire.h>
#include <pthread.h>
#include <sndfile.h>
#include <spa/param/audio/format-utils.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "util.h"

#define RING_SAMPLES (1u << 18) /* about 1.3 s of stereo at 48 kHz: the decode thread stays well ahead */
#define CHUNK_FRAMES 4096u
#define MAX_CH 8u

struct tb_play {
    struct pw_loop *loop;
    struct spa_source *end_ev; /* the callback tells the UI's loop that the file is done or the stream failed */
    struct pw_context *ctx;
    struct pw_core *core;
    struct pw_stream *stream;
    struct spa_hook core_hook, stream_hook;
    SNDFILE *file;
    uint32_t rate, channels;
    uint64_t frames;
    enum tb_play_state state; /* the UI's thread only */
    tb_ring ring;
    pthread_t thread;
    bool thread_on;
    atomic_bool quit, eof, ended, failed, decode_failed; /* eof: the decoder reached the real end (or an error) */
    _Atomic uint64_t pos; /* frames played */
    _Atomic uint32_t flush_to; /* a seek: the callback throws away what is in the ring up to here */
    _Atomic uint64_t flush_pos;
    _Atomic uint32_t epoch, seen;
    pthread_mutex_t lock; /* the error text */
    char error[256];
    bool has_error;
    float chunk[CHUNK_FRAMES * MAX_CH];
};

uint32_t tb_play_pull(tb_ring *r, float *dst, uint32_t frames, uint32_t channels)
{
    uint32_t want = frames * channels, take = tb_ring_avail(r);
    if (take > want) take = want;
    take -= take % channels; /* never half a frame */
    uint32_t got = take ? tb_ring_pop(r, dst, take) : 0;
    memset(dst + got, 0, (size_t)(want - got) * sizeof(float));
    return got / channels;
}

double tb_play_clamp(double seconds, double len)
{
    if (isnan(seconds) || seconds < 0.0) return 0.0;
    return seconds > len ? len : seconds;
}

static void set_error(tb_play *p, const char *text)
{
    pthread_mutex_lock(&p->lock);
    tb_copy(p->error, sizeof p->error, text);
    p->has_error = true;
    pthread_mutex_unlock(&p->lock);
}

bool tb_play_error(tb_play *p, char *err, size_t n)
{
    pthread_mutex_lock(&p->lock);
    bool had = p->has_error;
    if (had) tb_copy(err, n, p->error);
    p->has_error = false;
    pthread_mutex_unlock(&p->lock);
    return had;
}

/* ---- the decode thread: file -> ring */

static void nap(void)
{
    struct timespec ts = {0, 5 * 1000 * 1000};
    nanosleep(&ts, NULL);
}

static void *decode_main(void *arg)
{
    tb_play *p = arg;
    uint64_t done = (uint64_t)sf_seek(p->file, 0, SEEK_CUR);
    while (!atomic_load(&p->quit)) {
        sf_count_t got = sf_readf_float(p->file, p->chunk, CHUNK_FRAMES);
        if (got <= 0) {
            if (sf_error(p->file) != SF_ERR_NO_ERROR) {
                set_error(p, sf_strerror(p->file));
                atomic_store(&p->decode_failed, true);
            } else if (done + p->rate / 2 < p->frames) {
                set_error(p, "the file ends early (damaged or cut short)");
                atomic_store(&p->decode_failed, true);
            }
            atomic_store(&p->eof, true); /* only a real end: a thread told to quit says nothing about the file */
            break;
        }
        done += (uint64_t)got;
        uint32_t n = (uint32_t)got * p->channels;
        while (!atomic_load(&p->quit) && !tb_ring_push(&p->ring, p->chunk, n)) nap(); /* full: wait for the stream */
    }
    return NULL;
}

static bool start_thread(tb_play *p)
{
    atomic_store(&p->quit, false);
    atomic_store(&p->eof, false);
    atomic_store(&p->decode_failed, false);
    p->thread_on = pthread_create(&p->thread, NULL, decode_main, p) == 0;
    return p->thread_on;
}

static void stop_thread(tb_play *p)
{
    if (!p->thread_on) return;
    atomic_store(&p->quit, true);
    pthread_join(p->thread, NULL);
    p->thread_on = false;
}

/* ---- the stream: the real-time side only reads atomics and the ring */

static void on_process(void *data)
{
    tb_play *p = data;
    struct pw_buffer *b = pw_stream_dequeue_buffer(p->stream);
    if (!b) return;
    struct spa_data *d = &b->buffer->datas[0];
    float *dst = d->data;
    if (!dst) {
        pw_stream_queue_buffer(p->stream, b);
        return;
    }
    uint32_t stride = p->channels * (uint32_t)sizeof(float);
    uint32_t n = d->maxsize / stride;
    if (b->requested && b->requested < n) n = (uint32_t)b->requested;
    uint32_t epoch = atomic_load(&p->epoch);
    if (epoch != atomic_load(&p->seen)) { /* a seek: drop what was decoded for the old place */
        atomic_store(&p->ring.r, atomic_load(&p->flush_to));
        atomic_store(&p->pos, atomic_load(&p->flush_pos));
        atomic_store(&p->seen, epoch);
    }
    bool eof = atomic_load(&p->eof); /* read before the ring: everything pushed by then is in it */
    uint32_t got = tb_play_pull(&p->ring, dst, n, p->channels);
    atomic_fetch_add(&p->pos, got);
    if (got < n && eof && !atomic_exchange(&p->ended, true)) pw_loop_signal_event(p->loop, p->end_ev);
    d->chunk->offset = 0;
    d->chunk->stride = (int32_t)stride;
    d->chunk->size = n * stride;
    pw_stream_queue_buffer(p->stream, b);
}

static void on_state(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error)
{
    tb_play *p = data;
    (void)old;
    if (state != PW_STREAM_STATE_ERROR) return;
    set_error(p, error ? error : "the stream failed");
    if (!atomic_exchange(&p->failed, true)) pw_loop_signal_event(p->loop, p->end_ev);
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_state,
    .process = on_process,
};

static void on_core_error(void *data, uint32_t id, int seq, int res, const char *message)
{
    tb_play *p = data;
    (void)seq;
    if (id != PW_ID_CORE || res != -EPIPE) return; /* the sound server went away */
    set_error(p, message ? message : "lost the sound server");
    if (!atomic_exchange(&p->failed, true)) pw_loop_signal_event(p->loop, p->end_ev);
}

static const struct pw_core_events core_events = {
    PW_VERSION_CORE_EVENTS,
    .error = on_core_error,
};

/* the thread, the stream and the connection, in that order; the stream's destruction waits for the
 * real-time side, so nothing touches the ring after it */
static void teardown(tb_play *p)
{
    stop_thread(p);
    if (p->stream) {
        spa_hook_remove(&p->stream_hook);
        pw_stream_destroy(p->stream);
        p->stream = NULL;
    }
    if (p->core) {
        spa_hook_remove(&p->core_hook);
        pw_core_disconnect(p->core);
        p->core = NULL;
    }
    tb_ring_reset(&p->ring);
    atomic_store(&p->epoch, 0);
    atomic_store(&p->seen, 0);
}

static void on_end(void *data, uint64_t count)
{
    tb_play *p = data;
    (void)count;
    if (!atomic_load(&p->ended) && !atomic_load(&p->failed)) return;
    bool done = atomic_load(&p->ended) && !atomic_load(&p->failed);
    if (!done && !atomic_load(&p->failed)) return;
    /* an end raised before a seek is stale: believe it only if the decoder really is at the end and the
     * ring is drained under the current seek */
    if (done && !(atomic_load(&p->eof) && tb_ring_avail(&p->ring) == 0 && atomic_load(&p->epoch) == atomic_load(&p->seen))) {
        atomic_store(&p->ended, false);
        return;
    }
    bool decode_err = atomic_load(&p->decode_failed);
    teardown(p);
    atomic_store(&p->ended, false);
    atomic_store(&p->failed, false);
    p->state = TB_PLAY_STOPPED;
    if (!decode_err) atomic_store(&p->pos, done ? p->frames : 0); /* after a decode error it stays where it got to */
}

static bool open_stream(tb_play *p)
{
    p->core = NULL;
    p->ctx = p->ctx ? p->ctx : pw_context_new(p->loop, NULL, 0);
    if (!p->ctx) {
        set_error(p, "cannot start the audio side");
        return false;
    }
    p->core = pw_context_connect(p->ctx, NULL, 0);
    if (!p->core) {
        set_error(p, "cannot reach the sound server");
        return false;
    }
    pw_core_add_listener(p->core, &p->core_hook, &core_events, p);
    struct pw_properties *props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback",
                                                    PW_KEY_MEDIA_ROLE, "Music", PW_KEY_APP_NAME, "Tapebox",
                                                    PW_KEY_NODE_NAME, "tapebox-play", "tapebox.ignore", "true", NULL);
    const char *target = getenv("TAPEBOX_PLAY_TARGET");
    if (props && target && target[0]) pw_properties_set(props, PW_KEY_TARGET_OBJECT, target);
    p->stream = props ? pw_stream_new(p->core, "Tapebox", props) : NULL;
    if (!p->stream) {
        set_error(p, "cannot create the playback stream");
        return false;
    }
    pw_stream_add_listener(p->stream, &p->stream_hook, &stream_events, p);
    uint8_t pod[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pod, sizeof pod);
    struct spa_audio_info_raw info = SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_F32, .rate = p->rate,
                                                             .channels = p->channels);
    if (p->channels == 1) {
        info.position[0] = SPA_AUDIO_CHANNEL_MONO;
    } else if (p->channels == 2) {
        info.position[0] = SPA_AUDIO_CHANNEL_FL;
        info.position[1] = SPA_AUDIO_CHANNEL_FR;
    } else {
        info.flags = SPA_AUDIO_FLAG_UNPOSITIONED;
    }
    const struct spa_pod *params[1] = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info)};
    int rc = pw_stream_connect(p->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                               PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
                               params, 1);
    if (rc < 0) {
        set_error(p, "cannot connect the playback stream");
        return false;
    }
    return true;
}

static void start(tb_play *p)
{
    uint64_t at = atomic_load(&p->pos);
    if (at >= p->frames) at = 0; /* played to the end: again from the start */
    atomic_store(&p->ended, false);
    atomic_store(&p->failed, false);
    if (sf_seek(p->file, (sf_count_t)at, SEEK_SET) < 0) {
        set_error(p, sf_strerror(p->file));
        return;
    }
    atomic_store(&p->pos, at);
    tb_ring_reset(&p->ring);
    bool ok = open_stream(p);
    if (ok && !start_thread(p)) {
        set_error(p, "cannot start the decoder");
        ok = false;
    }
    if (!ok) {
        teardown(p);
        return;
    }
    p->state = TB_PLAY_PLAYING;
}

/* ---- the UI's calls */

tb_play *tb_play_new(struct pw_loop *loop, char *err, size_t n)
{
    if (!loop) {
        tb_copy(err, n, "no event loop given");
        return NULL;
    }
    tb_play *p = calloc(1, sizeof *p);
    if (!p) {
        tb_copy(err, n, "out of memory");
        return NULL;
    }
    pw_init(NULL, NULL);
    p->loop = loop;
    pthread_mutex_init(&p->lock, NULL);
    if (!tb_ring_init(&p->ring, RING_SAMPLES)) {
        tb_copy(err, n, "out of memory");
        pthread_mutex_destroy(&p->lock);
        pw_deinit();
        free(p);
        return NULL;
    }
    p->end_ev = pw_loop_add_event(loop, on_end, p);
    if (err && n) err[0] = '\0';
    return p;
}

static void close_file(tb_play *p)
{
    if (p->file) sf_close(p->file);
    p->file = NULL;
    p->rate = p->channels = 0;
    p->frames = 0;
    atomic_store(&p->pos, 0);
}

bool tb_play_load(tb_play *p, const char *path, char *err, size_t n)
{
    tb_play_stop(p);
    close_file(p);
    SF_INFO si;
    memset(&si, 0, sizeof si);
    /* close-on-exec: the children the window starts (gio, xdg-open, the transcriber) must not inherit the file */
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        tb_copy(err, n, strerror(errno));
        return false;
    }
    SNDFILE *f = sf_open_fd(fd, SFM_READ, &si, 1); /* it closes fd, also when it fails */
    if (!f) {
        tb_copy(err, n, sf_strerror(NULL));
        return false;
    }
    if (si.frames <= 0 || si.samplerate <= 0 || si.channels <= 0 || (uint32_t)si.channels > MAX_CH) {
        sf_close(f);
        tb_copy(err, n, si.frames <= 0 ? "the file is empty or cut short" : "unsupported audio format");
        return false;
    }
    float probe[MAX_CH];
    if (sf_readf_float(f, probe, 1) < 1 || sf_seek(f, 0, SEEK_SET) < 0) { /* a header with no audio behind it */
        sf_close(f);
        tb_copy(err, n, "the file is damaged or cut short");
        return false;
    }
    p->file = f;
    p->rate = (uint32_t)si.samplerate;
    p->channels = (uint32_t)si.channels;
    p->frames = (uint64_t)si.frames;
    if (err && n) err[0] = '\0';
    return true;
}

void tb_play_pause(tb_play *p)
{
    if (p->state != TB_PLAY_PLAYING) return;
    pw_stream_set_active(p->stream, false);
    p->state = TB_PLAY_PAUSED;
}

void tb_play_toggle(tb_play *p)
{
    if (!p->file) return;
    if (p->state == TB_PLAY_PLAYING) {
        tb_play_pause(p);
    } else if (p->state == TB_PLAY_PAUSED) {
        pw_stream_set_active(p->stream, true);
        p->state = TB_PLAY_PLAYING;
    } else {
        start(p);
    }
}

void tb_play_stop(tb_play *p)
{
    teardown(p);
    atomic_store(&p->ended, false);
    atomic_store(&p->failed, false);
    p->state = TB_PLAY_STOPPED;
    atomic_store(&p->pos, 0);
}

void tb_play_seek(tb_play *p, double seconds)
{
    if (!p->file) return;
    if (atomic_load(&p->ended) || atomic_load(&p->failed)) on_end(p, 1); /* the end arrived, not yet handled */
    uint64_t at = (uint64_t)(tb_play_clamp(seconds, tb_play_len(p)) * p->rate);
    if (at > p->frames) at = p->frames;
    if (p->state == TB_PLAY_STOPPED) {
        atomic_store(&p->pos, at);
        return;
    }
    stop_thread(p); /* the decoder is parked while the file moves */
    if (sf_seek(p->file, (sf_count_t)at, SEEK_SET) < 0) {
        set_error(p, sf_strerror(p->file));
        teardown(p);
        p->state = TB_PLAY_STOPPED;
        return;
    }
    /* the callback owns the ring's read side: it throws away what is there now (up to the write position) */
    atomic_store(&p->eof, false); /* the decoder is joined: nothing sets it until it is restarted */
    atomic_store(&p->flush_to, atomic_load(&p->ring.w));
    atomic_store(&p->flush_pos, at);
    atomic_fetch_add(&p->epoch, 1);
    atomic_store(&p->pos, at); /* a paused stream shows the new place at once */
    atomic_store(&p->ended, false); /* an end raised before this seek is not the new place's */
    start_thread(p);
}

double tb_play_pos(const tb_play *p)
{
    if (!p->rate) return 0.0;
    uint64_t at = atomic_load(&p->pos);
    return (double)(at > p->frames ? p->frames : at) / p->rate; /* a header's length can be a little short */
}

double tb_play_len(const tb_play *p)
{
    return p->rate ? (double)p->frames / p->rate : 0.0;
}

enum tb_play_state tb_play_state(const tb_play *p)
{
    return p->state;
}

void tb_play_free(tb_play *p)
{
    if (!p) return;
    teardown(p);
    close_file(p);
    if (p->ctx) pw_context_destroy(p->ctx);
    if (p->end_ev) pw_loop_destroy_source(p->loop, p->end_ev);
    tb_ring_free(&p->ring);
    pthread_mutex_destroy(&p->lock);
    free(p);
    pw_deinit();
}
