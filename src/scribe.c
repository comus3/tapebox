/* tapebox-scribe: writes down what is said in a recording, and by whom. Nothing leaves the machine:
 * the speech is recognised here by Whisper (whisper.cpp, on the graphics card when one is free), the
 * silences are found by its Silero model, and the voices are told apart by a speaker model
 * (voice.h). Who speaks is known two ways: by the file the voice is in (a recording made with one
 * file per channel has the microphone and the call apart: you, and the people you called), and by the
 * sound of the voice inside one file (several people around one microphone, several in the call).
 * The result goes next to the recording: NAME.transcript.json and NAME.transcript.txt. See README.md. */
#include <errno.h>
#include <fcntl.h>
#include <ggml-backend.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <whisper.h>

#include "audio.h"
#include "cluster.h"
#include "conf.h"
#include "gaps.h"
#include "known.h"
#include "paths.h"
#include "scribe_int.h"
#include "transcript.h"
#include "util.h"
#ifdef TB_HAVE_VOICE
#include "voice.h"
#endif

#define BLOCK_SECONDS 1200.0 /* a long recording is gone through in blocks of this length... */
#define CUT_LOOKBACK 30.0    /* ...each ending in the quietest moment of its last seconds */
#define CUT_SPAN 0.4
#define STRETCH_GAP 0.25     /* speech with a shorter gap in it is one stretch */
#define SURE_SECONDS 1.2     /* a piece this long says who speaks; shorter ones follow */
#define WORD_REACH 1.5       /* a word nobody was heard at takes the voice heard this near */
#define MIN_RUN 3            /* fewer words than this between other voices: not a change of speaker */
#define LONG_GAP 1.0         /* a sentence the recogniser carried over a silence this long is cut there */
#define NUDGE 3              /* a cut moves up to this many words to land after a full stop or a comma */
#define LANGUAGE_SPEECH 8.0  /* seconds of speech that make a detected language one to keep */
#define STYLE_WORDS 30       /* this many words... */
#define STYLE_PER_STOP 60    /* ...with fewer than one full stop per so many: the recogniser forgot the punctuation */
#define GPU_SPARE (700u << 20) /* what the recogniser needs on the card besides the model */
#define MODEL_DEFAULT "large-v3-turbo"

static const char *const src_key[SRC_COUNT] = {"mic", "call", "other", "mix"};
static const char *const src_title[SRC_COUNT] = {"Microphone", "Call", "Other sounds", "Recording"};

volatile sig_atomic_t tbs_stop_asked;

/* Where the transcription stands, for a window to show (RUN_DIR/scribe.json: one JSON object, replaced
 * whole at each change): the one at work writes it, so a window sees transcriptions it did not start. */
static char status_path[TB_PATH + 32];
static bool have_turn; /* this one holds the lock: the status file is its to write */
static int turn_fd = -1; /* the lock's descriptor while it is held */

/* live: the two times of a followed recording are added (tbs_status_live) */
static void write_status(const char *recording, const char *state, int percent, const char *msg, bool live, double done,
                         double recorded)
{
    char json[3 * TB_PATH + 700], part[TB_PATH + 48];
    if (!status_path[0]) {
        char dir[TB_PATH];
        if (tb_run_dir(dir, sizeof dir, true)) snprintf(status_path, sizeof status_path, "%s/scribe.json", dir);
    }
    if (!status_path[0]) return;
    if (!have_turn) {
        /* not at work yet (a failure before its turn): it may only say so when nobody else is working */
        char lock[TB_PATH + 48];
        snprintf(lock, sizeof lock, "%s", status_path);
        char *slash = strrchr(lock, '/');
        if (!slash) return;
        snprintf(slash + 1, sizeof lock - (size_t)(slash + 1 - lock), "scribe.lock");
        int fd = open(lock, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) return;
        bool free_now = flock(fd, LOCK_EX | LOCK_NB) == 0;
        close(fd);
        if (!free_now) return;
    }
    tb_buf b;
    tb_buf_init(&b, json, sizeof json);
    tb_buf_addf(&b, "{\"pid\":%ld,\"recording\":", (long)getpid());
    tb_buf_json(&b, recording);
    tb_buf_add(&b, ",\"state\":");
    tb_buf_json(&b, state);
    tb_buf_addf(&b, ",\"percent\":%d,\"msg\":", percent);
    tb_buf_json(&b, msg ? msg : "");
    if (live) tb_buf_addf(&b, ",\"seconds_done\":%.2f,\"seconds_recorded\":%.2f", done, recorded);
    tb_buf_add(&b, "}\n");
    snprintf(part, sizeof part, "%s.%ld", status_path, (long)getpid());
    FILE *f = fopen(part, "w");
    if (!f) return;
    fputs(json, f);
    if (fclose(f) != 0 || rename(part, status_path) != 0) unlink(part);
}

void tbs_status(const char *recording, const char *state, int percent, const char *msg)
{
    write_status(recording, state, percent, msg, false, 0.0, 0.0);
}

void tbs_status_live(const char *recording, double seconds_done, double seconds_recorded, const char *msg)
{
    write_status(recording, "live", 0, msg, true, seconds_done, seconds_recorded);
}

static void on_signal(int sig)
{
    (void)sig;
    tbs_stop_asked = 1;
}

/* one line of JSON for whoever started us with --events */
static void event(const job *j, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void event(const job *j, const char *fmt, ...)
{
    if (!j->events) return;
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

int tbs_fail(const job *j, const char *fmt, ...)
{
    char msg[TB_PATH + 256], json[2 * TB_PATH + 600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "tapebox: %s\n", msg);
    if (j->recording) tbs_status(j->recording, "failed", 0, msg);
    tb_buf b;
    tb_buf_init(&b, json, sizeof json);
    tb_buf_json(&b, msg);
    event(j, "{\"ev\":\"error\",\"msg\":%s}", json);
    return 1;
}

void tbs_note(const job *j, const char *fmt, ...)
{
    char msg[TB_PATH + 256], json[2 * TB_PATH + 600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (!j->events) fprintf(stderr, "tapebox: %s\n", msg);
    tb_buf b;
    tb_buf_init(&b, json, sizeof json);
    tb_buf_json(&b, msg);
    event(j, "{\"ev\":\"note\",\"msg\":%s}", json);
}

/* ---- what the libraries say ------------------------------------------------------------------ */

static bool chatty;
static char last_error[400];

static void on_log(enum ggml_log_level level, const char *text, void *ud)
{
    (void)ud;
    if (chatty) fputs(text, stderr);
    if (level == GGML_LOG_LEVEL_ERROR) {
        tb_copy(last_error, sizeof last_error, text);
        size_t n = strlen(last_error);
        while (n > 0 && (last_error[n - 1] == '\n' || last_error[n - 1] == ' ')) last_error[--n] = '\0';
    }
}

/* ---- the files ------------------------------------------------------------------------------- */

static bool is_file(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* PATH without its extension ("a/b.flac" gives "a/b") */
static bool base_of(const char *path, char *out, size_t n)
{
    if (!tb_copy(out, n, path)) return false;
    char *slash = strrchr(out, '/'), *dot = strrchr(out, '.');
    if (dot && dot != out && (!slash || dot > slash + 1)) *dot = '\0';
    return true;
}

static bool ends_with(const char *text, const char *end)
{
    size_t n = strlen(text), m = strlen(end);
    return n >= m && strcmp(text + n - m, end) == 0;
}

/* the two files of a transcript, from the recording's path (or from the path of one of them) */
static bool result_paths(const char *path, char *json, char *text, size_t n)
{
    char base[TB_PATH];
    if (ends_with(path, ".transcript.json") || ends_with(path, ".transcript.txt")) {
        if (!base_of(path, base, sizeof base) || !base_of(base, base, sizeof base)) return false;
    } else if (!base_of(path, base, sizeof base)) {
        return false;
    }
    return snprintf(json, n, "%s.transcript.json", base) < (int)n && snprintf(text, n, "%s.transcript.txt", base) < (int)n;
}

/* The sources of a recording: its channel files when it has them ("NAME (Microphone).flac"...: who
 * speaks is then known by the file), else the recording itself. */
static void find_sources(job *j)
{
    char base[TB_PATH];
    j->nsrc = 0;
    if (base_of(j->recording, base, sizeof base)) {
        for (int ch = 0; ch < TB_NCH; ch++) {
            if (ch == TB_CH_OTHER && !j->other) continue;
            for (int f = 0; f < TB_FMT_COUNT; f++) {
                source *s = &j->src[j->nsrc];
                if (snprintf(s->path, sizeof s->path, "%s (%s).%s", base, tb_channel_title(ch),
                             tb_format_name((enum tb_format)f)) >= (int)sizeof s->path || !is_file(s->path))
                    continue;
                s->kind = ch == TB_CH_MIC ? SRC_MIC : ch == TB_CH_CALL ? SRC_CALL : SRC_OTHER;
                j->nsrc++;
                break;
            }
        }
    }
    /* the microphone or the call must be among them: the other sounds alone are not the recording */
    bool voices = false;
    for (int i = 0; i < j->nsrc; i++)
        if (j->src[i].kind != SRC_OTHER) voices = true;
    if (!voices) {
        j->nsrc = 1;
        j->src[0].kind = SRC_MIX;
        tb_copy(j->src[0].path, sizeof j->src[0].path, j->recording);
    }
}

/* where the models are: TAPEBOX_MODELS, else tapebox/models in the user's data directory */
static void models_dir(char *out, size_t n)
{
    const char *own = getenv("TAPEBOX_MODELS"), *data = getenv("XDG_DATA_HOME");
    if (own && own[0] == '/')
        snprintf(out, n, "%s", own);
    else if (data && data[0] == '/')
        snprintf(out, n, "%s/tapebox/models", data);
    else
        snprintf(out, n, "%s/.local/share/tapebox/models", tb_home());
}

bool tbs_find_models(job *j)
{
    static const char *const vads[] = {"ggml-silero-v6.2.0.bin", "ggml-silero-v5.1.2.bin"};
    char dir[TB_PATH];
    models_dir(dir, sizeof dir);
    if (strchr(j->model, '/')) {
        if (!tb_copy(j->model_path, sizeof j->model_path, j->model)) return false;
    } else if (snprintf(j->model_path, sizeof j->model_path, "%s/ggml-%s.bin", dir, j->model) >= (int)sizeof j->model_path) {
        return false;
    }
    /* "…/ggml-large-v3-turbo.bin" is known as "large-v3-turbo" */
    const char *name = strrchr(j->model_path, '/');
    name = name ? name + 1 : j->model_path;
    if (strncmp(name, "ggml-", 5) == 0) name += 5;
    tb_copy(j->model_name, sizeof j->model_name, name);
    char *dot = strrchr(j->model_name, '.');
    if (dot && dot != j->model_name) *dot = '\0';
    if (!is_file(j->model_path)) {
        tbs_fail(j, "the speech model is not there: %s (tapebox-models fetches the models)", j->model_path);
        return false;
    }
    j->vad_path[0] = '\0';
    for (size_t i = 0; i < TB_LEN(vads) && !j->vad_path[0]; i++) {
        char path[TB_PATH];
        if (snprintf(path, sizeof path, "%s/%s", dir, vads[i]) < (int)sizeof path && is_file(path))
            tb_copy(j->vad_path, sizeof j->vad_path, path);
    }
    if (!j->vad_path[0]) {
        tbs_fail(j, "the model that finds the silences is not there: %s/%s (tapebox-models fetches the models)", dir, vads[0]);
        return false;
    }
    if (snprintf(j->voice_path, sizeof j->voice_path, "%s/speaker-resnet34.onnx", dir) >= (int)sizeof j->voice_path)
        j->voice_path[0] = '\0';
    return true;
}

/* ---- one at a time --------------------------------------------------------------------------- */

/* Two transcriptions at once would fight for the graphics card: the second one waits. The lock is
 * let go when the program ends. False: asked to stop while waiting. */
/* at work: a follower is live from the start (its models load first: a window must not show the recording
 * being made as "writing down 0%" meanwhile) */
static void said_at_work(const job *j)
{
    if (j->follow) tbs_status_live(j->recording, 0.0, 0.0, NULL);
    else tbs_status(j->recording, "working", 0, NULL);
}

bool tbs_take_turn(const job *j)
{
    char dir[TB_PATH], path[TB_PATH + 32];
    if (!tb_run_dir(dir, sizeof dir, true)) return true;
    snprintf(path, sizeof path, "%s/scribe.lock", dir);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return true;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
        have_turn = true;
        turn_fd = fd;
        said_at_work(j);
        return true;
    }
    event(j, "{\"ev\":\"waiting\"}");
    if (!j->events) fprintf(stderr, "tapebox: another recording is being written down; waiting for it\n");
    while (flock(fd, LOCK_EX) != 0) {
        if (errno != EINTR || tbs_stop_asked) {
            close(fd);
            return false;
        }
    }
    have_turn = true;
    turn_fd = fd;
    if (!tbs_stop_asked) said_at_work(j);
    return !tbs_stop_asked;
}

void tbs_give_turn(void)
{
    if (turn_fd >= 0) close(turn_fd); /* the lock goes with the descriptor */
    turn_fd = -1;
    have_turn = false;
}

/* ---- the recogniser -------------------------------------------------------------------------- */

static bool is_card(ggml_backend_dev_t dev)
{
    enum ggml_backend_dev_type type = ggml_backend_dev_type(dev);
    return type == GGML_BACKEND_DEVICE_TYPE_GPU || type == GGML_BACKEND_DEVICE_TYPE_IGPU;
}

/* the first graphics card with room for the model: its number among the cards, -1 when there is none */
static int card_with_room(size_t need, bool any)
{
    int card = 0;
    for (size_t i = 0; i < ggml_backend_dev_count(); i++) {
        ggml_backend_dev_t dev = ggml_backend_dev_get(i);
        if (!is_card(dev)) continue;
        size_t spare = 0, total = 0;
        ggml_backend_dev_memory(dev, &spare, &total);
        if (any || spare >= need) return card;
        card++;
    }
    return -1;
}

/* the backends (CUDA, Vulkan, the processor's) are separate libraries on this system: nothing
 * computes until they are loaded; once (loading again would list them twice) */
static void load_backends(void)
{
    static bool loaded;
    whisper_log_set(on_log, NULL);
    if (loaded) return;
    ggml_backend_load_all();
    loaded = true;
}

/* what the model needs on a card: itself, and room to work */
static size_t card_need(const char *model_path)
{
    struct stat st;
    return (stat(model_path, &st) == 0 ? (size_t)st.st_size : 0) + GPU_SPARE;
}

bool tbs_card_has_room(const char *model_path)
{
    load_backends();
    return card_with_room(card_need(model_path), false) >= 0;
}

bool tbs_open_recogniser(job *j)
{
    size_t need = card_need(j->model_path);
    load_backends();
    int card = j->device == DEV_CPU ? -1 : card_with_room(need, j->device == DEV_GPU);
    if (j->device == DEV_GPU && card < 0) {
        tbs_fail(j, "no graphics card this program can compute on (the ggml backends found none)");
        return false;
    }
    struct whisper_context_params cp = whisper_context_default_params();
    cp.use_gpu = card >= 0;
    cp.gpu_device = card >= 0 ? card : 0;
    j->ctx = whisper_init_from_file_with_params(j->model_path, cp);
    if (!j->ctx && card >= 0 && j->device == DEV_AUTO) {
        cp.use_gpu = false;
        card = -1;
        j->ctx = whisper_init_from_file_with_params(j->model_path, cp);
    }
    if (!j->ctx) {
        tbs_fail(j, "the speech model cannot be loaded: %s%s%s", j->model_path, last_error[0] ? ": " : "", last_error);
        return false;
    }
    j->gpu = card >= 0;
    return true;
}

static void on_progress(struct whisper_context *ctx, struct whisper_state *state, int percent, void *ud)
{
    (void)ctx;
    (void)state;
    job *j = ud;
    if (j->follow) return; /* a followed recording says how far it is in seconds (tbs_status_live) */
    double done = j->before + j->block_at + j->block_len * (percent < 0 ? 0 : percent > 100 ? 100 : percent) / 100.0;
    int whole = j->total > 0.0 ? (int)(100.0 * done / j->total) : 0;
    if (whole > 99) whole = 99;
    if (whole <= j->shown) return;
    j->shown = whole;
    tbs_status(j->recording, "working", whole, NULL);
    event(j, "{\"ev\":\"progress\",\"source\":\"%s\",\"percent\":%d}", src_key[j->now->kind], whole);
    if (!j->events && isatty(STDERR_FILENO)) fprintf(stderr, "\r%s: %d%% ", src_title[j->now->kind], whole);
}

static bool on_abort(void *ud)
{
    (void)ud;
    return tbs_stop_asked != 0;
}

/* the sentences the recogniser just finished, for whoever watches */
static void on_segment(struct whisper_context *ctx, struct whisper_state *state, int fresh, void *ud)
{
    (void)state;
    const job *j = ud;
    if (!j->events) return;
    int n = whisper_full_n_segments(ctx);
    for (int i = n - fresh < 0 ? 0 : n - fresh; i < n; i++) {
        const char *text = whisper_full_get_segment_text(ctx, i);
        size_t size = 6 * strlen(text) + 3;
        char *json = malloc(size);
        if (!json) continue;
        tb_buf b;
        tb_buf_init(&b, json, size);
        tb_buf_json(&b, text);
        event(j, "{\"ev\":\"heard\",\"source\":\"%s\",\"start\":%.2f,\"text\":%s}", src_key[j->now->kind],
              j->block_at + (double)whisper_full_get_segment_t0(ctx, i) / 100.0, json);
        free(json);
    }
}

void tbs_free_heard(heard *h)
{
    for (size_t i = 0; i < h->nwords; i++) free(h->words[i].text);
    free(h->words);
    free(h->text);
    memset(h, 0, sizeof *h);
}

/* one more piece of text for the sentence: a new word when it starts with a space, else the rest of the last one */
static bool add_piece(heard *h, const char *piece, double start, double end)
{
    if (!piece[0]) return true;
    if (start < h->start) start = h->start;
    if (end > h->end) end = h->end;
    if (end < start) end = start;
    if (h->nwords > 0 && piece[0] != ' ') {
        word *w = &h->words[h->nwords - 1];
        size_t have = strlen(w->text), more = strlen(piece);
        char *grown = realloc(w->text, have + more + 1);
        if (!grown) return false;
        memcpy(grown + have, piece, more + 1);
        w->text = grown;
        if (end > w->end) w->end = end;
        return true;
    }
    if (h->nwords == h->cap) {
        size_t cap = h->cap ? h->cap * 2 : 16;
        word *grown = realloc(h->words, cap * sizeof *grown);
        if (!grown) return false;
        h->words = grown;
        h->cap = cap;
    }
    /* times never go back: a word starts no earlier than the one before it */
    if (h->nwords > 0 && start < h->words[h->nwords - 1].start) start = h->words[h->nwords - 1].start;
    if (end < start) end = start;
    char *text = strdup(piece);
    if (!text) return false;
    h->words[h->nwords++] = (word){.start = start, .end = end, .text = text};
    return true;
}

/* a stretch of time (seconds into the block) */
typedef tb_stretch stretch;

/* how a word ends: 2 a sentence (. ? ! and the like), 1 a clause (, ; :), 0 neither */
static int stop_after(const char *text)
{
    size_t n = strlen(text);
    while (n > 0 && (text[n - 1] == ' ' || text[n - 1] == '"' || text[n - 1] == ')')) n--;
    /* closing quotation marks « » and the like are no letters either */
    while (n >= 2 && (unsigned char)text[n - 2] == 0xc2 && (unsigned char)text[n - 1] == 0xbb) n -= 2;
    while (n > 0 && text[n - 1] == ' ') n--;
    if (n == 0) return 0;
    char c = text[n - 1];
    if (c == '.' || c == '?' || c == '!') return 2;
    if (n >= 3 && (unsigned char)text[n - 3] == 0xe2 && (unsigned char)text[n - 2] == 0x80 && (unsigned char)text[n - 1] == 0xa6)
        return 2; /* an ellipsis */
    if (n >= 3 && (unsigned char)text[n - 3] == 0xe3 && (unsigned char)text[n - 2] == 0x80 && (unsigned char)text[n - 1] == 0x82)
        return 2; /* the full stop of Chinese and Japanese */
    return c == ',' || c == ';' || c == ':' ? 1 : 0;
}

/* A cut before word `at` (a silence, a change of voice) is only known to a word or two, because the
 * recogniser's word times are rough; people stop at the end of a sentence. The cut moves to the
 * nearest end of sentence within NUDGE words (else the nearest comma), staying inside lo..hi. */
static size_t nudge(const word *words, size_t lo, size_t at, size_t hi)
{
    size_t best = at;
    int best_stop = 0;
    size_t best_far = 0;
    for (size_t k = at > NUDGE ? at - NUDGE : 0; k <= at + NUDGE; k++) {
        if (k <= lo || k >= hi) continue; /* a cut before k leaves words on both sides */
        int stop = stop_after(words[k - 1].text);
        size_t far = k > at ? k - at : at - k;
        if (stop > best_stop || (stop == best_stop && stop > 0 && far < best_far)) {
            best = k;
            best_stop = stop;
            best_far = far;
        }
    }
    return best;
}

static heard *new_heard(source *s)
{
    if (s->nsaid == s->said_cap) {
        size_t cap = s->said_cap ? s->said_cap * 2 : 128;
        heard *grown = realloc(s->said, cap * sizeof *grown);
        if (!grown) return NULL;
        s->said = grown;
        s->said_cap = cap;
    }
    heard *h = &s->said[s->nsaid++];
    memset(h, 0, sizeof *h);
    return h;
}

/* the words first..last-1 as one text */
static char *join_words(const word *words, size_t first, size_t last)
{
    size_t size = 1;
    for (size_t i = first; i < last; i++) size += strlen(words[i].text);
    char *text = malloc(size);
    if (!text) return NULL;
    size_t len = 0;
    for (size_t i = first; i < last; i++) {
        size_t n = strlen(words[i].text);
        memcpy(text + len, words[i].text, n);
        len += n;
    }
    text[len] = '\0';
    return text;
}

/* What the recogniser found in the block that starts `at` seconds into the source. The silences were
 * cut out before it listened, so one of its sentences can run across a long silence (somebody else
 * was speaking then): such a sentence is cut where the silence is, and each part gets the time it
 * was really said. islands: where somebody speaks, silences shorter than LONG_GAP filled in. */
static bool keep_sentences(job *j, source *s, double at, const stretch *islands, size_t nislands)
{
    whisper_token special = whisper_token_eot(j->ctx);
    int n = whisper_full_n_segments(j->ctx);
    for (int i = 0; i < n; i++) {
        heard whole = {0};
        whole.start = (double)whisper_full_get_segment_t0(j->ctx, i) / 100.0;
        whole.end = (double)whisper_full_get_segment_t1(j->ctx, i) / 100.0;
        if (whole.end < whole.start) whole.end = whole.start;
        int tokens = whisper_full_n_tokens(j->ctx, i);
        bool ok = true;
        for (int k = 0; k < tokens && ok; k++) {
            if (whisper_full_get_token_id(j->ctx, i, k) >= special) continue;
            ok = add_piece(&whole, whisper_full_get_token_text(j->ctx, i, k),
                           (double)whisper_full_get_token_t0(j->ctx, i, k) / 100.0,
                           (double)whisper_full_get_token_t1(j->ctx, i, k) / 100.0);
        }
        /* the island each word was said in: never an earlier one than the word before */
        size_t *island = ok && whole.nwords ? malloc(whole.nwords * sizeof *island) : NULL;
        size_t first = nislands, last = 0;
        for (size_t k = 0; k < nislands; k++) {
            if (islands[k].end <= whole.start || islands[k].start >= whole.end) continue;
            if (first == nislands) first = k;
            last = k;
        }
        if (!island || first >= last) {
            /* one island (or no words to cut between): the sentence as the recogniser gave it */
            free(island);
            heard *h = ok ? new_heard(s) : NULL;
            if (!h) {
                tbs_free_heard(&whole);
                return false;
            }
            *h = whole;
            h->text = strdup(whisper_full_get_segment_text(j->ctx, i));
            h->start += at;
            h->end += at;
            for (size_t k = 0; k < h->nwords; k++) {
                h->words[k].start += at;
                h->words[k].end += at;
            }
            if (!h->text) return false;
            continue;
        }
        for (size_t k = 0; k < whole.nwords; k++) {
            double mid = (whole.words[k].start + whole.words[k].end) / 2.0, best = 0.0;
            size_t in = first;
            for (size_t c = first; c <= last; c++) {
                double far = mid < islands[c].start ? islands[c].start - mid : mid > islands[c].end ? mid - islands[c].end : 0.0;
                if (c == first || far < best) {
                    best = far;
                    in = c;
                }
            }
            island[k] = k > 0 && island[k - 1] > in ? island[k - 1] : in;
        }
        /* the parts: where the island changes, moved to the nearest end of a sentence */
        for (size_t from = 0; from < whole.nwords && ok;) {
            size_t to = from + 1;
            while (to < whole.nwords && island[to] == island[from]) to++;
            size_t in = island[from];
            if (to < whole.nwords) {
                size_t next_end = to + 1;
                while (next_end < whole.nwords && island[next_end] == island[to]) next_end++;
                size_t moved = nudge(whole.words, from, to, next_end);
                for (size_t k = to; k < moved; k++) island[k] = in;
                for (size_t k = moved; k < to; k++) island[k] = island[to];
                to = moved;
            }
            heard *h = new_heard(s);
            char *text = h ? join_words(whole.words, from, to) : NULL;
            word *words = h ? malloc((to - from) * sizeof *words) : NULL;
            if (!h || !text || !words) {
                free(text);
                free(words);
                if (h) s->nsaid--;
                ok = false;
                break;
            }
            /* said inside its island, whatever the rough word times say */
            double a = islands[in].start > whole.start ? islands[in].start : whole.start;
            double b = islands[in].end < whole.end ? islands[in].end : whole.end;
            if (b < a) b = a;
            h->start = at + a;
            h->end = at + b;
            h->text = text;
            h->words = words;
            h->nwords = h->cap = to - from;
            for (size_t k = from; k < to; k++) {
                word *w = &words[k - from];
                *w = whole.words[k];
                whole.words[k].text = NULL; /* now the part's */
                if (w->start < a) w->start = a;
                if (w->start > b) w->start = b;
                if (w->end > b) w->end = b;
                if (w->end < w->start) w->end = w->start;
                w->start += at;
                w->end += at;
            }
            from = to;
        }
        free(island);
        tbs_free_heard(&whole);
        if (!ok) return false;
    }
    return true;
}

#ifdef TB_HAVE_VOICE
/* reads the voice of each piece of the stretch from..to (seconds into the block) */
static bool hear_stretch(job *j, source *s, const float *block, size_t n, double at, double from, double to)
{
    size_t max = (size_t)((to - from) / TB_SPAN_HOP) + 2;
    tb_span *cut = malloc(max * sizeof *cut);
    if (!cut) return false;
    size_t pieces = tb_spans_cut(from, to, cut, max);
    bool ok = true;
    for (size_t i = 0; i < pieces && ok && !tbs_stop_asked; i++) {
        size_t a = (size_t)(cut[i].start * TB_AUDIO_RATE), b = (size_t)(cut[i].end * TB_AUDIO_RATE);
        if (b > n) b = n;
        if (a >= b || b - a < TB_VOICE_MIN_SAMPLES) continue;
        if (s->nspans == s->spans_cap) {
            size_t cap = s->spans_cap ? s->spans_cap * 2 : 256;
            tb_span *spans = realloc(s->spans, cap * sizeof *spans);
            if (spans) s->spans = spans;
            float *voices = realloc(s->voices, cap * j->dim * sizeof *voices);
            if (voices) s->voices = voices;
            if (!spans || !voices) {
                ok = false;
                break;
            }
            s->spans_cap = cap;
        }
        char err[256];
        if (!tb_voice_embed(j->voice, block + a, b - a, 1, s->voices + s->nspans * j->dim, err, sizeof err)) {
            tbs_note(j, "%s: the voices are not told apart", err);
            j->voice_broken = true;
            break;
        }
        s->spans[s->nspans++] = (tb_span){.start = at + cut[i].start, .end = at + cut[i].end, .voice = -1};
    }
    free(cut);
    return ok;
}
#endif

/* where somebody speaks in the block the recogniser just went through (seconds into the block); the
 * caller frees the list */
static stretch *read_speech(job *j, size_t *count, double *seconds)
{
    int segments = whisper_full_n_vad_segments(j->ctx);
    stretch *list = malloc(((size_t)(segments > 0 ? segments : 0) + 1) * sizeof *list);
    *count = 0;
    *seconds = 0.0;
    if (!list) return NULL;
    for (int i = 0; i < segments; i++) {
        double a = (double)whisper_full_get_vad_segment_t0(j->ctx, i) / 100.0;
        double b = (double)whisper_full_get_vad_segment_t1(j->ctx, i) / 100.0;
        if (b <= a) continue;
        list[(*count)++] = (stretch){.start = a, .end = b};
        *seconds += b - a;
    }
    return list;
}

/* the same stretches with every silence shorter than `gap` filled in (in place); returns how many are left */
static size_t fill_gaps(stretch *list, size_t n, double gap)
{
    size_t kept = 0;
    for (size_t i = 0; i < n; i++) {
        if (kept > 0 && list[i].start - list[kept - 1].end < gap) {
            if (list[i].end > list[kept - 1].end) list[kept - 1].end = list[i].end;
            continue;
        }
        list[kept++] = list[i];
    }
    return kept;
}

/* are the voices of this source told apart by their sound, and into how many (0: as many as are heard)? */
static bool separates(const job *j, const source *s, int *want)
{
    *want = 0;
    if (j->voices == 0) return false;
    if (j->voices > 0 && (s->kind == SRC_MIC || s->kind == SRC_MIX)) {
        *want = j->voices;
        return j->voices > 1;
    }
    return true;
}

/* Whisper sometimes writes a whole passage in small letters without a single full stop (it has seen
 * subtitles like that). Showing it a few punctuated words of the language first brings the
 * punctuation back. Neutral words nobody would take for content; only for the languages listed. */
static const char *style_for(const char *language)
{
    static const char *const styles[][2] = {
        {"en", "Okay. So, let's get started. What do you think?"},
        {"fr", "D'accord. Alors, on commence. Qu'est-ce que tu en penses ?"},
        {"de", "Okay. Also, fangen wir an. Was meinst du?"},
        {"es", "Vale. Entonces, empecemos. ¿Qué te parece?"},
        {"it", "Va bene. Allora, cominciamo. Che ne pensi?"},
        {"pt", "Certo. Então, vamos começar. O que você acha?"},
        {"nl", "Oké. Dus, laten we beginnen. Wat denk jij?"},
    };
    for (size_t i = 0; i < TB_LEN(styles); i++)
        if (tb_streq(styles[i][0], language)) return styles[i][1];
    return NULL;
}

/* did the recogniser just write a passage without punctuation? */
static bool unpunctuated(struct whisper_context *ctx)
{
    size_t words = 0, stops = 0;
    int n = whisper_full_n_segments(ctx);
    for (int i = 0; i < n; i++) {
        bool in = false;
        for (const char *c = whisper_full_get_segment_text(ctx, i); *c; c++) {
            if (*c == '.' || *c == '?' || *c == '!') stops++;
            if (*c != ' ' && !in) words++;
            in = *c != ' ';
        }
    }
    return words >= STYLE_WORDS && stops * STYLE_PER_STOP < words;
}

/* the recogniser over one block; false: it failed or was stopped */
static bool recognise(job *j, const float *block, size_t n)
{
    struct whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_BEAM_SEARCH);
    p.n_threads = j->gpu ? (j->threads < 4 ? j->threads : 4) : j->threads;
    p.print_progress = false;
    p.print_realtime = false;
    p.print_timestamps = false;
    p.print_special = false;
    p.translate = false;
    p.no_context = true; /* nothing of a block carried to the next: a follower hands its context over */
    p.language = j->fixed[0] ? j->fixed : j->language;
    p.suppress_nst = true;     /* no "(music)", no notes: speech only */
    p.token_timestamps = true; /* each word's time: to cut at silences, and to give it to a voice */
    /* shown before every stretch it listens to: the style (see style_for) and the words to expect */
    snprintf(j->said_first, sizeof j->said_first, "%s%s%s", j->style ? j->style : "", j->style && j->prompt ? " " : "",
             j->prompt ? j->prompt : "");
    p.initial_prompt = j->said_first[0] ? j->said_first : NULL;
    p.carry_initial_prompt = j->said_first[0] != '\0';
    p.vad = true; /* silence is cut out first: Whisper invents sentences over it */
    p.vad_model_path = j->vad_path;
    p.vad_params = whisper_vad_default_params();
    p.progress_callback = on_progress;
    p.progress_callback_user_data = j;
    p.new_segment_callback = on_segment;
    p.new_segment_callback_user_data = j;
    p.abort_callback = on_abort;
    p.abort_callback_user_data = j;
    last_error[0] = '\0';
    if (whisper_full(j->ctx, p, block, (int)n) != 0) {
        if (!tbs_stop_asked) tbs_fail(j, "the recogniser failed%s%s", last_error[0] ? ": " : "", last_error);
        return false;
    }
    return !tbs_stop_asked;
}

/* The voices of the speech, then the sentences of what the recogniser found in the block that starts
 * `at` seconds into the source (spoken: where somebody speaks; it is filled in place). *islands: the
 * speech with the short silences filled in, for the caller to free. */
static bool absorb(job *j, source *s, const float *block, size_t n, double at, bool voices, stretch *spoken, size_t nspeech,
                   stretch **islands, size_t *nislands)
{
    bool ok = true;
#ifdef TB_HAVE_VOICE
    if (voices && !j->voice_broken) {
        /* each stretch of speech, read by the speaker model */
        size_t n_stretches = fill_gaps(spoken, nspeech, STRETCH_GAP);
        for (size_t i = 0; i < n_stretches && ok; i++) ok = hear_stretch(j, s, block, n, at, spoken[i].start, spoken[i].end);
        nspeech = n_stretches;
    }
#else
    (void)block;
    (void)n;
    (void)voices;
#endif
    if (!ok) return false;
    *islands = malloc((nspeech + 1) * sizeof **islands);
    if (!*islands) return false;
    for (size_t i = 0; i < nspeech; i++) (*islands)[i] = spoken[i];
    *nislands = fill_gaps(*islands, nspeech, LONG_GAP);
    return keep_sentences(j, s, at, *islands, *nislands);
}

static int by_start(const void *a, const void *b)
{
    double x = ((const stretch *)a)->start, y = ((const stretch *)b)->start;
    return x < y ? -1 : x > y;
}

static int said_by_start(const void *a, const void *b)
{
    double x = ((const heard *)a)->start, y = ((const heard *)b)->start;
    return x < y ? -1 : x > y;
}

/* Whisper can skip speech it was shown to be there (the voice detector found it) and say nothing about
 * it, most of all sparse, noisy speech after the style prompt (see style_for). Every stretch of
 * speech of TB_GAP_MIN seconds or more that no sentence of the block (s->said from `first` on) covers
 * is listened to again on its own, without the style (the words to expect stay), once: what it finds
 * goes in at the right time, its voices read as for the rest. Nothing that falls inside what was
 * covered is kept. */
static bool look_again(job *j, source *s, const float *block, size_t n, double at, size_t first, const stretch *islands,
                       size_t nislands, bool voices)
{
    size_t ncovered = s->nsaid - first;
    stretch *covered = malloc((ncovered + 1) * sizeof *covered);
    stretch *gaps = malloc((nislands + ncovered + 1) * sizeof *gaps);
    if (!covered || !gaps) {
        free(covered);
        free(gaps);
        tbs_fail(j, "out of memory");
        return false;
    }
    for (size_t i = 0; i < ncovered; i++)
        covered[i] = (stretch){.start = s->said[first + i].start - at, .end = s->said[first + i].end - at};
    qsort(covered, ncovered, sizeof *covered, by_start);
    size_t ngaps = tb_gaps_missed(islands, nislands, covered, ncovered, TB_GAP_MIN, gaps, nislands + ncovered + 1);
    bool ok = true, failed_already = false;
    const char *style = j->style;
    j->style = NULL;
    for (size_t g = 0; g < ngaps && ok && !tbs_stop_asked; g++) {
        size_t a = (size_t)(gaps[g].start * TB_AUDIO_RATE), b = (size_t)(gaps[g].end * TB_AUDIO_RATE);
        if (b > n) b = n;
        if (a >= b) continue;
        double from = (double)a / TB_AUDIO_RATE;
        j->block_at = at + from;
        j->block_len = (double)(b - a) / TB_AUDIO_RATE;
        event(j, "{\"ev\":\"again\",\"source\":\"%s\"}", src_key[s->kind]);
        if (!recognise(j, block + a, b - a)) {
            ok = false;
            failed_already = true;
            break;
        }
        double seen = 0.0;
        size_t nspoken = 0;
        stretch *spoken = read_speech(j, &nspoken, &seen);
        if (spoken && nspoken == 0) spoken[nspoken++] = (stretch){.start = 0.0, .end = j->block_len}; /* the detector found nothing in the piece: all of it */
        size_t before = s->nsaid;
        stretch *inner = NULL;
        size_t ninner = 0;
        ok = spoken != NULL && absorb(j, s, block + a, b - a, at + from, voices, spoken, nspoken, &inner, &ninner);
        free(spoken);
        free(inner);
        /* a sentence said in what was covered already is the same words twice */
        size_t kept = before;
        for (size_t i = before; i < s->nsaid; i++) {
            double mid = (s->said[i].start + s->said[i].end) / 2.0 - at;
            bool twice = false;
            for (size_t k = 0; k < ncovered && !twice; k++) twice = mid > covered[k].start && mid < covered[k].end;
            if (twice) tbs_free_heard(&s->said[i]);
            else s->said[kept++] = s->said[i];
        }
        s->nsaid = kept;
    }
    j->style = style;
    free(covered);
    free(gaps);
    if (ok && ngaps > 0) qsort(s->said + first, s->nsaid - first, sizeof *s->said, said_by_start);
    if (!ok && !tbs_stop_asked && !failed_already) tbs_fail(j, "out of memory");
    return ok;
}

/* One block of a source through the recogniser. */
bool tbs_transcribe_block(job *j, source *s, const float *block, size_t n, double at)
{
    int want = 0;
    bool voices = separates(j, s, &want);
#ifndef TB_HAVE_VOICE
    voices = false;
#else
    if (!j->voice) voices = false;
#endif
    j->block_at = at;
    j->block_len = (double)n / TB_AUDIO_RATE;
    if (!recognise(j, block, n)) return false;
    if (!j->style && unpunctuated(j->ctx)) {
        int heard_in = whisper_full_lang_id(j->ctx);
        j->style = heard_in >= 0 ? style_for(whisper_lang_str(heard_in)) : NULL;
        if (j->style) {
            /* once more, with the style shown first; it then stays for the rest of the recording */
            event(j, "{\"ev\":\"again\",\"source\":\"%s\"}", src_key[s->kind]);
            if (!recognise(j, block, n)) return false;
        }
    }
    double speech = 0.0;
    size_t nspeech = 0;
    stretch *spoken = read_speech(j, &nspeech, &speech);
    bool ok = spoken != NULL;
    s->speech += speech;
    size_t first = s->nsaid;
    size_t nislands = 0;
    stretch *islands = NULL;
    if (ok) ok = absorb(j, s, block, n, at, voices, spoken, nspeech, &islands, &nislands);
    free(spoken);
    if (!ok) {
        free(islands);
        if (!tbs_stop_asked) tbs_fail(j, "out of memory");
        return false;
    }
    /* the language of the recording: what was detected over enough speech holds for the rest of it */
    int lang = whisper_full_lang_id(j->ctx);
    const char *code = lang >= 0 ? whisper_lang_str(lang) : NULL;
    if (code && whisper_full_n_segments(j->ctx) > 0) {
        if (!j->detected[0]) tb_copy(j->detected, sizeof j->detected, code);
        if (!j->fixed[0] && speech >= LANGUAGE_SPEECH) tb_copy(j->fixed, sizeof j->fixed, code);
        if (!j->fixed[0] && j->follow) {
            /* live, the chunks are short (a few words before a pause): the speech of one language is
             * added up over them, and starts again from nothing when another one is heard */
            if (!tb_streq(j->run_lang, code)) {
                tb_copy(j->run_lang, sizeof j->run_lang, code);
                j->run_speech = 0.0;
            }
            j->run_speech += speech;
            if (j->run_speech >= LANGUAGE_SPEECH) tb_copy(j->fixed, sizeof j->fixed, code);
        }
    }
    /* the live follower's chunks are short and its words are redone by the final pass: no second look there */
    bool again = j->follow || look_again(j, s, block, n, at, first, islands, nislands, voices);
    free(islands);
    return again;
}

/* A whole source, block after block. */
static bool transcribe_source(job *j, source *s)
{
    size_t want = (size_t)(j->block * TB_AUDIO_RATE), lookback = (size_t)(CUT_LOOKBACK * TB_AUDIO_RATE);
    size_t span = (size_t)(CUT_SPAN * TB_AUDIO_RATE), have = 0;
    float *block = malloc(want * sizeof *block);
    char err[TB_PATH + 256];
    bool ok = block != NULL, ended = false;
    double at = 0.0;
    if (!ok) tbs_fail(j, "out of memory");
    j->now = s;
    while (ok && !(ended && have == 0)) {
        while (ok && !ended && have < want) {
            size_t got = 0;
            ok = tb_audio_read(s->audio, block + have, want - have, &got, err, sizeof err);
            if (!ok) tbs_fail(j, "%s", err);
            if (got < want - have) ended = true;
            have += got;
        }
        if (!ok || have == 0) break;
        size_t use = have;
        if (!ended) {
            /* not the last block: it ends where the sound is quietest, so that no word is cut in two */
            size_t cut = tb_audio_quietest(block, have, have > lookback ? have - lookback : have / 2, span);
            if (cut > 0 && cut < have) use = cut;
        }
        /* less than a tenth of a second is nothing to recognise */
        if (use >= TB_AUDIO_RATE / 10) ok = tbs_transcribe_block(j, s, block, use, at);
        memmove(block, block + use, (have - use) * sizeof *block);
        have -= use;
        at += (double)use / TB_AUDIO_RATE;
    }
    j->before += s->seconds;
    free(block);
    return ok && !tbs_stop_asked;
}

/* ---- who says what --------------------------------------------------------------------------- */

static void tell_voices_apart(job *j, source *s)
{
    int want = 0;
    s->count = 1;
    for (int v = 0; v < MAX_VOICES; v++) s->who[v] = -1;
    if (s->nspans == 0 || j->dim == 0 || j->voice_broken) return;
    float *weight = malloc(s->nspans * sizeof *weight);
    int *labels = calloc(s->nspans, sizeof *labels);
    float *middle = malloc(MAX_VOICES * j->dim * sizeof *middle);
    if (!weight || !labels || !middle) {
        free(weight);
        free(labels);
        free(middle);
        return;
    }
    for (size_t i = 0; i < s->nspans; i++) weight[i] = (float)(s->spans[i].end - s->spans[i].start);
    int count = 1;
    if (separates(j, s, &want) && s->nspans >= 2) {
        tb_cluster_opts o = TB_CLUSTER_DEFAULTS;
        o.want = want;
        o.sure = SURE_SECONDS;
        if (o.most > MAX_VOICES) o.most = MAX_VOICES;
        count = tb_cluster(s->voices, s->nspans, j->dim, weight, &o, labels);
        if (count < 1 || count > MAX_VOICES) {
            memset(labels, 0, s->nspans * sizeof *labels);
            count = 1;
        }
    }
    /* Whose voices are they? Two of them that are the same remembered person are one voice after all
     * (unless the number of voices was asked for). */
    for (;;) {
        int twin_a = -1, twin_b = -1;
        for (int v = 0; v < count; v++) {
            double held = tb_cluster_middle(s->voices, s->nspans, j->dim, weight, labels, v, middle + (size_t)v * j->dim);
            s->who[v] = held > 0.0 ? tb_known_match(&j->known, middle + (size_t)v * j->dim, j->dim, NULL) : -1;
            for (int u = 0; u < v && twin_a < 0; u++)
                if (s->who[v] >= 0 && s->who[u] == s->who[v]) {
                    twin_a = u;
                    twin_b = v;
                }
        }
        if (twin_a < 0 || want > 0) break;
        for (size_t i = 0; i < s->nspans; i++) {
            if (labels[i] == twin_b)
                labels[i] = twin_a;
            else if (labels[i] > twin_b)
                labels[i]--;
        }
        count--;
    }
    s->count = count;
    s->middle = middle;
    for (size_t i = 0; i < s->nspans; i++) s->spans[i].voice = labels[i];
    free(weight);
    free(labels);
    event(j, "{\"ev\":\"voices\",\"source\":\"%s\",\"count\":%d}", src_key[s->kind], s->count);
}

/* the speaker of a voice of a source in the transcript's table (-1: the table is full) */
static int speaker_of(const job *j, const source *s, int voice, tb_transcript *t)
{
    char id[sizeof t->speakers[0].id], name[sizeof t->speakers[0].name];
    bool many = s->count > 1;
    snprintf(id, sizeof id, "%s-%d", src_key[s->kind], voice + 1);
    if (s->kind == SRC_MIC && !many)
        snprintf(name, sizeof name, "%s", j->me);
    else if (s->kind == SRC_CALL && !many)
        snprintf(name, sizeof name, "Call");
    else if (s->kind == SRC_CALL)
        snprintf(name, sizeof name, "Call %d", voice + 1);
    else if (s->kind == SRC_OTHER && !many)
        snprintf(name, sizeof name, "Other sounds");
    else if (s->kind == SRC_OTHER)
        snprintf(name, sizeof name, "Other %d", voice + 1);
    else
        snprintf(name, sizeof name, "Speaker %d", voice + 1);
    int who = voice < MAX_VOICES ? s->who[voice] : -1;
    if (who >= 0) tb_copy(name, sizeof name, j->known.list[who].name);
    int at = tb_transcript_speaker(t, id, name, src_key[s->kind]);
    if (at >= 0 && !t->speakers[at].voice && s->middle && voice < s->count) {
        t->speakers[at].known = who >= 0;
        (void)tb_transcript_set_voice(t, at, s->middle + (size_t)voice * j->dim, j->dim);
    }
    return at;
}

/* the words first..last-1 of a sentence as one line of the transcript */
static bool add_words(tb_transcript *t, const heard *h, size_t first, size_t last, int speaker)
{
    char *text = join_words(h->words, first, last);
    if (!text) return false;
    (void)tb_transcript_add(t, h->words[first].start, h->words[last - 1].end, speaker, text);
    free(text);
    return true;
}

/* The sentences of a source become lines. With several voices in the source, each word goes to the
 * voice heard when it was said, and a sentence two people share is cut where the voice changes. */
static bool write_lines(const job *j, const source *s, tb_transcript *t)
{
    for (size_t i = 0; i < s->nsaid; i++) {
        const heard *h = &s->said[i];
        if (s->count < 2) {
            int speaker = speaker_of(j, s, 0, t);
            if (speaker < 0) return false;
            (void)tb_transcript_add(t, h->start, h->end, speaker, h->text);
            continue;
        }
        if (h->nwords == 0) {
            int voice = tb_span_voice(s->spans, s->nspans, (h->start + h->end) / 2.0, 1e9);
            int speaker = speaker_of(j, s, voice < 0 ? 0 : voice, t);
            if (speaker < 0) return false;
            (void)tb_transcript_add(t, h->start, h->end, speaker, h->text);
            continue;
        }
        int *voice = malloc(h->nwords * sizeof *voice);
        if (!voice) return false;
        bool known = false;
        for (size_t k = 0; k < h->nwords; k++) {
            voice[k] = tb_span_voice(s->spans, s->nspans, (h->words[k].start + h->words[k].end) / 2.0, WORD_REACH);
            if (voice[k] >= 0) known = true;
        }
        if (!known) {
            int nearest = tb_span_voice(s->spans, s->nspans, (h->start + h->end) / 2.0, 1e9);
            voice[0] = nearest < 0 ? 0 : nearest;
        }
        tb_voices_smooth(voice, h->nwords, MIN_RUN);
        bool ok = true;
        for (size_t first = 0; first < h->nwords && ok;) {
            size_t last = first + 1;
            while (last < h->nwords && voice[last] == voice[first]) last++;
            if (last < h->nwords) {
                /* the voice changes here, give or take a word: at the end of the sentence, if one is near */
                size_t next_end = last + 1;
                while (next_end < h->nwords && voice[next_end] == voice[last]) next_end++;
                size_t moved = nudge(h->words, first, last, next_end);
                for (size_t k = last; k < moved; k++) voice[k] = voice[first];
                for (size_t k = moved; k < last; k++) voice[k] = voice[last];
                last = moved;
            }
            int speaker = speaker_of(j, s, voice[first], t);
            ok = speaker >= 0 && add_words(t, h, first, last, speaker);
            first = last;
        }
        free(voice);
        if (!ok) return false;
    }
    return true;
}

/* the names somebody gave the speakers of an earlier transcript of this recording stay, when the
 * speakers are the same ones */
static void keep_names(tb_transcript *t, const char *json_path)
{
    tb_transcript old;
    char err[TB_PATH + 128];
    if (!is_file(json_path) || !tb_transcript_read_json(&old, json_path, err, sizeof err)) return;
    bool same = old.nspeakers == t->nspeakers;
    for (int i = 0; i < t->nspeakers && same; i++)
        same = tb_streq(old.speakers[i].id, t->speakers[i].id) && tb_streq(old.speakers[i].source, t->speakers[i].source);
    for (int i = 0; i < t->nspeakers && same; i++)
        if (!t->speakers[i].known && !old.speakers[i].known)
            tb_copy(t->speakers[i].name, sizeof t->speakers[i].name, old.speakers[i].name);
    tb_transcript_free(&old);
}

/* ---- the commands ---------------------------------------------------------------------------- */

static int usage_to(FILE *to)
{
    fputs("usage: tapebox transcribe RECORDING [options]     write down what is said, and by whom\n"
          "         --language auto|fr|en|...   the language spoken (auto: the one heard)\n"
          "         --model NAME|FILE           the Whisper model (" MODEL_DEFAULT ")\n"
          "         --voices auto|off|N         tell the voices inside one file apart: by ear (auto), not at\n"
          "                                     all, or N people at the microphone (the call stays auto)\n"
          "         --device auto|gpu|cpu       where to compute (auto: the graphics card when it has room)\n"
          "         --prompt TEXT               words to expect: names, jargon\n"
          "         --me NAME                   what the microphone's voice is called (Me)\n"
          "         --other                     also write down the other sounds' channel file\n"
          "         --keep-echo                 keep what the microphone heard of the call\n"
          "         --events                    progress and result as JSON lines\n"
          "       tapebox transcribe --name RECORDING SPEAKER NAME [--remember]\n"
          "                                     call a speaker (mic-1, call-2...) something else; --remember: and\n"
          "                                     know that voice by that name in the recordings to come\n"
          "       tapebox transcribe --known | --forget NAME         the remembered voices; forget one\n"
          "       tapebox transcribe --text RECORDING                write the .txt again from the .json\n"
          "       tapebox transcribe --follow RECORDING --engine-pid PID   write it down while the engine (PID)\n"
          "                                     makes it, from the engine's live copy (started by the engine)\n"
          "The result: RECORDING's name with .transcript.txt and .transcript.json, next to it.\n",
          to);
    return to == stdout ? 0 : 2;
}

static int usage(void)
{
    return usage_to(stderr);
}

/* voices.json is read, changed and written whole: one change at a time (a lock beside it); -1: no lock */
static int lock_voices(const char *path)
{
    char lock[TB_PATH + 8];
    if (snprintf(lock, sizeof lock, "%s.lock", path) >= (int)sizeof lock) return -1;
    int fd = open(lock, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0)
        while (flock(fd, LOCK_EX) != 0 && errno == EINTR) {
        }
    return fd;
}

static int rewrite(const char *path, const char *id, const char *name, bool remember)
{
    char json[TB_PATH], text[TB_PATH], err[TB_PATH + 128];
    tb_transcript t;
    if (!result_paths(path, json, text, sizeof json)) {
        fprintf(stderr, "tapebox: that path is too long\n");
        return 1;
    }
    if (!tb_transcript_read_json(&t, json, err, sizeof err)) {
        fprintf(stderr, "tapebox: %s\n", err);
        return 1;
    }
    int rc = 0;
    if (id && !tb_transcript_rename(&t, id, name)) {
        fprintf(stderr, "tapebox: no speaker \"%s\" in %s\n", id, json);
        rc = 1;
    }
    if (rc == 0 && remember) {
        /* the voice goes into the list of known ones under its new name */
        tb_knowns known;
        char voices[TB_PATH];
        const tb_speaker *sp = NULL;
        for (int i = 0; i < t.nspeakers; i++)
            if (tb_streq(t.speakers[i].id, id)) sp = &t.speakers[i];
        tb_known_path(voices, sizeof voices);
        int lock = sp && sp->voice ? lock_voices(voices) : -1;
        if (!sp || !sp->voice) {
            fprintf(stderr, "tapebox: this transcript does not say what that voice sounds like: named, not remembered\n");
        } else if (!tb_known_load(&known, voices, err, sizeof err)) {
            fprintf(stderr, "tapebox: %s\n", err);
            rc = 1;
        } else {
            if (!tb_known_remember(&known, sp->name, sp->voice, sp->dim, sp->seconds) ||
                !tb_known_save(&known, voices, err, sizeof err)) {
                fprintf(stderr, "tapebox: the voice could not be remembered%s%s\n", err[0] ? ": " : "", err);
                rc = 1;
            } else {
                for (int i = 0; i < t.nspeakers; i++)
                    if (tb_streq(t.speakers[i].id, id)) t.speakers[i].known = true;
            }
            tb_known_free(&known);
        }
        if (lock >= 0) close(lock);
    }
    if (rc == 0 && ((id && !tb_transcript_write_json(&t, json, err, sizeof err)) ||
                    !tb_transcript_write_text(&t, text, err, sizeof err))) {
        fprintf(stderr, "tapebox: %s\n", err);
        rc = 1;
    }
    if (rc == 0) puts(text);
    tb_transcript_free(&t);
    return rc;
}

/* the remembered voices: listed (one JSON line each), or one of them forgotten */
static int known_voices(const char *forget)
{
    tb_knowns known;
    char path[TB_PATH], err[TB_PATH + 128] = "";
    tb_known_path(path, sizeof path);
    int lock = forget ? lock_voices(path) : -1;
    if (!tb_known_load(&known, path, err, sizeof err)) {
        fprintf(stderr, "tapebox: %s\n", err);
        if (lock >= 0) close(lock);
        return 1;
    }
    int rc = 0;
    if (forget) {
        if (!tb_known_forget(&known, forget)) {
            fprintf(stderr, "tapebox: no remembered voice is called \"%s\"\n", forget);
            rc = 1;
        } else if (!tb_known_save(&known, path, err, sizeof err)) {
            fprintf(stderr, "tapebox: %s\n", err);
            rc = 1;
        }
    } else {
        for (size_t i = 0; i < known.n; i++) {
            char name[sizeof known.list[i].name * 6 + 3];
            tb_buf b;
            tb_buf_init(&b, name, sizeof name);
            tb_buf_json(&b, known.list[i].name);
            printf("{\"name\":%s,\"seconds\":%.1f}\n", name, known.list[i].seconds);
        }
    }
    tb_known_free(&known);
    if (lock >= 0) close(lock);
    return rc;
}

void tbs_close_all(job *j)
{
    for (int i = 0; i < j->nsrc; i++) {
        source *s = &j->src[i];
        tb_audio_close(s->audio);
        for (size_t k = 0; k < s->nsaid; k++) tbs_free_heard(&s->said[k]);
        free(s->said);
        free(s->spans);
        free(s->voices);
        free(s->middle);
    }
    tb_known_free(&j->known);
#ifdef TB_HAVE_VOICE
    tb_voice_close(j->voice);
#endif
    if (j->ctx) whisper_free(j->ctx);
}

int tbs_transcribe(job *j)
{
    char json[TB_PATH], text[TB_PATH], err[TB_PATH + 256];
    struct timespec began, ended;
    clock_gettime(CLOCK_MONOTONIC, &began);
    {
        char dir[TB_PATH];
        if (tb_run_dir(dir, sizeof dir, true)) snprintf(status_path, sizeof status_path, "%s/scribe.json", dir);
    }
    if (!is_file(j->recording)) return tbs_fail(j, "%s: no such recording", j->recording);
    if (!tb_streq(j->language, "auto") && whisper_lang_id(j->language) < 0)
        return tbs_fail(j, "\"%s\" is not a language Whisper knows (fr, en, de...: two letters, or auto)", j->language);
    if (!result_paths(j->recording, json, text, sizeof json)) return tbs_fail(j, "that path is too long");
    find_sources(j);
    if (!tbs_find_models(j)) return 1;
    double longest = 0.0;
    for (int i = 0; i < j->nsrc; i++) {
        source *s = &j->src[i];
        s->audio = tb_audio_open(s->path, err, sizeof err);
        if (!s->audio) return tbs_fail(j, "%s", err);
        s->seconds = tb_audio_seconds(s->audio);
        j->total += s->seconds;
        if (s->seconds > longest) longest = s->seconds;
    }
    {
        /* a list of voices that cannot be read is no reason not to write the recording down */
        char voices[TB_PATH];
        tb_known_path(voices, sizeof voices);
        if (!tb_known_load(&j->known, voices, err, sizeof err)) tbs_note(j, "%s: no voice is recognised", err);
    }
    /* a follower that ends in this pass already holds the turn, and may hand over its recogniser */
    if (have_turn)
        tbs_status(j->recording, "working", 0, NULL);
    else if (!tbs_take_turn(j))
        return 130;
    if (!j->ctx && !tbs_open_recogniser(j)) return 1;
    int want = 0;
    bool any = false;
    for (int i = 0; i < j->nsrc; i++)
        if (separates(j, &j->src[i], &want)) any = true;
#ifdef TB_HAVE_VOICE
    if (any) {
        j->voice = j->voice_path[0] && is_file(j->voice_path) ? tb_voice_open(j->voice_path, j->threads, err, sizeof err) : NULL;
        if (j->voice)
            j->dim = (size_t)tb_voice_dim(j->voice);
        else if (!is_file(j->voice_path))
            tbs_note(j, "the speaker model is not there (%s): the voices inside one file are not told apart", j->voice_path);
        else
            tbs_note(j, "%s: the voices inside one file are not told apart", err);
    }
#else
    if (any && j->voices != VOICES_AUTO)
        tbs_note(j, "this tapebox was built without the speaker model: the voices inside one file are not told apart");
#endif
    {
        char sources[128] = "";
        tb_buf b;
        tb_buf_init(&b, sources, sizeof sources);
        for (int i = 0; i < j->nsrc; i++) tb_buf_addf(&b, "%s\"%s\"", i ? "," : "", src_key[j->src[i].kind]);
        event(j, "{\"ev\":\"start\",\"sources\":[%s],\"seconds\":%.1f,\"device\":\"%s\",\"model\":\"%s\"}", sources, longest,
              j->gpu ? "gpu" : "cpu", j->model_name);
    }
    tb_transcript t;
    tb_transcript_init(&t);
    bool ok = true;
    for (int i = 0; i < j->nsrc && ok; i++) {
        ok = transcribe_source(j, &j->src[i]);
        if (ok) tell_voices_apart(j, &j->src[i]);
        if (ok && !write_lines(j, &j->src[i], &t)) ok = tbs_fail(j, "too many speakers, or out of memory") == 0;
    }
    if (!j->events && isatty(STDERR_FILENO)) fputs("\r                              \r", stderr);
    if (!ok) {
        tb_transcript_free(&t);
        if (tbs_stop_asked) tbs_status(j->recording, "stopped", 0, NULL);
        return tbs_stop_asked ? 130 : 1;
    }
    const char *name = strrchr(j->recording, '/');
    tb_copy(t.recording, sizeof t.recording, name ? name + 1 : j->recording);
    tb_copy(t.model, sizeof t.model, j->model_name);
    t.seconds = longest;
    const char *code = j->fixed[0] ? j->fixed : j->detected;
    if (!code[0] && !tb_streq(j->language, "auto")) code = j->language;
    if (code[0] && t.nlines > 0) {
        int lang = whisper_lang_id(code);
        const char *full = lang >= 0 ? whisper_lang_str_full(lang) : NULL;
        tb_copy(t.language, sizeof t.language, code);
        if (full && full[0]) {
            tb_copy(t.language_name, sizeof t.language_name, full);
            if (t.language_name[0] >= 'a' && t.language_name[0] <= 'z') t.language_name[0] = (char)(t.language_name[0] - 'a' + 'A');
        }
    }
    time_t now = time(NULL);
    struct tm tm;
    if (localtime_r(&now, &tm)) strftime(t.made, sizeof t.made, "%Y-%m-%d %H:%M", &tm);
    tb_transcript_sort(&t);
    tb_transcript_clean(&t);
    if (!j->keep_echo) tb_transcript_drop_echo(&t, "call", "mic");
    tb_transcript_tally(&t);
    keep_names(&t, json);
    int rc = 0;
    if (!tb_transcript_write_json(&t, json, err, sizeof err) || !tb_transcript_write_text(&t, text, err, sizeof err)) {
        rc = tbs_fail(j, "%s", err);
    } else {
        char a[2 * TB_PATH], b[2 * TB_PATH];
        tb_buf ba, bb;
        tb_buf_init(&ba, a, sizeof a);
        tb_buf_init(&bb, b, sizeof b);
        tb_buf_json(&ba, text);
        tb_buf_json(&bb, json);
        clock_gettime(CLOCK_MONOTONIC, &ended);
        event(j, "{\"ev\":\"done\",\"text\":%s,\"json\":%s,\"lines\":%zu,\"speakers\":%d,\"language\":\"%s\",\"took\":%.1f}", a, b,
              t.nlines, t.nspeakers, t.language,
              (double)(ended.tv_sec - began.tv_sec) + (double)(ended.tv_nsec - began.tv_nsec) / 1e9);
        if (!j->events) puts(text);
        tbs_status(j->recording, "done", 100, NULL);
    }
    tb_transcript_free(&t);
    return rc;
}

int main(int argc, char **argv)
{
    static job j;
    j.language = "auto";
    j.model = MODEL_DEFAULT;
    j.me = "Me";
    j.voices = VOICES_AUTO;
    j.block = BLOCK_SECONDS;
    j.shown = -1;
    /* the defaults of --model and --device (a lighter model for a smaller machine; the tests) */
    const char *env_model = getenv("TAPEBOX_SCRIBE_MODEL"), *env_device = getenv("TAPEBOX_SCRIBE_DEVICE");
    if (env_model && env_model[0]) j.model = env_model;
    if (env_device && tb_streq(env_device, "cpu")) j.device = DEV_CPU;
    if (env_device && tb_streq(env_device, "gpu")) j.device = DEV_GPU;
    if (argc >= 2 && tb_streq(argv[1], "--version")) {
        puts("tapebox-scribe " TAPEBOX_VERSION);
        return 0;
    }
    /* --help anywhere asks, it never renames or writes down anything */
    for (int i = 1; i < argc; i++)
        if (tb_streq(argv[i], "--help") || tb_streq(argv[i], "-h")) return usage_to(stdout);
    if (argc == 5 && tb_streq(argv[1], "--name")) return rewrite(argv[2], argv[3], argv[4], false);
    if (argc == 6 && tb_streq(argv[1], "--name") && tb_streq(argv[5], "--remember")) return rewrite(argv[2], argv[3], argv[4], true);
    if (argc == 3 && tb_streq(argv[1], "--text")) return rewrite(argv[2], NULL, NULL, false);
    if (argc == 2 && tb_streq(argv[1], "--known")) return known_voices(NULL);
    if (argc == 3 && tb_streq(argv[1], "--forget")) return known_voices(argv[2]);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (tb_streq(a, "--events")) {
            j.events = true;
        } else if (tb_streq(a, "--other")) {
            j.other = true;
        } else if (tb_streq(a, "--keep-echo")) {
            j.keep_echo = true;
        } else if (tb_streq(a, "--verbose")) {
            j.verbose = true;
        } else if (tb_streq(a, "--follow")) {
            j.follow = true;
        } else if (tb_streq(a, "--engine-pid") && v) {
            char *end = NULL;
            long pid = strtol(v, &end, 10);
            if (end == v || *end != '\0' || pid <= 0) return usage();
            j.engine_pid = pid;
            i++;
        } else if (tb_streq(a, "--language") && v) {
            j.language = v;
            i++;
        } else if (tb_streq(a, "--model") && v) {
            j.model = v;
            i++;
        } else if (tb_streq(a, "--prompt") && v) {
            j.prompt = v[0] ? v : NULL;
            i++;
        } else if (tb_streq(a, "--me") && v) {
            if (v[0]) j.me = v;
            i++;
        } else if (tb_streq(a, "--device") && v) {
            if (tb_streq(v, "auto"))
                j.device = DEV_AUTO;
            else if (tb_streq(v, "gpu"))
                j.device = DEV_GPU;
            else if (tb_streq(v, "cpu"))
                j.device = DEV_CPU;
            else
                return usage();
            i++;
        } else if (tb_streq(a, "--voices") && v) {
            char *end = NULL;
            long n = strtol(v, &end, 10);
            if (tb_streq(v, "auto"))
                j.voices = VOICES_AUTO;
            else if (tb_streq(v, "off"))
                j.voices = 0;
            else if (end != v && *end == '\0' && n >= 1 && n <= 8)
                j.voices = (int)n;
            else
                return usage();
            i++;
        } else if (a[0] == '-' && a[1] == '-') {
            return usage();
        } else if (!j.recording) {
            j.recording = a;
        } else {
            return usage();
        }
    }
    /* a followed recording is the engine's: the follower must know it to tell a pause from a crash */
    if (!j.recording || !j.model[0] || j.follow != (j.engine_pid > 0)) return usage();
    /* TAPEBOX_SCRIBE_BLOCK: the block length in seconds (the tests go through short recordings in several blocks) */
    const char *block = getenv("TAPEBOX_SCRIBE_BLOCK");
    if (block && atof(block) >= 2.0) j.block = atof(block);
    chatty = j.verbose;
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    j.threads = cores >= 4 ? (int)(cores / 2) : 1;
    if (j.threads > 8) j.threads = 8;
    /* a long computation that nobody waits for at the keyboard: everything else goes first */
    errno = 0;
    if (getpriority(PRIO_PROCESS, 0) < 10 && errno == 0) (void)setpriority(PRIO_PROCESS, 0, 10);
    struct sigaction sa = {0};
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    int rc = j.follow ? tbs_follow(&j) : tbs_transcribe(&j);
    tbs_close_all(&j);
    return rc;
}
