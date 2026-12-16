#include "engine.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pipewire/pipewire.h>
/* after pipewire.h: before PipeWire 1.2 or so this header uses struct spa_hook without declaring it */
#include <pipewire/extensions/metadata.h>
#include <pipewire/filter.h>
#include <poll.h>
#include <signal.h>
#include <spa/param/audio/format-utils.h>
#include <spa/utils/string.h>
#include <stdarg.h>
#include <spa/utils/result.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "conf.h"
#include "mixer.h"
#include "names.h"
#include "paths.h"
#include "route.h"
#include "status.h"
#include "util.h"
#include "writer.h"

#define MAX_CLIENTS 16
#define MAX_QUANTUM 8192u
#define LEVELS_MS 40
#define MAX_OBJECTS 65536 /* nodes, ports or links: a graph beyond this is not a desktop's */
#define REPLY_SIZE 32768
#define MSG_SIZE (TB_PATH + 320) /* a sentence with a file path and a reason in it */

typedef struct engine engine;

typedef struct {
    int fd;
    struct spa_source *src;
    char in[2048];
    size_t len;
    bool watch;
    bool quiet; /* a watcher that gets state events only: not a watcher for plugging, not a client for the linger */
    bool skip; /* inside a line longer than any request: dropped up to its end */
    engine *e;
} client;

typedef struct {
    uint32_t id;
    struct pw_proxy *proxy;
    struct spa_hook listener;
    engine *e;
} nodewatch;

typedef struct {
    uint32_t out_port, in_port;
    struct pw_proxy *proxy;
    struct spa_hook listener;
    engine *e;
    bool dead; /* refused or removed by the server: to be forgotten */
} ownlink;

typedef struct {
    uint32_t out_port, in_port;
    uint64_t until; /* monotonic ms: not retried before */
} badlink;

/* A capture stream on a Bluetooth headset's microphone, open while that microphone is plugged in. The
 * session manager switches a headset to its microphone profile only for a capture stream it links to the
 * headset's source, and looks at one link of that stream: our recorder node, linked by us to many nodes,
 * never counts. This one is linked by the session manager to the headset alone; what it hears is dropped.
 * `stream` is set before it connects and cleared only after it is destroyed (its process runs in the
 * real-time thread). */
typedef struct {
    struct pw_stream *stream;
    struct spa_hook listener;
    char target[128]; /* node.name of the microphone it holds */
    bool broken;      /* the stream reached its error state: closed by the next wake_update */
    char failed[128]; /* the microphone whose stream failed, not tried again before retry_at */
    uint64_t retry_at; /* monotonic ms */
} wakestream;

struct engine {
    bool rotating_fresh; /* rotate() is throwing away a file nothing was written to */
    char run_dir[TB_PATH], sock_path[TB_PATH], settings_path[TB_PATH];
    int lock_fd, listen_fd;
    tb_settings set;
    int exit_code;
    long linger_ms;

    struct pw_main_loop *main;
    struct pw_loop *loop;
    struct pw_context *ctx;
    struct pw_core *core;
    struct spa_hook core_l;
    struct pw_registry *registry;
    struct spa_hook registry_l;
    struct pw_metadata *metadata;
    struct spa_hook metadata_l;
    uint32_t metadata_id;
    struct pw_filter *filter;
    struct spa_hook filter_l;
    void *port[TB_NCH][2];
    int core_rate;

    /* the graph as the registry tells it; the tables grow with it */
    tb_node *nodes;
    nodewatch **watch;
    int nnodes, cap_nodes, cap_watch;
    tb_port *ports;
    int nports, cap_ports;
    tb_link *links;
    int nlinks, cap_links;
    bool overflowed; /* something did not fit (out of memory): the picture has holes */
    char default_source[128];
    tb_plan plan;
    ownlink *own[TB_MAX_WANT];
    int nown;
    badlink bad[TB_MAX_WANT];
    wakestream wake;

    struct spa_source *route_ev, *timer, *linger, *listen_src, *fail_src, *sig_int, *sig_term;
    client clients[MAX_CLIENTS];
    int nclients, nquiet, watchers; /* nclients counts every connection, quiet watchers included */
    bool linger_armed;

    /* shared with the real-time thread */
    _Atomic int rt_state;
    atomic_bool rt_busy;
    _Atomic float rt_gain[TB_NCH], rt_master;
    atomic_bool rt_mute[TB_NCH], rt_limiter;
    _Atomic float rt_peak[TB_NCH][2], rt_out[2], rt_reduction;
    _Atomic int rt_rate, rt_rec_rate;
    atomic_bool rt_rate_changed;
    _Atomic unsigned rt_epoch; /* goes up each time a recording starts or goes on after a pause */
    /* the real-time thread's own (the main thread reads the last three only after it stopped recording) */
    tb_mixer mixer;
    int rt_mixer_rate;
    unsigned rt_seen_epoch;
    bool rt_have_last;
    uint64_t rt_last_end; /* monotonic ns: where the last recorded block ended */
    uint64_t rt_debt;     /* frames of silence still owed to the file (the node was not run for a while) */
    float mixbuf[MAX_QUANTUM * 2];
    float stembuf[TB_NCH][MAX_QUANTUM * 2];

    /* the recording */
    tb_writer *writer;
    enum tb_state state;
    tb_file_plan files;
    char rec_base[200]; /* the recording's name without folder and extension (parts are named after it) */
    int rec_part;
    char last[TB_PATH], error[256];
    uint64_t last_dropped;
    tb_live_files live; /* the tap's files, for the transcriber that follows this recording */
    bool live_on;       /* a tap was asked for this recording */
    bool follow_wanted; /* the tap runs: a follower is started once the first sound is in the files */
    pid_t follower;     /* the follower started for this recording (0: none yet) */
    unsigned long long follower_start; /* its start time (/proc/PID/stat): the same PID later is still it */
    char sent_state[REPLY_SIZE]; /* the last state event, to say only what changed */
};

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("tapebox: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

/* ---------------------------------------------------------------- the real-time side */

static inline void peak_up(_Atomic float *slot, float v)
{
    if (v > atomic_load_explicit(slot, memory_order_relaxed)) atomic_store_explicit(slot, v, memory_order_relaxed);
}

static void on_process(void *data, struct spa_io_position *pos)
{
    engine *e = data;
    if (!pos || pos->clock.rate.denom == 0) return;
    uint64_t dur = pos->clock.duration;
    int rate = (int)pos->clock.rate.denom;
    if (dur == 0 || dur > MAX_QUANTUM) return;
    uint32_t n = (uint32_t)dur;
    const float *in[TB_NCH][2];
    for (int ch = 0; ch < TB_NCH; ch++)
        for (int side = 0; side < 2; side++) in[ch][side] = pw_filter_get_dsp_buffer(e->port[ch][side], n);
    tb_mix_params p;
    for (int ch = 0; ch < TB_NCH; ch++) {
        p.gain[ch] = atomic_load_explicit(&e->rt_gain[ch], memory_order_relaxed);
        p.mute[ch] = atomic_load_explicit(&e->rt_mute[ch], memory_order_relaxed);
    }
    p.master = atomic_load_explicit(&e->rt_master, memory_order_relaxed);
    p.limiter = atomic_load_explicit(&e->rt_limiter, memory_order_relaxed);
    if (rate != e->rt_mixer_rate) {
        tb_mixer_set_rate(&e->mixer, rate);
        e->rt_mixer_rate = rate;
    }
    atomic_store_explicit(&e->rt_rate, rate, memory_order_relaxed);

    /* busy brackets every touch of the writer: the main thread stops a recording by changing the state,
     * then waits for busy to drop (both sequentially consistent, so one of us always sees the other) */
    atomic_store(&e->rt_busy, true);
    int st = atomic_load(&e->rt_state);
    bool rec = st == TB_RECORDING;
    if (rec) {
        /* a recording that starts, or goes on after a pause: the time before this block is not the file's.
         * Before the look at the rate: a stop that follows (a new file for a new rate) must not take a pause
         * for missing blocks. */
        unsigned epoch = atomic_load(&e->rt_epoch);
        if (epoch != e->rt_seen_epoch) {
            e->rt_seen_epoch = epoch;
            e->rt_have_last = false;
        }
    }
    if (rec && rate != atomic_load_explicit(&e->rt_rec_rate, memory_order_relaxed)) {
        atomic_store(&e->rt_rate_changed, true); /* the main thread moves on to a new file */
        rec = false;
    }
    /* the tap needs every channel on its own, whether a file is kept for it or not */
    bool tap = rec && tb_writer_tapping(e->writer);
    float *stems[TB_NCH];
    bool any_stem = false;
    for (int ch = 0; ch < TB_NCH; ch++) {
        stems[ch] = rec && (tap || tb_writer_has_stem(e->writer, ch)) ? e->stembuf[ch] : NULL;
        if (stems[ch]) any_stem = true;
    }
    tb_mix_meter meter;
    tb_mixer_process(&e->mixer, &p, in, n, e->mixbuf, any_stem ? stems : NULL, &meter);
    if (rec) {
        uint64_t now = pos->clock.nsec;
        uint64_t dur_ns = (uint64_t)n * UINT64_C(1000000000) / (uint64_t)rate;
        /* blocks that never came (the node was not run, the sound system hiccuped) are time all the same */
        if (e->rt_have_last) {
            e->rt_debt += tb_gap_frames(e->rt_last_end, now, dur_ns, rate);
            if (e->rt_debt > (uint64_t)rate * UINT64_C(21600)) e->rt_debt = (uint64_t)rate * UINT64_C(21600);
        }
        if (e->rt_debt > 0) {
            uint32_t room = tb_writer_room(e->writer);
            uint32_t pay = room > 4 * n ? room - 4 * n : 0;
            if (pay > (uint32_t)rate) pay = (uint32_t)rate;
            if ((uint64_t)pay > e->rt_debt) pay = (uint32_t)e->rt_debt;
            if (pay > 0) {
                tb_writer_push(e->writer, NULL, NULL, pay);
                e->rt_debt -= pay;
            }
        }
        tb_writer_push(e->writer, e->mixbuf, stems, n);
        /* the silence paid above is not tapped: the follower hears what was said, not the gaps */
        if (tap) tb_writer_push_tap(e->writer, stems, p.gain, n);
        e->rt_last_end = now + dur_ns;
        e->rt_have_last = true;
    }
    atomic_store(&e->rt_busy, false);

    for (int ch = 0; ch < TB_NCH; ch++)
        for (int side = 0; side < 2; side++) peak_up(&e->rt_peak[ch][side], meter.peak[ch][side]);
    peak_up(&e->rt_out[0], meter.out[0]);
    peak_up(&e->rt_out[1], meter.out[1]);
    if (meter.reduction < atomic_load_explicit(&e->rt_reduction, memory_order_relaxed))
        atomic_store_explicit(&e->rt_reduction, meter.reduction, memory_order_relaxed);
}

/* ---------------------------------------------------------------- settings -> the sound path */

static void apply_mixer(engine *e)
{
    for (int ch = 0; ch < TB_NCH; ch++) {
        atomic_store(&e->rt_gain[ch], tb_db_to_gain(e->set.volume_db[ch]));
        atomic_store(&e->rt_mute[ch], e->set.mute[ch]);
    }
    atomic_store(&e->rt_master, tb_db_to_gain(e->set.master_db));
    atomic_store(&e->rt_limiter, e->set.limiter);
}

static bool listening(const engine *e)
{
    return e->watchers > 0 || e->state != TB_IDLE;
}

static enum tb_plug plug_mode(const engine *e)
{
    if (e->state != TB_IDLE) return TB_PLUG_RECORD; /* paused too: the microphone stays open, ready to go on */
    return e->watchers > 0 ? TB_PLUG_WATCH : TB_PLUG_NONE;
}

/* ---------------------------------------------------------------- what we say */

static double rec_seconds(const engine *e)
{
    int rate = e->files.rate > 0 ? e->files.rate : 48000;
    return e->state == TB_IDLE ? 0.0 : (double)tb_writer_pushed(e->writer) / rate;
}

static void fill_status(engine *e, tb_status *st)
{
    memset(st, 0, sizeof *st);
    st->version = TAPEBOX_VERSION;
    st->pid = (long)getpid();
    st->state = e->state;
    st->file = e->state == TB_IDLE ? "" : e->files.path;
    st->last = e->last;
    st->seconds = rec_seconds(e);
    st->rate = atomic_load(&e->rt_rate);
    if (st->rate == 0) st->rate = e->core_rate;
    st->dropped = e->state == TB_IDLE ? e->last_dropped : tb_writer_dropped(e->writer);
    st->error = e->error;
    st->listening = listening(e);
    int rate = st->rate > 0 ? st->rate : 48000;
    for (int f = 0; f < TB_FMT_COUNT; f++) st->format_ok[f] = tb_format_supported((enum tb_format)f, rate);
    st->set = &e->set;
    st->plan = &e->plan;
}

static void drop_client(engine *e, client *c)
{
    if (c->fd < 0) return;
    if (c->src) pw_loop_destroy_source(e->loop, c->src);
    close(c->fd);
    if (c->watch && !c->quiet) e->watchers--;
    if (c->quiet) e->nquiet--;
    c->fd = -1;
    c->src = NULL;
    c->watch = false;
    c->quiet = false;
    c->len = 0;
    e->nclients--;
    pw_loop_signal_event(e->loop, e->route_ev); /* one watcher less may mean unplugging; and the engine may be done */
}

/* one line to one client; a client that does not read is let go */
static bool send_line(engine *e, client *c, const char *line, size_t len)
{
    if (c->fd < 0) return false;
    struct iovec iov[2] = {{.iov_base = (void *)(uintptr_t)line, .iov_len = len}, {.iov_base = (void *)(uintptr_t) "\n", .iov_len = 1}};
    struct msghdr msg = {.msg_iov = iov, .msg_iovlen = 2};
    ssize_t n = sendmsg(c->fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (n == (ssize_t)(len + 1)) return true;
    drop_client(e, c);
    return false;
}

static void reply(engine *e, client *c, const char *what, bool ok, const char *msg)
{
    static char out[REPLY_SIZE];
    tb_buf b;
    tb_status st;
    fill_status(e, &st);
    tb_buf_init(&b, out, sizeof out);
    tb_status_json(&st, "re", what, ok, msg, &b);
    if (b.overflow) {
        tb_buf_init(&b, out, sizeof out);
        tb_buf_addf(&b, "{\"re\":\"%s\",\"ok\":false,\"msg\":\"the answer does not fit\"}", what);
    }
    send_line(e, c, out, b.len);
}

static void linger_update(engine *e);

/* tell the watchers, when what we would say changed (or always, for a message) */
static void announce(engine *e, const char *msg)
{
    static char out[REPLY_SIZE];
    tb_buf b;
    tb_status st;
    fill_status(e, &st);
    st.seconds = 0.0; /* the level lines carry the running time: a state event is for changes */
    tb_buf_init(&b, out, sizeof out);
    tb_status_json(&st, "ev", "state", true, msg ? msg : "", &b);
    if (b.overflow) return;
    if (!(msg && *msg) && strcmp(out, e->sent_state) == 0) return;
    if (!(msg && *msg)) memcpy(e->sent_state, out, b.len + 1);
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (e->clients[i].fd >= 0 && e->clients[i].watch) send_line(e, &e->clients[i], out, b.len);
    linger_update(e);
}

/* ---------------------------------------------------------------- the graph */

static int node_index(const engine *e, uint32_t id)
{
    for (int i = 0; i < e->nnodes; i++)
        if (e->nodes[i].id == id) return i;
    return -1;
}

static void route_later(engine *e)
{
    pw_loop_signal_event(e->loop, e->route_ev);
}

/* a link the server did not want or took away is not asked for again at once: whatever it is that refuses
 * would do so again, as fast as we can ask */
static void hold_off(engine *e, uint32_t out_port, uint32_t in_port, uint64_t ms)
{
    int slot = 0;
    for (int i = 0; i < TB_MAX_WANT; i++) {
        if (e->bad[i].out_port == out_port && e->bad[i].in_port == in_port) {
            slot = i;
            break;
        }
        if (e->bad[i].until < e->bad[slot].until) slot = i; /* else the one that is over, or over soonest */
    }
    e->bad[slot] = (badlink){out_port, in_port, now_ns() / UINT64_C(1000000) + ms};
}

static void on_link_removed(void *data)
{
    ownlink *l = data;
    hold_off(l->e, l->out_port, l->in_port, 1000);
    l->dead = true;
    route_later(l->e);
}

static void on_link_error(void *data, int seq, int res, const char *message)
{
    ownlink *l = data;
    engine *e = l->e;
    (void)seq;
    logf_("a link was refused (%u -> %u): %s", l->out_port, l->in_port, message ? message : spa_strerror(res));
    hold_off(e, l->out_port, l->in_port, 3000);
    l->dead = true;
    route_later(e);
}

static const struct pw_proxy_events link_events = {
    PW_VERSION_PROXY_EVENTS,
    .removed = on_link_removed,
    .error = on_link_error,
};

static void unlink_own(engine *e, int i)
{
    ownlink *l = e->own[i];
    spa_hook_remove(&l->listener);
    pw_proxy_destroy(l->proxy);
    free(l);
    e->own[i] = e->own[--e->nown];
}

static bool is_bad(const engine *e, uint32_t out_port, uint32_t in_port, uint64_t now_ms)
{
    for (int i = 0; i < TB_MAX_WANT; i++)
        if (e->bad[i].until > now_ms && e->bad[i].out_port == out_port && e->bad[i].in_port == in_port) return true;
    return false;
}

static void make_link(engine *e, const tb_want *w)
{
    if (e->nown >= TB_MAX_WANT) return;
    ownlink *l = calloc(1, sizeof *l);
    if (!l) return;
    struct pw_properties *props = pw_properties_new(PW_KEY_OBJECT_LINGER, "false", NULL);
    if (!props) {
        free(l);
        return;
    }
    pw_properties_setf(props, PW_KEY_LINK_OUTPUT_PORT, "%u", w->out_port);
    pw_properties_setf(props, PW_KEY_LINK_INPUT_PORT, "%u", w->in_port);
    if (w->passive) pw_properties_set(props, PW_KEY_LINK_PASSIVE, "true");
    l->proxy = pw_core_create_object(e->core, "link-factory", PW_TYPE_INTERFACE_Link, PW_VERSION_LINK, &props->dict, 0);
    pw_properties_free(props);
    if (!l->proxy) {
        free(l);
        return;
    }
    l->e = e;
    l->out_port = w->out_port;
    l->in_port = w->in_port;
    pw_proxy_add_listener(l->proxy, &l->listener, &link_events, l);
    e->own[e->nown++] = l;
}

static void on_wake_process(void *data)
{
    wakestream *w = data;
    struct pw_buffer *b;
    while ((b = pw_stream_dequeue_buffer(w->stream)) != NULL) pw_stream_queue_buffer(w->stream, b);
}

/* an errored stream cannot be destroyed from its own callback: it is flagged, and wake_update closes it */
static void on_wake_state(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error)
{
    (void)old;
    (void)error;
    wakestream *w = data;
    if (state == PW_STREAM_STATE_ERROR) w->broken = true;
}

static const struct pw_stream_events wake_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_wake_state,
    .process = on_wake_process,
};

static void wake_close(engine *e)
{
    if (!e->wake.stream) return;
    spa_hook_remove(&e->wake.listener);
    pw_stream_destroy(e->wake.stream);
    e->wake.stream = NULL;
    e->wake.target[0] = '\0';
    e->wake.broken = false;
}

/* a stream that could not be opened or errored: the same microphone is left alone for a while, so the log
 * is not filled at every graph change */
static void wake_failed(engine *e, const char *target)
{
    tb_copy(e->wake.failed, sizeof e->wake.failed, target);
    e->wake.retry_at = now_ns() / UINT64_C(1000000) + 10000;
}

static void wake_open(engine *e, const char *target)
{
    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Production",
        PW_KEY_MEDIA_CLASS, "Stream/Input/Audio", PW_KEY_NODE_NAME, "tapebox-mic-wake",
        PW_KEY_NODE_DESCRIPTION, "Tapebox (keeps the headset microphone on)", PW_KEY_APP_NAME, "tapebox",
        PW_KEY_TARGET_OBJECT, target, "tapebox.ignore", "true",
        /* never fall back to another microphone (the built-in one would be held open for nothing) */
        PW_KEY_NODE_DONT_RECONNECT, "true", "node.dont-fallback", "true", NULL);
    if (!props) return;
    e->wake.stream = pw_stream_new(e->core, "tapebox-mic-wake", props);
    if (!e->wake.stream) {
        wake_failed(e, target);
        return;
    }
    pw_stream_add_listener(e->wake.stream, &e->wake.listener, &wake_events, &e->wake);
    uint8_t buf[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    /* one channel at any rate: whatever the headset gives, converted as little as can be */
    struct spa_audio_info_raw info = {.format = SPA_AUDIO_FORMAT_F32, .channels = 1, .position = {SPA_AUDIO_CHANNEL_MONO}};
    const struct spa_pod *params[1] = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info)};
    enum pw_stream_flags flags = PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS;
    if (!params[0] || pw_stream_connect(e->wake.stream, PW_DIRECTION_INPUT, PW_ID_ANY, flags, params, 1) < 0) {
        logf_("cannot open the headset microphone stream");
        wake_close(e);
        wake_failed(e, target);
        return;
    }
    tb_copy(e->wake.target, sizeof e->wake.target, target);
}

/* the wake stream follows the plan: open on the plugged headset microphone, closed otherwise (the session
 * manager puts the headset back in its music profile a while after) */
static void wake_update(engine *e)
{
    const char *want = e->plan.wake ? e->plan.mic_name : "";
    if (e->wake.stream && e->wake.broken) {
        char gone[128];
        tb_copy(gone, sizeof gone, e->wake.target);
        wake_close(e);
        wake_failed(e, gone);
    }
    if (e->wake.stream && strcmp(e->wake.target, want) == 0) return;
    wake_close(e);
    if (!*want) return;
    if (strcmp(e->wake.failed, want) == 0 && now_ns() / UINT64_C(1000000) < e->wake.retry_at) return;
    wake_open(e, want);
}

/* the plan from the graph as it is now, then the links it asks for */
static void reroute(engine *e)
{
    for (int i = e->nown - 1; i >= 0; i--)
        if (e->own[i]->dead) unlink_own(e, i);

    tb_graph g = {.nodes = e->nodes, .nnodes = e->nnodes, .ports = e->ports, .nports = e->nports, .links = e->links,
                  .nlinks = e->nlinks, .default_source = e->default_source};
    uint32_t self = e->filter ? pw_filter_get_node_id(e->filter) : SPA_ID_INVALID;
    g.self = self == SPA_ID_INVALID ? 0 : self;
    if (g.self) {
        for (int i = 0; i < e->nports; i++) {
            const tb_port *p = &e->ports[i];
            if (p->node != g.self || p->output) continue;
            for (int ch = 0; ch < TB_NCH; ch++) {
                char name[40];
                snprintf(name, sizeof name, "%s_FL", tb_channel_name(ch));
                if (strcmp(p->name, name) == 0) g.in_port[ch][0] = p->id;
                snprintf(name, sizeof name, "%s_FR", tb_channel_name(ch));
                if (strcmp(p->name, name) == 0) g.in_port[ch][1] = p->id;
            }
        }
    }
    tb_route(&g, &e->set, plug_mode(e), &e->plan);
    if (e->overflowed) e->plan.truncated = true;

    tb_pair have[TB_MAX_WANT];
    int make[TB_MAX_WANT], drop[TB_MAX_WANT], nmake = 0, ndrop = 0;
    for (int i = 0; i < e->nown; i++) have[i] = (tb_pair){e->own[i]->out_port, e->own[i]->in_port};
    tb_route_diff(e->plan.want, e->plan.nwant, have, e->nown, make, &nmake, drop, &ndrop);
    for (int i = ndrop - 1; i >= 0; i--) unlink_own(e, drop[i]); /* from the end: unlinking moves the last one in */
    uint64_t now_ms = now_ns() / UINT64_C(1000000);
    for (int i = 0; i < nmake; i++) {
        const tb_want *w = &e->plan.want[make[i]];
        if (!is_bad(e, w->out_port, w->in_port, now_ms)) make_link(e, w);
    }
    wake_update(e);
    announce(e, NULL);
    linger_update(e);
}

static void on_route_event(void *data, uint64_t count)
{
    (void)count;
    reroute(data);
}

static const char *prop(const struct spa_dict *d, const char *key)
{
    const char *v = d ? spa_dict_lookup(d, key) : NULL;
    return v ? v : "";
}

static void on_node_info(void *data, const struct pw_node_info *info)
{
    nodewatch *nw = data;
    engine *e = nw->e;
    int i = node_index(e, nw->id);
    if (i < 0 || !info || !info->props) return;
    if (e->nodes[i].known && !(info->change_mask & PW_NODE_CHANGE_MASK_PROPS)) return;
    tb_node *n = &e->nodes[i];
    const struct spa_dict *d = info->props;
    if (n->kind == TB_NODE_SOURCE) { /* a microphone: only whether it is a Bluetooth headset's */
        bool bt = spa_atob(prop(d, "bluez5.loopback"));
        if (bt != n->bt_loop) route_later(e);
        n->bt_loop = bt;
        return;
    }
    tb_copy(n->app_name, sizeof n->app_name, prop(d, PW_KEY_APP_NAME));
    tb_copy(n->binary, sizeof n->binary, prop(d, PW_KEY_APP_PROCESS_BINARY));
    tb_copy(n->portal, sizeof n->portal, prop(d, "pipewire.access.portal.app_id"));
    n->pid = strtoll(prop(d, PW_KEY_APP_PROCESS_ID), NULL, 10);
    n->loop = prop(d, PW_KEY_NODE_LINK_GROUP)[0] != '\0';
    n->meter = spa_atob(prop(d, PW_KEY_STREAM_MONITOR));
    n->hidden = spa_atob(prop(d, "tapebox.ignore"));
    n->passive = spa_atob(prop(d, PW_KEY_NODE_PASSIVE)) || strcmp(prop(d, PW_KEY_NODE_PASSIVE), "in") == 0;
    n->hint[0] = '\0';
    if (n->pid > 0 && !n->portal[0] && tb_generic_app_name(n->app_name)) {
        char path[64], args[4096];
        snprintf(path, sizeof path, "/proc/%lld/cmdline", n->pid);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            ssize_t got = read(fd, args, sizeof args);
            close(fd);
            if (got > 0) tb_hint_from_cmdline(args, (size_t)got, n->hint, sizeof n->hint);
        }
    }
    n->known = true;
    route_later(e);
}

static const struct pw_node_events node_events = {
    PW_VERSION_NODE_EVENTS,
    .info = on_node_info,
};

static void on_metadata_destroyed(engine *e)
{
    if (!e->metadata) return;
    spa_hook_remove(&e->metadata_l);
    pw_proxy_destroy((struct pw_proxy *)e->metadata);
    e->metadata = NULL;
    e->metadata_id = 0;
}

static int on_metadata_property(void *data, uint32_t subject, const char *key, const char *type, const char *value)
{
    engine *e = data;
    (void)subject;
    (void)type;
    if (key && strcmp(key, "default.audio.source") != 0) return 0;
    char name[128] = "";
    if (key && value) tb_json_str(value, "name", name, sizeof name);
    if (strcmp(name, e->default_source) != 0) {
        tb_copy(e->default_source, sizeof e->default_source, name);
        route_later(e);
    }
    return 0;
}

static const struct pw_metadata_events metadata_events = {
    PW_VERSION_METADATA_EVENTS,
    .property = on_metadata_property,
};

/* room for one more item in a table: the table (moved, maybe), or NULL when there is none to be had */
static void *grown(void *items, int *cap, int count, size_t size)
{
    if (count < *cap) return items;
    if (*cap >= MAX_OBJECTS) return NULL;
    int more = *cap > 0 ? *cap * 2 : 64;
    void *bigger = realloc(items, (size_t)more * size);
    if (bigger) *cap = more;
    return bigger;
}

static void on_global(void *data, uint32_t id, uint32_t permissions, const char *type, uint32_t version, const struct spa_dict *props)
{
    engine *e = data;
    (void)permissions;
    (void)version;
    if (!props) return;
    if (strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
        const char *cls = prop(props, PW_KEY_MEDIA_CLASS);
        enum tb_node_kind kind = TB_NODE_NONE;
        if (strcmp(cls, "Audio/Source") == 0 || strcmp(cls, "Audio/Source/Virtual") == 0 || strcmp(cls, "Audio/Duplex") == 0)
            kind = TB_NODE_SOURCE;
        else if (strcmp(cls, "Stream/Output/Audio") == 0)
            kind = TB_NODE_STREAM_OUT;
        else if (strcmp(cls, "Stream/Input/Audio") == 0)
            kind = TB_NODE_STREAM_IN;
        if (kind == TB_NODE_NONE) return;
        tb_node *nodes = grown(e->nodes, &e->cap_nodes, e->nnodes, sizeof *e->nodes);
        if (nodes) e->nodes = nodes;
        nodewatch **watch = grown(e->watch, &e->cap_watch, e->nnodes, sizeof *e->watch);
        if (watch) e->watch = watch;
        if (!nodes || !watch) {
            e->overflowed = true;
            return;
        }
        tb_node *n = &e->nodes[e->nnodes];
        memset(n, 0, sizeof *n);
        n->id = id;
        n->kind = kind;
        tb_copy(n->name, sizeof n->name, prop(props, PW_KEY_NODE_NAME));
        tb_copy(n->desc, sizeof n->desc, prop(props, PW_KEY_NODE_DESCRIPTION));
        tb_copy(n->app_name, sizeof n->app_name, prop(props, PW_KEY_APP_NAME));
        n->known = kind == TB_NODE_SOURCE;
        e->watch[e->nnodes] = NULL;
        { /* what program a stream belongs to, and whether a microphone is a Bluetooth headset's, are only in
           * the full properties */
            nodewatch *nw = calloc(1, sizeof *nw);
            struct pw_proxy *proxy = nw ? pw_registry_bind(e->registry, id, type, PW_VERSION_NODE, 0) : NULL;
            if (proxy) {
                nw->id = id;
                nw->e = e;
                nw->proxy = proxy;
                pw_node_add_listener((struct pw_node *)proxy, &nw->listener, &node_events, nw);
                e->watch[e->nnodes] = nw;
            } else {
                free(nw);
                n->known = true; /* better taken as a plain sound than left out */
            }
        }
        e->nnodes++;
    } else if (strcmp(type, PW_TYPE_INTERFACE_Port) == 0) {
        if (!strstr(prop(props, PW_KEY_FORMAT_DSP), "audio")) return;
        tb_port *ports = grown(e->ports, &e->cap_ports, e->nports, sizeof *e->ports);
        if (!ports) {
            e->overflowed = true;
            return;
        }
        e->ports = ports;
        tb_port *p = &e->ports[e->nports++];
        memset(p, 0, sizeof *p);
        p->id = id;
        p->node = (uint32_t)strtoul(prop(props, PW_KEY_NODE_ID), NULL, 10);
        p->output = strcmp(prop(props, PW_KEY_PORT_DIRECTION), "out") == 0;
        p->monitor = spa_atob(prop(props, PW_KEY_PORT_MONITOR));
        p->index = (uint32_t)strtoul(prop(props, PW_KEY_PORT_ID), NULL, 10);
        tb_copy(p->channel, sizeof p->channel, prop(props, PW_KEY_AUDIO_CHANNEL));
        tb_copy(p->name, sizeof p->name, prop(props, PW_KEY_PORT_NAME));
    } else if (strcmp(type, PW_TYPE_INTERFACE_Link) == 0) {
        tb_link *links = grown(e->links, &e->cap_links, e->nlinks, sizeof *e->links);
        if (!links) {
            e->overflowed = true;
            return;
        }
        e->links = links;
        tb_link *l = &e->links[e->nlinks++];
        l->id = id;
        l->out_node = (uint32_t)strtoul(prop(props, PW_KEY_LINK_OUTPUT_NODE), NULL, 10);
        l->out_port = (uint32_t)strtoul(prop(props, PW_KEY_LINK_OUTPUT_PORT), NULL, 10);
        l->in_node = (uint32_t)strtoul(prop(props, PW_KEY_LINK_INPUT_NODE), NULL, 10);
        l->in_port = (uint32_t)strtoul(prop(props, PW_KEY_LINK_INPUT_PORT), NULL, 10);
    } else if (strcmp(type, PW_TYPE_INTERFACE_Metadata) == 0) {
        if (e->metadata || strcmp(prop(props, PW_KEY_METADATA_NAME), "default") != 0) return;
        e->metadata = pw_registry_bind(e->registry, id, type, PW_VERSION_METADATA, 0);
        if (!e->metadata) return;
        e->metadata_id = id;
        pw_metadata_add_listener(e->metadata, &e->metadata_l, &metadata_events, e);
        return;
    } else {
        return;
    }
    route_later(e);
}

static void on_global_remove(void *data, uint32_t id)
{
    engine *e = data;
    if (e->metadata && id == e->metadata_id) {
        on_metadata_destroyed(e);
        e->default_source[0] = '\0';
        route_later(e);
        return;
    }
    int i = node_index(e, id);
    if (i >= 0) {
        nodewatch *nw = e->watch[i];
        if (nw) {
            spa_hook_remove(&nw->listener);
            pw_proxy_destroy(nw->proxy);
            free(nw);
        }
        e->nodes[i] = e->nodes[e->nnodes - 1];
        e->watch[i] = e->watch[e->nnodes - 1];
        e->nnodes--;
        route_later(e);
        return;
    }
    for (i = 0; i < e->nports; i++) {
        if (e->ports[i].id != id) continue;
        e->ports[i] = e->ports[--e->nports];
        route_later(e);
        return;
    }
    for (i = 0; i < e->nlinks; i++) {
        if (e->links[i].id != id) continue;
        e->links[i] = e->links[--e->nlinks];
        route_later(e);
        return;
    }
}

static const struct pw_registry_events registry_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = on_global,
    .global_remove = on_global_remove,
};

/* ---------------------------------------------------------------- recording */

static bool file_taken(const char *path, void *ud)
{
    struct stat st;
    (void)ud;
    return lstat(path, &st) == 0;
}

/* is there a transcriber to follow the recording? TAPEBOX_SCRIBE, next to this program, or on PATH */
static bool executable(const char *path)
{
    struct stat st;
    return path[0] && stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

static bool scribe_present(void)
{
    const char *own = getenv("TAPEBOX_SCRIBE");
    if (own && own[0] == '/' && executable(own)) return true;
    char self[TB_PATH], path[TB_PATH + 32];
    ssize_t len = readlink("/proc/self/exe", self, sizeof self - 1);
    if (len > 0) {
        self[len] = '\0';
        char *slash = strrchr(self, '/');
        if (slash) {
            *slash = '\0';
            snprintf(path, sizeof path, "%s/tapebox-scribe", self);
            if (executable(path)) return true;
        }
    }
    const char *env = getenv("PATH");
    char dirs[4096];
    if (!env || !tb_copy(dirs, sizeof dirs, env)) return false;
    char *save = NULL;
    for (char *d = strtok_r(dirs, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
        snprintf(path, sizeof path, "%s/tapebox-scribe", d);
        if (d[0] == '/' && executable(path)) return true;
    }
    return false;
}

static bool live_files_there(const tb_live_files *f)
{
    struct stat st;
    const char *each[] = {f->mic, f->them, f->done, f->stopped, f->json};
    for (size_t i = 0; i < TB_LEN(each); i++)
        if (each[i][0] && lstat(each[i], &st) == 0) return true;
    const char *parted[] = {f->done, f->json};
    for (size_t i = 0; i < TB_LEN(parted); i++) {
        char part[TB_PATH + 8];
        if (parted[i][0] && snprintf(part, sizeof part, "%s.part", parted[i]) < (int)sizeof part && lstat(part, &st) == 0) return true;
    }
    return false;
}

/* the recording's live state, forgotten (its files are the follower's now, or gone) */
static void live_reset(engine *e)
{
    memset(&e->live, 0, sizeof e->live);
    e->live_on = false;
    e->follow_wanted = false;
    e->follower = 0;
    e->follower_start = 0;
}

/* A transcriber, on its own (a new session, no descriptor of ours, its output nowhere): it outlives this
 * engine, which leaves a few seconds after the recording. `tapebox ARGS...` (this program, which hands
 * over to tapebox-scribe in place: the PID is the transcriber's). Its PID, or 0.
 * A double fork, not posix_spawn: the transcriber must not be our child (nobody would reap it once the
 * engine is gone). The price: the fork copies the page tables while the real-time thread records (the
 * follower starts during the recording), once per recording, a fraction of a millisecond. */
static pid_t spawn_scribe(const char *const *args)
{
    char self[TB_PATH];
    const char *argv[16];
    size_t n = 0;
    argv[n++] = "tapebox";
    for (; args[n - 1]; n++) {
        if (n >= TB_LEN(argv) - 1) return 0; /* not cut short: a command line that does not fit is not run */
        argv[n] = args[n - 1];
    }
    argv[n] = NULL;
    ssize_t len = readlink("/proc/self/exe", self, sizeof self - 1);
    if (len <= 0) return 0;
    self[len] = '\0';
    int pipe_fd[2];
    if (pipe2(pipe_fd, O_CLOEXEC) != 0) return 0;
    pid_t child = fork();
    if (child < 0) {
        close(pipe_fd[0]);
        close(pipe_fd[1]);
        return 0;
    }
    if (child == 0) {
        /* in between: a second fork, so that nobody has to wait for the transcriber; it says the
         * transcriber's PID before it goes */
        pid_t grandchild = fork();
        if (grandchild != 0) {
            ssize_t wrote = write(pipe_fd[1], &grandchild, sizeof grandchild);
            _exit(wrote == (ssize_t)sizeof grandchild ? 0 : 1);
        }
        setsid();
        int null = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (null >= 0) {
            dup2(null, STDIN_FILENO);
            dup2(null, STDOUT_FILENO);
            dup2(null, STDERR_FILENO);
        }
        closefrom(3);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        signal(SIGPIPE, SIG_DFL); /* ignored here (the engine's sockets): a program expects the default */
        /* execv takes char *const[]: the strings are not written to */
        execv(self, (char *const *)(uintptr_t)argv);
        /* the program was replaced while this engine ran (an update): the new one, by name */
        execvp("tapebox", (char *const *)(uintptr_t)argv);
        _exit(127);
    }
    close(pipe_fd[1]);
    while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {
    }
    pid_t got = 0;
    ssize_t r;
    while ((r = read(pipe_fd[0], &got, sizeof got)) < 0 && errno == EINTR) {
    }
    close(pipe_fd[0]);
    return r == (ssize_t)sizeof got && got > 0 ? got : 0;
}

/* "Write down each recording", the classic way: once the recording is finished */
static void transcribe_later(const engine *e, const char *path)
{
    const char *args[] = {"transcribe", path, "--language", e->set.language, NULL};
    spawn_scribe(args);
}

/* The transcriber that follows this recording while it is made: started once the first sound is in the
 * tap files (a file thrown away before anything was written, a "fresh" rotation, never gets one). */
static void start_follower(engine *e)
{
    char pid[24];
    snprintf(pid, sizeof pid, "%ld", (long)getpid());
    const char *args[] = {"transcribe", "--follow", e->files.path, "--engine-pid", pid, "--language", e->set.language, NULL};
    pid_t got = spawn_scribe(args);
    char comm[64], state;
    unsigned long long start = 0;
    if (got <= 0 || !tb_proc_stat(got, comm, sizeof comm, &state, &start)) {
        /* none (or gone at once): the recording is written down at the end, as without a tap */
        logf_("cannot start the live transcriber: it writes the recording down at the end");
        e->follow_wanted = false;
        return;
    }
    e->follower = got;
    e->follower_start = start;
}

/* the follower's word that the recording is over: "ok SECONDS" (write it down) or "skip" (do not), put in
 * place whole (a .part renamed), after the recording file is closed */
static bool write_done(const engine *e, bool ok, double seconds)
{
    char part[TB_PATH + 8], line[64];
    if (snprintf(part, sizeof part, "%s.part", e->live.done) >= (int)sizeof part) return false;
    int len = ok ? snprintf(line, sizeof line, "ok %.2f\n", seconds) : snprintf(line, sizeof line, "skip\n");
    int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    bool wrote = len > 0 && write(fd, line, (size_t)len) == (ssize_t)len;
    if (close(fd) != 0) wrote = false;
    if (!wrote || rename(part, e->live.done) != 0) {
        unlink(part);
        return false;
    }
    return true;
}

static bool start_recording(engine *e, const char *name, char *msg, size_t msglen)
{
    if (e->state != TB_IDLE) {
        snprintf(msg, msglen, "already recording");
        return false;
    }
    int rate = atomic_load(&e->rt_rate);
    if (rate <= 0) rate = e->core_rate > 0 ? e->core_rate : 48000;
    enum tb_format format = e->set.format;
    const char *note = "";
    if (!tb_format_supported(format, rate)) {
        format = TB_FMT_FLAC;
        note = " (flac: the chosen format cannot be written at this rate)";
    }
    if (!tb_mkdirs(e->set.folder, 0755)) {
        snprintf(msg, msglen, "cannot make the folder %s: %s", e->set.folder, strerror(errno));
        return false;
    }
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    tb_file_plan plan;
    if (!tb_name_plan(e->set.folder, name, &tm, format, e->set.stems, file_taken, NULL, &plan)) {
        snprintf(msg, msglen, "cannot find a free file name in %s", e->set.folder);
        return false;
    }
    plan.rate = rate;
    /* "write down each recording" with a transcriber here: it follows the recording while it is made */
    char live_dir[TB_PATH];
    e->live_on = e->set.transcribe && scribe_present() && tb_live_dir(live_dir, sizeof live_dir, true) &&
                 tb_live_files_for(plan.path, &e->live);
    /* The live files are named after the recording alone: one of the same name from another folder, or a
     * name used again, would find the files of an earlier recording, maybe with its follower still at them
     * (the tap truncates). Those are left alone: this recording is written down at the end instead. */
    if (e->live_on && live_files_there(&e->live)) {
        logf_("live files for this name are still in %s: the transcriber writes this recording down at the end", live_dir);
        e->live_on = false;
    }
    if (!e->live_on) memset(&e->live, 0, sizeof e->live);
    tb_writer_set_tap(e->writer, e->live.mic, e->live.them);
    if (!tb_writer_start(e->writer, &plan, msg, msglen)) {
        tb_live_remove(&e->live); /* ours (none were there): whatever the failed start made */
        live_reset(e);
        return false;
    }
    if (e->live_on && !tb_writer_tapping(e->writer))
        logf_("cannot make the live copy for the transcriber in %s: it writes the recording down at the end", live_dir);
    e->follow_wanted = e->live_on && tb_writer_tapping(e->writer);
    e->follower = 0;
    e->follower_start = 0;
    e->files = plan;
    e->error[0] = '\0';
    e->last_dropped = 0;
    atomic_store(&e->rt_rate_changed, false);
    atomic_store(&e->rt_rec_rate, rate);
    atomic_fetch_add(&e->rt_epoch, 1);
    atomic_store(&e->rt_state, TB_RECORDING);
    e->state = TB_RECORDING;
    snprintf(msg, msglen, "recording to %s%s", plan.path, note);
    return true;
}

/* returns false when nothing was being recorded */
static bool stop_recording(engine *e, char *msg, size_t msglen)
{
    if (e->state == TB_IDLE) {
        snprintf(msg, msglen, "not recording");
        return false;
    }
    bool was_paused = e->state == TB_PAUSED;
    atomic_store(&e->rt_state, TB_IDLE);
    /* the block the real-time thread is in ends within a moment, and it must: two of us feeding the writer
     * would break the files. So this waits for as long as it takes. */
    while (atomic_load(&e->rt_busy)) {
        const struct timespec nap = {0, 200 * 1000};
        nanosleep(&nap, NULL);
    }
    /* from here on the real-time thread leaves the writer and its own recording state alone */
    const uint64_t most = (uint64_t)e->files.rate * UINT64_C(21600);
    uint64_t owed = e->rt_debt, now = now_ns();
    /* the node was not run lately: that silence is time too (not in a pause: its time is not the file's) */
    if (!was_paused && e->rt_have_last && now > e->rt_last_end + UINT64_C(100000000))
        owed += (now - e->rt_last_end) / UINT64_C(1000) * (uint64_t)e->files.rate / UINT64_C(1000000);
    if (owed > most) owed = most;
    for (int spin = 0; owed > 0 && spin < 20000; spin++) {
        uint32_t room = tb_writer_room(e->writer);
        uint32_t pay = owed < room ? (uint32_t)owed : room;
        if (pay == 0) {
            const struct timespec nap = {0, 2 * 1000 * 1000};
            nanosleep(&nap, NULL);
            continue;
        }
        tb_writer_push(e->writer, NULL, NULL, pay);
        owed -= pay;
    }
    e->rt_have_last = false;
    e->rt_debt = 0;
    double seconds = (double)tb_writer_pushed(e->writer) / (e->files.rate > 0 ? e->files.rate : 48000);
    e->last_dropped = tb_writer_dropped(e->writer);
    tb_writer_stop(e->writer);
    char err[256], clock[16];
    tb_writer_error(e->writer, err, sizeof err);
    tb_copy(e->last, sizeof e->last, e->files.path);
    e->state = TB_IDLE;
    tb_clock(seconds, clock, sizeof clock);
    if (err[0]) {
        snprintf(e->error, sizeof e->error, "%.250s", err);
        snprintf(msg, msglen, "stopped: %.200s (kept: %s, %s)", err, e->files.path, clock);
    } else {
        snprintf(msg, msglen, "saved %s (%s)", e->files.path, clock);
    }
    /* written down: what has sound in it, kept, and while that is still asked for */
    bool write_down = !err[0] && e->set.transcribe && seconds >= 1.0 && !e->rotating_fresh;
    /* who it is is the PID and its start time: not its name, which a wrapper or another transcriber
     * (TAPEBOX_SCRIBE) changes */
    if (e->follower > 0 && tb_proc_same(e->follower, e->follower_start)) {
        /* The follower ends the work: the full pass, or nothing, and it removes the live files. A word that
         * cannot be written (the folder removed by a cache cleaner, a full disk) is tried once more, the
         * folder made again; failing that, the follower is told to stop (it would wait for the word,
         * holding the transcription turn) and the recording is written down the classic way. A follower
         * that dies between the look above and its reading of .done is not caught: its live files wait
         * for the sweep, and the recording for a `tapebox transcribe`. */
        char dir[TB_PATH];
        bool told = write_done(e, write_down, seconds) ||
                    (tb_live_dir(dir, sizeof dir, true) && write_done(e, write_down, seconds));
        if (!told) {
            logf_("cannot tell the live transcriber that the recording ended (%s): %s", e->live.done, strerror(errno));
            if (tb_proc_same(e->follower, e->follower_start)) kill(e->follower, SIGTERM);
            if (write_down) transcribe_later(e, e->files.path);
        }
    } else {
        /* no follower (never started, or gone): the live files are nobody's. One that was told to stop
         * (.stopped) is not overruled by a pass of ours. */
        struct stat st;
        bool told_to_stop = e->live.stopped[0] && lstat(e->live.stopped, &st) == 0;
        tb_live_remove(&e->live);
        if (write_down && !told_to_stop) transcribe_later(e, e->files.path);
    }
    live_reset(e);
    return true;
}

/* the sound system changed its rate: the recording goes on in a new file */
static void rotate(engine *e)
{
    char msg[MSG_SIZE], name[240], last[TB_PATH];
    if (e->state == TB_IDLE) return;
    bool paused = e->state == TB_PAUSED;
    /* nothing written yet: the recording began before the sound system had said its rate (the key, with no
     * engine running). The same file again at the right rate, not an empty one and a "part 2". */
    bool fresh = tb_writer_pushed(e->writer) == 0;
    const tb_file_plan old = e->files;
    tb_copy(last, sizeof last, e->last);
    e->rotating_fresh = fresh; /* that file is about to go: nothing to write down */
    stop_recording(e, msg, sizeof msg);
    e->rotating_fresh = false;
    if (fresh) {
        unlink(old.path);
        for (int ch = 0; ch < TB_NCH; ch++)
            if (old.stem[ch][0]) unlink(old.stem[ch]);
        tb_copy(e->last, sizeof e->last, last);
        e->last_dropped = 0;
    } else {
        e->rec_part++;
    }
    if (e->rec_part > 1)
        snprintf(name, sizeof name, "%s part %d", e->rec_base, e->rec_part);
    else
        tb_copy(name, sizeof name, e->rec_base);
    if (start_recording(e, name, msg, sizeof msg)) {
        if (paused) {
            atomic_store(&e->rt_state, TB_PAUSED);
            e->state = TB_PAUSED;
        }
        announce(e, fresh ? NULL : "the sound system changed its rate: the recording goes on in a new file");
    } else {
        snprintf(e->error, sizeof e->error, "%.250s", msg);
        announce(e, msg);
    }
}

static void remember_base(engine *e)
{
    const char *slash = strrchr(e->files.path, '/');
    tb_copy(e->rec_base, sizeof e->rec_base, slash ? slash + 1 : e->files.path);
    char *dot = strrchr(e->rec_base, '.');
    if (dot) *dot = '\0';
    e->rec_part = 1;
}

/* ---------------------------------------------------------------- timers */

static void set_timer(engine *e, struct spa_source *src, long ms, bool repeat)
{
    struct timespec value = {ms / 1000, (ms % 1000) * 1000000L}, interval = {0, 0};
    if (repeat) interval = value;
    pw_loop_update_timer(e->loop, src, &value, &interval, false);
}

static void linger_update(engine *e)
{
    bool idle = e->nclients - e->nquiet == 0 && e->state == TB_IDLE;
    if (idle && !e->linger_armed) {
        set_timer(e, e->linger, e->linger_ms, false);
        e->linger_armed = true;
    } else if (!idle && e->linger_armed) {
        set_timer(e, e->linger, 0, false);
        e->linger_armed = false;
    }
}

static void stop_listening(engine *e);

static void on_linger(void *data, uint64_t expirations)
{
    engine *e = data;
    (void)expirations;
    e->linger_armed = false;
    if (e->nclients - e->nquiet != 0 || e->state != TB_IDLE) return;
    struct pollfd door = {.fd = e->listen_fd, .events = POLLIN};
    if (poll(&door, 1, 0) > 0) { /* somebody is at the door this very moment: they are let in, and we stay */
        linger_update(e);
        return;
    }
    /* from here on nobody gets in: who comes now finds no engine and starts a new one, instead of waiting
     * for an answer from one that is leaving */
    stop_listening(e);
    pw_main_loop_quit(e->main);
}

static void on_timer(void *data, uint64_t expirations)
{
    engine *e = data;
    (void)expirations;
    tb_levels lv;
    for (int ch = 0; ch < TB_NCH; ch++)
        for (int side = 0; side < 2; side++) lv.in[ch][side] = atomic_exchange(&e->rt_peak[ch][side], 0.0f);
    lv.out[0] = atomic_exchange(&e->rt_out[0], 0.0f);
    lv.out[1] = atomic_exchange(&e->rt_out[1], 0.0f);
    lv.reduction = atomic_exchange(&e->rt_reduction, 1.0f);
    lv.seconds = rec_seconds(e);
    if (e->watchers > 0) {
        char out[512];
        tb_buf b;
        tb_buf_init(&b, out, sizeof out);
        tb_levels_json(&lv, &b);
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (e->clients[i].fd >= 0 && e->clients[i].watch && !e->clients[i].quiet) send_line(e, &e->clients[i], out, b.len);
    }
    if (atomic_exchange(&e->rt_rate_changed, false)) rotate(e);
    if (e->state != TB_IDLE && e->follow_wanted && e->follower == 0 && tb_writer_pushed(e->writer) > 0) start_follower(e);
    if (e->state != TB_IDLE && tb_writer_dropped(e->writer) != e->last_dropped) {
        e->last_dropped = tb_writer_dropped(e->writer);
        announce(e, NULL);
    }
    /* a refused link is tried again once its pause is over */
    uint64_t now_ms = now_ns() / UINT64_C(1000000);
    for (int i = 0; i < TB_MAX_WANT; i++) {
        if (e->bad[i].until && e->bad[i].until <= now_ms) {
            e->bad[i].until = 0;
            route_later(e);
        }
    }
}

static void on_writer_failed(void *data, int fd, uint32_t mask)
{
    engine *e = data;
    uint64_t count;
    (void)mask;
    if (read(fd, &count, sizeof count) < 0) return;
    if (e->state == TB_IDLE) return;
    char msg[MSG_SIZE];
    stop_recording(e, msg, sizeof msg);
    logf_("%s", msg);
    reroute(e);
    announce(e, msg);
}

/* ---------------------------------------------------------------- requests */

static char *next_word(char **cursor)
{
    char *p = *cursor;
    while (*p == ' ') p++;
    if (!*p) return NULL;
    char *start = p;
    while (*p && *p != ' ') p++;
    if (*p) *p++ = '\0';
    *cursor = p;
    return start;
}

static void save_settings(engine *e)
{
    if (!tb_settings_save(&e->set, e->settings_path)) logf_("cannot save %s: %s", e->settings_path, strerror(errno));
}

static void handle(engine *e, client *c, char *line)
{
    char msg[MSG_SIZE] = "";
    char *cur = line;
    char *cmd = next_word(&cur);
    if (!cmd) return;
    while (*cur == ' ') cur++;
    if (strcmp(cmd, "status") == 0) {
        if (strcmp(cur, "text") == 0) {
            static char text[8192];
            tb_buf b;
            tb_status st;
            fill_status(e, &st);
            tb_buf_init(&b, text, sizeof text);
            tb_status_text(&st, &b);
            reply(e, c, cmd, true, text);
        } else {
            reply(e, c, cmd, true, "");
        }
    } else if (strcmp(cmd, "ping") == 0) {
        reply(e, c, cmd, true, "pong");
    } else if (strcmp(cmd, "watch") == 0) {
        char *arg = next_word(&cur);
        bool quiet = arg && strcmp(arg, "quiet") == 0;
        if (!c->watch) {
            c->watch = true;
            c->quiet = quiet;
            if (quiet) {
                e->nquiet++; /* a bar: it sees the states, it does not make the engine listen or stay */
                linger_update(e); /* it counted as a client since accept(): the engine may be leaving after all */
            } else {
                e->watchers++;
                reroute(e); /* somebody looks: plug the inputs in */
            }
        }
        reply(e, c, cmd, true, "");
    } else if (strcmp(cmd, "start") == 0 || (strcmp(cmd, "toggle") == 0 && e->state == TB_IDLE)) {
        bool ok = start_recording(e, cur, msg, sizeof msg);
        if (ok) remember_base(e);
        reroute(e);
        reply(e, c, cmd, ok, msg);
        if (ok) announce(e, msg);
    } else if (strcmp(cmd, "stop") == 0 || strcmp(cmd, "toggle") == 0) {
        bool ok = stop_recording(e, msg, sizeof msg);
        reroute(e);
        reply(e, c, cmd, ok, msg);
        if (ok) announce(e, msg);
    } else if (strcmp(cmd, "pause") == 0 || strcmp(cmd, "resume") == 0) {
        bool pause = cmd[0] == 'p';
        bool ok = e->state == (pause ? TB_RECORDING : TB_PAUSED);
        if (ok) {
            e->state = pause ? TB_PAUSED : TB_RECORDING;
            if (!pause) atomic_fetch_add(&e->rt_epoch, 1);
            atomic_store(&e->rt_state, (int)e->state);
            snprintf(msg, sizeof msg, pause ? "paused" : "recording again");
        } else {
            snprintf(msg, sizeof msg, pause ? "not recording" : "not paused");
        }
        reply(e, c, cmd, ok, msg);
        if (ok) announce(e, NULL);
    } else if (strcmp(cmd, "set") == 0) {
        char *key = next_word(&cur);
        while (*cur == ' ') cur++;
        const char *why = key ? tb_settings_set(&e->set, key, cur) : "usage: set NAME VALUE";
        if (!why) {
            apply_mixer(e);
            save_settings(e);
            reroute(e);
        }
        reply(e, c, cmd, why == NULL, why ? why : "");
        if (!why) announce(e, NULL);
    } else if (strcmp(cmd, "pin") == 0 || strcmp(cmd, "unpin") == 0) {
        bool ok = *cur && tb_list_set(e->set.call_apps, sizeof e->set.call_apps, cur, cmd[0] == 'p');
        if (ok) {
            save_settings(e);
            reroute(e);
        }
        reply(e, c, cmd, ok, ok ? "" : "usage: pin APP (an id from the list of apps)");
        if (ok) announce(e, NULL);
    } else if (strcmp(cmd, "quit") == 0) {
        if (e->state != TB_IDLE && strcmp(cur, "force") != 0) {
            reply(e, c, cmd, false, "a recording is running (stop it first)");
        } else {
            if (e->state != TB_IDLE) stop_recording(e, msg, sizeof msg);
            reply(e, c, cmd, true, msg);
            pw_main_loop_quit(e->main);
        }
    } else {
        reply(e, c, cmd, false, "unknown request");
    }
}

static void on_client(void *data, int fd, uint32_t mask)
{
    client *c = data;
    engine *e = c->e;
    if (mask & (SPA_IO_ERR | SPA_IO_HUP)) {
        drop_client(e, c);
        return;
    }
    ssize_t got = recv(fd, c->in + c->len, sizeof c->in - 1 - c->len, MSG_DONTWAIT);
    if (got == 0 || (got < 0 && errno != EAGAIN && errno != EINTR)) {
        drop_client(e, c);
        return;
    }
    if (got < 0) return;
    c->len += (size_t)got;
    c->in[c->len] = '\0';
    char *start = c->in, *nl;
    while (c->fd >= 0 && (nl = memchr(start, '\n', c->len - (size_t)(start - c->in))) != NULL) {
        *nl = '\0';
        if (nl > start && nl[-1] == '\r') nl[-1] = '\0';
        if (c->skip)
            c->skip = false; /* the end of a line that was too long: nothing of it is a request */
        else
            handle(e, c, start);
        start = nl + 1;
    }
    if (c->fd < 0) return; /* let go while answering */
    size_t rest = c->len - (size_t)(start - c->in);
    memmove(c->in, start, rest);
    c->len = rest;
    if (c->len >= sizeof c->in - 1) { /* a line longer than any request: dropped, all the way to its end */
        c->len = 0;
        if (!c->skip) {
            c->skip = true;
            reply(e, c, "", false, "that request is too long");
        }
    }
}

static void on_listen(void *data, int fd, uint32_t mask)
{
    engine *e = data;
    (void)mask;
    int cfd = accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (cfd < 0) return;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        client *c = &e->clients[i];
        if (c->fd >= 0) continue;
        c->len = 0;
        c->watch = false;
        c->quiet = false;
        c->skip = false;
        c->e = e;
        c->src = pw_loop_add_io(e->loop, cfd, SPA_IO_IN | SPA_IO_ERR | SPA_IO_HUP, false, on_client, c);
        if (!c->src) break; /* the slot keeps no descriptor: cfd is closed below */
        c->fd = cfd;
        e->nclients++;
        linger_update(e);
        return;
    }
    close(cfd); /* too many */
}

/* ---------------------------------------------------------------- start and end */

static void on_signal(void *data, int signo)
{
    engine *e = data;
    (void)signo;
    pw_main_loop_quit(e->main);
}

static void on_core_info(void *data, const struct pw_core_info *info)
{
    engine *e = data;
    if (!info || !info->props) return;
    int rate = atoi(prop(info->props, "default.clock.rate"));
    if (rate > 0) e->core_rate = rate;
}

static void on_core_error(void *data, uint32_t id, int seq, int res, const char *message)
{
    engine *e = data;
    (void)seq;
    if (id == PW_ID_CORE && res == -EPIPE) {
        logf_("the sound system went away: %s", message ? message : "");
        e->exit_code = 1;
        pw_main_loop_quit(e->main);
    }
}

static const struct pw_core_events core_events = {
    PW_VERSION_CORE_EVENTS,
    .info = on_core_info,
    .error = on_core_error,
};

static void on_filter_state(void *data, enum pw_filter_state old, enum pw_filter_state state, const char *error)
{
    engine *e = data;
    (void)old;
    if (state == PW_FILTER_STATE_ERROR) logf_("the recorder node failed: %s", error ? error : "?");
    if (state == PW_FILTER_STATE_PAUSED || state == PW_FILTER_STATE_STREAMING) route_later(e);
}

static const struct pw_filter_events filter_events = {
    PW_VERSION_FILTER_EVENTS,
    .state_changed = on_filter_state,
    .process = on_process,
};

/* the door closes (the lock is kept: we are still the engine until we are gone) */
static void stop_listening(engine *e)
{
    if (e->listen_src) pw_loop_destroy_source(e->loop, e->listen_src);
    e->listen_src = NULL;
    if (e->listen_fd >= 0) {
        close(e->listen_fd);
        unlink(e->sock_path);
    }
    e->listen_fd = -1;
}

static void close_socket(engine *e)
{
    stop_listening(e);
    if (e->lock_fd >= 0) close(e->lock_fd);
    e->lock_fd = -1;
}

/* 0: listening. 1: another engine already is. -1: cannot. */
static int open_socket(engine *e)
{
    char lock[TB_PATH + 16];
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (snprintf(e->sock_path, sizeof e->sock_path, "%s/engine.sock", e->run_dir) >= (int)sizeof addr.sun_path) {
        logf_("the socket path is too long: %s", e->sock_path);
        return -1;
    }
    tb_copy(addr.sun_path, sizeof addr.sun_path, e->sock_path);
    snprintf(lock, sizeof lock, "%s/engine.lock", e->run_dir);
    int lock_fd = open(lock, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock_fd < 0) return -1;
    /* Somebody holds the lock: an engine that answers (then we are not needed), or one on its way out, which
     * no longer listens (then we take over when it is gone, and whoever started us is served by us). */
    for (int tries = 0; flock(lock_fd, LOCK_EX | LOCK_NB) != 0; tries++) {
        int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        bool answers = probe >= 0 && connect(probe, (const struct sockaddr *)&addr, sizeof addr) == 0;
        if (probe >= 0) close(probe);
        if (answers || tries >= 80) {
            close(lock_fd);
            return 1;
        }
        const struct timespec nap = {0, 50 * 1000 * 1000};
        nanosleep(&nap, NULL);
    }
    unlink(e->sock_path); /* we hold the lock: whatever is there is a dead engine's */
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    mode_t old = umask(0177);
    int rc = fd < 0 ? -1 : bind(fd, (const struct sockaddr *)&addr, sizeof addr);
    umask(old);
    if (rc != 0 || listen(fd, 8) != 0) {
        logf_("cannot listen on %s: %s", e->sock_path, strerror(errno));
        if (fd >= 0) close(fd);
        close(lock_fd);
        return -1;
    }
    e->lock_fd = lock_fd;
    e->listen_fd = fd;
    return 0;
}

static bool make_filter(engine *e)
{
    struct pw_properties *props =
        pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Production",
                          PW_KEY_NODE_NAME, "tapebox", PW_KEY_NODE_DESCRIPTION, "Tapebox recorder", PW_KEY_APP_NAME, "tapebox",
                          PW_KEY_NODE_ALWAYS_PROCESS, "true", NULL);
    e->filter = pw_filter_new(e->core, "tapebox", props);
    if (!e->filter) return false;
    pw_filter_add_listener(e->filter, &e->filter_l, &filter_events, e);
    for (int ch = 0; ch < TB_NCH; ch++) {
        for (int side = 0; side < 2; side++) {
            char name[40];
            snprintf(name, sizeof name, "%s_%s", tb_channel_name(ch), side ? "FR" : "FL");
            e->port[ch][side] =
                pw_filter_add_port(e->filter, PW_DIRECTION_INPUT, PW_FILTER_PORT_FLAG_MAP_BUFFERS, sizeof(void *),
                                   pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float mono audio", PW_KEY_PORT_NAME, name,
                                                     PW_KEY_AUDIO_CHANNEL, side ? "FR" : "FL", NULL),
                                   NULL, 0);
            if (!e->port[ch][side]) return false;
        }
    }
    return pw_filter_connect(e->filter, PW_FILTER_FLAG_RT_PROCESS, NULL, 0) >= 0;
}

int tb_engine_main(void)
{
    static engine engine_storage; /* large (the graph tables, the sound buffers): not on the stack */
    engine *e = &engine_storage;
    e->lock_fd = e->listen_fd = -1;
    for (int i = 0; i < MAX_CLIENTS; i++) e->clients[i].fd = -1;
    signal(SIGPIPE, SIG_IGN);

    if (!tb_run_dir(e->run_dir, sizeof e->run_dir, true)) {
        logf_("cannot make the run directory");
        return 1;
    }
    int sock = open_socket(e);
    if (sock != 0) return sock > 0 ? 0 : 1; /* an engine is already there: nothing to do */
    tb_settings_defaults(&e->set, tb_home(), getenv("TAPEBOX_DIR"), getenv("TAPEBOX_IGNORE"));
    if (!tb_settings_path(e->settings_path, sizeof e->settings_path, true) || !tb_settings_load(&e->set, e->settings_path))
        logf_("cannot read the settings (%s): defaults are used", e->settings_path);
    tb_live_sweep(86400.0); /* what crashes left behind: a day old, nobody follows it any more */
    const char *linger = getenv("TAPEBOX_LINGER_MS");
    e->linger_ms = linger && atol(linger) > 0 ? atol(linger) : 5000;
    e->core_rate = 48000;
    atomic_store(&e->rt_reduction, 1.0f);
    tb_mixer_init(&e->mixer, 48000);
    apply_mixer(e);
    e->writer = tb_writer_new();
    if (!e->writer) {
        logf_("out of memory");
        close_socket(e);
        return 1;
    }

    pw_init(NULL, NULL);
    e->main = pw_main_loop_new(NULL);
    e->loop = e->main ? pw_main_loop_get_loop(e->main) : NULL;
    /* before anything makes a thread: the signals are taken through the loop, so every thread must block them */
    if (e->loop) {
        e->sig_int = pw_loop_add_signal(e->loop, SIGINT, on_signal, e);
        e->sig_term = pw_loop_add_signal(e->loop, SIGTERM, on_signal, e);
    }
    e->ctx = e->loop ? pw_context_new(e->loop, NULL, 0) : NULL;
    e->core = e->ctx ? pw_context_connect(e->ctx, NULL, 0) : NULL;
    if (!e->core) {
        logf_("cannot reach PipeWire: %s", strerror(errno));
        close_socket(e);
        return 3;
    }
    pw_core_add_listener(e->core, &e->core_l, &core_events, e);
    e->route_ev = pw_loop_add_event(e->loop, on_route_event, e);
    e->timer = pw_loop_add_timer(e->loop, on_timer, e);
    e->linger = pw_loop_add_timer(e->loop, on_linger, e);
    e->listen_src = pw_loop_add_io(e->loop, e->listen_fd, SPA_IO_IN, false, on_listen, e);
    e->fail_src = pw_loop_add_io(e->loop, tb_writer_fail_fd(e->writer), SPA_IO_IN, false, on_writer_failed, e);
    e->registry = pw_core_get_registry(e->core, PW_VERSION_REGISTRY, 0);
    if (!e->route_ev || !e->timer || !e->linger || !e->listen_src || !e->registry || !make_filter(e)) {
        logf_("cannot set up the recorder node");
        close_socket(e);
        return 1;
    }
    pw_registry_add_listener(e->registry, &e->registry_l, &registry_events, e);
    set_timer(e, e->timer, LEVELS_MS, true);
    linger_update(e);

    pw_main_loop_run(e->main);

    stop_listening(e); /* first: who comes while we pack up starts a new engine instead of waiting on this one */
    if (e->state != TB_IDLE) { /* asked to go while recording: the file is finished properly first */
        char msg[MSG_SIZE];
        stop_recording(e, msg, sizeof msg);
        logf_("%s", msg);
    }
    for (int i = 0; i < MAX_CLIENTS; i++) drop_client(e, &e->clients[i]);
    while (e->nown > 0) unlink_own(e, e->nown - 1);
    wake_close(e);
    for (int i = 0; i < e->nnodes; i++) {
        if (!e->watch[i]) continue;
        spa_hook_remove(&e->watch[i]->listener);
        pw_proxy_destroy(e->watch[i]->proxy);
        free(e->watch[i]);
    }
    free(e->nodes);
    free(e->watch);
    free(e->ports);
    free(e->links);
    on_metadata_destroyed(e);
    pw_filter_destroy(e->filter);
    pw_proxy_destroy((struct pw_proxy *)e->registry);
    pw_core_disconnect(e->core);
    pw_context_destroy(e->ctx);
    pw_main_loop_destroy(e->main);
    pw_deinit();
    tb_writer_free(e->writer);
    close_socket(e);
    return e->exit_code;
}
