/* tonegen: a stand-in for a microphone or an app in the end-to-end test. A PipeWire node with the name,
 * class and properties asked for, output ports that play sine tones, input ports that listen to nothing.
 *   tonegen --name N [--class C] [--prop KEY=VALUE]... [--out CHANNEL:HZ:AMPLITUDE]... [--in CHANNEL]...
 *           [--play CHANNEL:FILE]...
 * --play: an output port that plays the first channel of FILE (48 kHz, any format libsndfile reads) once from
 * the moment the node runs, then silence. The file is read whole before the loop starts: the real-time
 * callback only copies from memory.
 * Prints "ready" once the node is up; runs until it is killed. */
#include <math.h>
#include <pipewire/filter.h>
#include <pipewire/pipewire.h>
#include <signal.h>
#include <sndfile.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PORTS 8

struct tone {
    void *port;
    double hz, amp, phase;
    int out;
    float *pcm; /* --play: the samples, and how many of them were played */
    size_t frames, pos;
};

struct app {
    struct pw_main_loop *loop;
    struct pw_filter *filter;
    struct spa_hook listener;
    struct tone tones[MAX_PORTS];
    int ntones;
    int said;
};

static void on_process(void *data, struct spa_io_position *pos)
{
    struct app *a = data;
    if (!pos || pos->clock.rate.denom == 0) return;
    uint32_t n = (uint32_t)pos->clock.duration;
    double rate = (double)pos->clock.rate.denom;
    for (int i = 0; i < a->ntones; i++) {
        struct tone *t = &a->tones[i];
        float *buf = pw_filter_get_dsp_buffer(t->port, n);
        if (!buf || !t->out) continue;
        if (t->pcm) {
            for (uint32_t k = 0; k < n; k++) buf[k] = t->pos < t->frames ? t->pcm[t->pos++] : 0.0f;
            continue;
        }
        double step = 2.0 * M_PI * t->hz / rate;
        for (uint32_t k = 0; k < n; k++) {
            buf[k] = (float)(t->amp * sin(t->phase));
            t->phase += step;
        }
        t->phase = fmod(t->phase, 2.0 * M_PI);
    }
}

/* the first channel of PATH, whole, into t->pcm */
static int load(const char *path, struct tone *t)
{
    SF_INFO info = {0};
    SNDFILE *f = sf_open(path, SFM_READ, &info);
    if (!f) {
        fprintf(stderr, "tonegen: %s: %s\n", path, sf_strerror(NULL));
        return 1;
    }
    if (info.samplerate != 48000 || info.channels < 1 || info.frames <= 0) {
        fprintf(stderr, "tonegen: %s: not 48 kHz audio\n", path);
        sf_close(f);
        return 1;
    }
    float *all = malloc(sizeof(float) * (size_t)info.frames * (size_t)info.channels);
    t->pcm = malloc(sizeof(float) * (size_t)info.frames);
    if (!all || !t->pcm) {
        free(all);
        free(t->pcm);
        t->pcm = NULL;
        sf_close(f);
        return 1;
    }
    sf_count_t got = sf_readf_float(f, all, info.frames);
    for (sf_count_t i = 0; i < got; i++) t->pcm[i] = all[i * info.channels];
    t->frames = (size_t)got;
    free(all);
    sf_close(f);
    return 0;
}

static void on_state(void *data, enum pw_filter_state old, enum pw_filter_state state, const char *error)
{
    struct app *a = data;
    (void)old;
    (void)error;
    if (!a->said && (state == PW_FILTER_STATE_PAUSED || state == PW_FILTER_STATE_STREAMING)) {
        a->said = 1;
        puts("ready");
        fflush(stdout);
    }
}

static const struct pw_filter_events events = {
    PW_VERSION_FILTER_EVENTS,
    .state_changed = on_state,
    .process = on_process,
};

static void on_signal(void *data, int signo)
{
    struct app *a = data;
    (void)signo;
    pw_main_loop_quit(a->loop);
}

int main(int argc, char **argv)
{
    static struct app a;
    const char *name = "tonegen", *cls = NULL;
    pw_init(&argc, &argv);
    struct pw_properties *props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_NODE_ALWAYS_PROCESS, "true", NULL);
    char specs[MAX_PORTS][64];
    const char *plays[MAX_PORTS];
    int nspecs = 0, nplays = 0;
    for (int i = 1; i + 1 < argc; i += 2) {
        const char *k = argv[i], *v = argv[i + 1];
        if (strcmp(k, "--name") == 0) {
            name = v;
        } else if (strcmp(k, "--class") == 0) {
            cls = v;
        } else if (strcmp(k, "--prop") == 0) {
            const char *eq = strchr(v, '=');
            char key[96];
            if (!eq || (size_t)(eq - v) >= sizeof key) return 2;
            memcpy(key, v, (size_t)(eq - v));
            key[eq - v] = '\0';
            pw_properties_set(props, key, eq + 1);
        } else if ((strcmp(k, "--out") == 0 || strcmp(k, "--in") == 0) && nspecs < MAX_PORTS) {
            snprintf(specs[nspecs++], sizeof specs[0], "%c%s", k[2] == 'o' ? 'o' : 'i', v);
        } else if (strcmp(k, "--play") == 0 && nspecs < MAX_PORTS) {
            /* the file name may be long: kept apart from the short port specs */
            if (nplays >= MAX_PORTS || !strchr(v, ':')) return 2;
            plays[nplays] = v;
            snprintf(specs[nspecs++], sizeof specs[0], "p%d", nplays++);
        } else {
            return 2;
        }
    }
    pw_properties_set(props, PW_KEY_NODE_NAME, name);
    if (cls) pw_properties_set(props, PW_KEY_MEDIA_CLASS, cls);
    int source = cls && strncmp(cls, "Audio/Source", 12) == 0;

    a.loop = pw_main_loop_new(NULL);
    struct pw_loop *loop = pw_main_loop_get_loop(a.loop);
    pw_loop_add_signal(loop, SIGINT, on_signal, &a);
    pw_loop_add_signal(loop, SIGTERM, on_signal, &a);
    a.filter = pw_filter_new_simple(loop, name, props, &events, &a);
    if (!a.filter) return 1;
    for (int i = 0; i < nspecs; i++) {
        struct tone *t = &a.tones[a.ntones];
        char channel[16] = "", port_name[48];
        t->out = specs[i][0] != 'i';
        if (specs[i][0] == 'p') {
            const char *arg = plays[atoi(specs[i] + 1)], *colon = strchr(arg, ':');
            snprintf(channel, sizeof channel, "%.*s", (int)(colon - arg > 15 ? 15 : colon - arg), arg);
            if (load(colon + 1, t) != 0) return 1;
            snprintf(port_name, sizeof port_name, "%s_%s", source ? "capture" : "output", channel);
        } else if (t->out) {
            if (sscanf(specs[i] + 1, "%15[^:]:%lf:%lf", channel, &t->hz, &t->amp) != 3) return 2;
            snprintf(port_name, sizeof port_name, "%s_%s", source ? "capture" : "output", channel);
        } else {
            snprintf(channel, sizeof channel, "%.15s", specs[i] + 1);
            snprintf(port_name, sizeof port_name, "input_%s", channel);
        }
        t->port = pw_filter_add_port(a.filter, t->out ? PW_DIRECTION_OUTPUT : PW_DIRECTION_INPUT, PW_FILTER_PORT_FLAG_MAP_BUFFERS,
                                     sizeof(void *),
                                     pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float mono audio", PW_KEY_PORT_NAME, port_name,
                                                       PW_KEY_AUDIO_CHANNEL, channel, NULL),
                                     NULL, 0);
        if (!t->port) return 1;
        a.ntones++;
    }
    if (pw_filter_connect(a.filter, PW_FILTER_FLAG_RT_PROCESS, NULL, 0) < 0) return 1;
    pw_main_loop_run(a.loop);
    pw_filter_destroy(a.filter);
    pw_main_loop_destroy(a.loop);
    pw_deinit();
    return 0;
}
