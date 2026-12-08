/* follow: tapebox-scribe --follow writes a recording down while it is made. The engine copies the
 * microphone and the others, at 16 kHz, into two files of the live folder (paths.h); this reads what
 * they grew by, cuts it into chunks at pauses (chunk.h: Silero finds the speech), and puts each chunk
 * through Whisper. What was said so far goes to NAME.transcript.live.json after each chunk, and how
 * far it is to the status file. It runs at nice 10 with one thread less than the full pass: the
 * recording itself must never wait for it.
 * The end: the engine's .done marker says "ok" (both files are then read to their end, and the full
 * pass writes NAME.transcript.json next to the recording, the live files are removed) or "skip"
 * (nothing is written, the live files are removed). An engine gone without a word (a crash: nothing
 * grows for TAPEBOX_LIVE_STALL seconds and its PID is no tapebox any more) is a "ok" when the
 * recording can be read. A pause is not a crash: the engine is still there, the follower waits. An
 * engine still there but done with the recording (asked on its socket once nothing grows) without a
 * word, because it could not write it, is an end too: "ok", or "skip" when it would not have had it
 * written down. */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <whisper.h>

#include "chunk.h"
#include "conn.h"
#include "paths.h"
#include "scribe_int.h"
#include "transcript.h"

#define TAP_BYTES 2                                   /* s16le mono */
#define TAP_SECOND ((double)TB_AUDIO_RATE * TAP_BYTES) /* bytes in a second of the tap */
#define BUF_SAMPLES ((size_t)((TB_CHUNK_MAX + 2.0) * TB_AUDIO_RATE))
#define TICK_NS 500000000L      /* how often the files are looked at */
#define MIN_VAD_SECONDS 0.5     /* less sound than this says nothing yet about where the speech is */
#define MIN_SPEECH 0.3          /* a chunk with less speech than this is silence: not listened to */
#define KNOWN_SECONDS 1.2       /* a sentence this long says whose voice it is */
#define GAP_TEXT "[\xe2\x80\xa6 not written down live \xe2\x80\xa6]"
#define IDLE_SECONDS 3.0        /* nothing new for this long: what is buffered is written down... */
#define IDLE_LONG 10.0          /* ...and words cut off by it too, after this long */
#define STALL_DEFAULT 60.0      /* TAPEBOX_LIVE_STALL: seconds with nothing new before a silent engine is a crash */
#define ASK_AFTER 10.0          /* nothing new for this long (or the stall time, if shorter): the engine is asked... */
#define ASK_EVERY 5.0           /* ...whether it still records this one, this often */
#define ASK_TIMEOUT_MS 2000     /* an engine that does not answer in this time says nothing */
#define STATUS_EVERY 1.0        /* seconds between two looks of the status file at how far it is, between chunks */
#define WAIT_MSG "no light model for the processor (ggml-tiny.bin, which tapebox-models fetches, is not there): written down when the recording ends"

/* one of the two tap files and what was read of it */
typedef struct {
    const char *key;  /* "mic", "them": the speakers' ids start with it */
    const char *path;
    int fd;
    off_t offset;     /* bytes read so far */
    float *buf;       /* read, not yet cut off: at most BUF_SAMPLES */
    size_t have;
    double at;        /* seconds cut off (written down or skipped): where buf starts */
    double recorded;  /* seconds in the file */
    struct timespec grew; /* when the file last grew */
    bool fresh;       /* new sound since the speech was last looked for */
    bool eof;         /* everything in the file is in buf */
    bool spoke;       /* a line was written down from it */
    tb_vspan *spans;  /* where the speech is in buf */
    size_t nspans, spans_cap;
    source src;       /* what the recogniser heard (scribe_int.h) */
    const char *id, *name; /* its speaker, unless a remembered voice is heard */
} channel;

static double seconds_of(size_t samples)
{
    return (double)samples / TB_AUDIO_RATE;
}

/* the speaker a line goes to: the channel's, or a remembered voice's when the sentence is long enough
 * to tell and the voice is one somebody named */
static int line_speaker(job *j, channel *c, const heard *h, double chunk_at, tb_transcript *t)
{
#ifdef TB_HAVE_VOICE
    if (j->voice && !j->voice_broken && h->end - h->start >= KNOWN_SECONDS) {
        double a = (h->start - chunk_at) * TB_AUDIO_RATE, b = (h->end - chunk_at) * TB_AUDIO_RATE;
        size_t from = a > 0.0 ? (size_t)a : 0, to = b > 0.0 ? (size_t)b : 0;
        if (to > c->have) to = c->have;
        float voice[TB_VOICE_MAX_DIM];
        char err[256];
        if (from < to && to - from >= TB_VOICE_MIN_SAMPLES) {
            if (!tb_voice_embed(j->voice, c->buf + from, to - from, 1, voice, err, sizeof err)) {
                tbs_note(j, "%s: the remembered voices are not recognised", err);
                j->voice_broken = true;
            } else {
                int who = tb_known_match(&j->known, voice, j->dim, NULL);
                if (who >= 0) {
                    char id[sizeof t->speakers[0].id];
                    snprintf(id, sizeof id, "%s-k%d", c->key, who + 1);
                    int at = tb_transcript_speaker(t, id, j->known.list[who].name, c->src.kind == SRC_MIC ? "mic" : "call");
                    if (at >= 0) t->speakers[at].known = true;
                    return at;
                }
            }
        }
    }
#else
    (void)j;
    (void)h;
    (void)chunk_at;
#endif
    return tb_transcript_speaker(t, c->id, c->name, c->src.kind == SRC_MIC ? "mic" : "call");
}

/* the sentences the recogniser just heard become lines; they are not kept after that */
static bool take_lines(job *j, channel *c, double chunk_at, tb_transcript *t)
{
    bool ok = true;
    for (size_t i = 0; i < c->src.nsaid; i++) {
        const heard *h = &c->src.said[i];
        int had = t->nspeakers;
        int speaker = ok ? line_speaker(j, c, h, chunk_at, t) : -1;
        if (speaker < 0)
            ok = false;
        else if (tb_transcript_add(t, h->start, h->end, speaker, h->text))
            c->spoke = true;
        else if (speaker == had && t->nspeakers == had + 1)
            t->nspeakers = had; /* nothing of it was kept ("…"): no speaker who said nothing */
    }
    for (size_t i = 0; i < c->src.nsaid; i++) tbs_free_heard(&c->src.said[i]);
    c->src.nsaid = 0;
    return ok;
}

/* where the speech is in what is buffered */
static bool find_speech(job *j, channel *c, struct whisper_vad_context *vad)
{
    c->nspans = 0;
    c->fresh = false;
    if (c->have == 0) return true;
    struct whisper_vad_segments *seg = whisper_vad_segments_from_samples(vad, whisper_vad_default_params(), c->buf, (int)c->have);
    if (!seg) {
        tbs_fail(j, "the silences cannot be found");
        return false;
    }
    int n = whisper_vad_segments_n_segments(seg);
    if (n > 0 && (size_t)n > c->spans_cap) {
        tb_vspan *grown = realloc(c->spans, (size_t)n * sizeof *grown);
        if (!grown) {
            whisper_vad_free_segments(seg);
            tbs_fail(j, "out of memory");
            return false;
        }
        c->spans = grown;
        c->spans_cap = (size_t)n;
    }
    for (int i = 0; i < n; i++) {
        /* whisper.cpp gives these in hundredths of a second (samples_to_cs), as the full pass's */
        double a = (double)whisper_vad_segments_get_segment_t0(seg, i) / 100.0;
        double b = (double)whisper_vad_segments_get_segment_t1(seg, i) / 100.0;
        if (b > a) c->spans[c->nspans++] = (tb_vspan){.start = a, .end = b};
    }
    whisper_vad_free_segments(seg);
    return true;
}

/* the first `cut` seconds of the buffer are done with: the speech found in the rest moves with it */
static void drop(channel *c, size_t cut)
{
    double gone = seconds_of(cut);
    memmove(c->buf, c->buf + cut, (c->have - cut) * sizeof *c->buf);
    c->have -= cut;
    c->at += gone;
    size_t kept = 0;
    for (size_t i = 0; i < c->nspans; i++) {
        if (c->spans[i].end <= gone) continue;
        double a = c->spans[i].start - gone;
        c->spans[kept++] = (tb_vspan){.start = a > 0.0 ? a : 0.0, .end = c->spans[i].end - gone};
    }
    c->nspans = kept;
}

/* the new whole samples of the file, as much as fits */
static bool read_more(job *j, channel *c, off_t size)
{
    unsigned char bytes[16384];
    off_t whole = size - size % TAP_BYTES;
    while (c->offset < whole && c->have < BUF_SAMPLES) {
        size_t want = (size_t)(whole - c->offset);
        size_t room = (BUF_SAMPLES - c->have) * TAP_BYTES;
        if (want > room) want = room;
        if (want > sizeof bytes) want = sizeof bytes;
        ssize_t got = pread(c->fd, bytes, want, c->offset);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) {
            tbs_fail(j, "%s: %s", c->path, strerror(errno));
            return false;
        }
        if (got < TAP_BYTES) break;
        size_t n = (size_t)got / TAP_BYTES;
        for (size_t k = 0; k < n; k++) {
            int v = (int)bytes[2 * k] | ((int)bytes[2 * k + 1] << 8);
            if (v >= 32768) v -= 65536;
            c->buf[c->have++] = (float)v / 32768.0f;
        }
        c->offset += (off_t)(n * TAP_BYTES);
        c->fresh = true;
    }
    return true;
}

static double seconds_since(const struct timespec *then)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)(now.tv_sec - then->tv_sec) + (double)(now.tv_nsec - then->tv_nsec) / 1e9;
}

/* the file as it is now: its size, and when it last grew. False: it cannot be looked at (said). */
static bool look(job *j, channel *c, bool ended, struct stat *st, bool *there)
{
    *there = false;
    if (c->fd < 0) {
        c->fd = open(c->path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (c->fd < 0) {
            /* not there (yet): nothing recorded on it; at the end, nothing to wait for */
            c->eof = ended;
            return true;
        }
    }
    if (fstat(c->fd, st) != 0) return tbs_fail(j, "%s: %s", c->path, strerror(errno)) == 0;
    double recorded = (double)st->st_size / TAP_SECOND;
    if (recorded > c->recorded) clock_gettime(CLOCK_MONOTONIC, &c->grew);
    c->recorded = recorded;
    *there = true;
    return true;
}

/* One look at a channel: what it grew by, a skip when too far behind, at most one chunk through the
 * recogniser. *worked: something was done (look again at once); *changed: the transcript or the
 * times changed. ended: the engine said the recording is over. False: a failure (said). */
static bool step(job *j, channel *c, struct whisper_vad_context *vad, bool ended, tb_transcript *t, bool *worked, bool *changed)
{
    struct stat st;
    bool there = false;
    if (!look(j, c, ended, &st, &there)) return false;
    if (!there) return true;
    double to = 0.0;
    if (tb_live_behind(c->at, c->recorded, &to)) {
        /* too far behind to catch up: what is not written down is said, and the rest follows live. On
         * the microphone (you are always there), and on the others only once they spoke: a channel
         * silent so far (the others, in a memo) gets no speaker for a gap. Sound is not speech: music
         * or a fan would make one up. */
        off_t whole = st.st_size - st.st_size % TAP_BYTES;
        double skip_to = (double)whole / TAP_SECOND;
        if (c->spoke || c->src.kind == SRC_MIC) {
            int speaker = tb_transcript_speaker(t, c->id, c->name, c->src.kind == SRC_MIC ? "mic" : "call");
            if (speaker < 0) return tbs_fail(j, "too many speakers") == 0;
            (void)tb_transcript_add(t, c->at, skip_to, speaker, GAP_TEXT);
            c->spoke = true;
        }
        c->offset = whole;
        c->have = 0;
        c->nspans = 0;
        c->at = skip_to;
        c->fresh = false;
        *worked = *changed = true;
    }
    size_t before = c->have;
    off_t read_from = c->offset;
    if (!read_more(j, c, st.st_size)) return false;
    if (c->have > before || c->offset > read_from) *worked = true;
    c->eof = c->offset >= st.st_size - st.st_size % TAP_BYTES;
    bool last = ended && c->eof;
    /* nothing new for a while (the recording is paused, or the engine is gone): what is buffered is
     * written down now rather than when the sound comes back. Not on a short hiccup of the writer. */
    double still = c->eof && !last ? seconds_since(&c->grew) : 0.0;
    bool idle = still >= IDLE_SECONDS;
    if (c->fresh && (last || idle || seconds_of(c->have) >= MIN_VAD_SECONDS) && !find_speech(j, c, vad)) return false;
    double have = seconds_of(c->have);
    double cut = tb_chunk_cut(c->spans, c->nspans, c->buf, TB_AUDIO_RATE, have, last);
    if (cut <= 0.0 && idle && c->nspans > 0) {
        const tb_vspan *end = &c->spans[c->nspans - 1];
        double all = have;
        /* words still going on when the sound stopped wait for the rest of them, up to the speech before
         * them; once the pause is long, they go as they are */
        if (have - end->end < TB_CHUNK_PAUSE && still < IDLE_LONG) all = end->start;
        if (tb_chunk_speech(c->spans, c->nspans, all) >= MIN_SPEECH) cut = all;
    }
    if (cut <= 0.0) return true;
    size_t n = (size_t)(cut * TB_AUDIO_RATE + 0.5);
    if (n > c->have) n = c->have;
    if (n == 0) return true;
    double chunk_at = c->at;
    if (tb_chunk_speech(c->spans, c->nspans, cut) >= MIN_SPEECH && n >= TB_AUDIO_RATE / 10) {
        j->now = &c->src;
        if (!tbs_transcribe_block(j, &c->src, c->buf, n, chunk_at)) return false;
        if (!take_lines(j, c, chunk_at, t)) return tbs_fail(j, "too many speakers, or out of memory") == 0;
    }
    drop(c, n);
    *worked = *changed = true;
    return true;
}

/* how far it is written down (the channel furthest behind) and how much is recorded (the longest) */
static void times(const channel *ch, int nch, double *done, double *recorded)
{
    *done = ch[0].at;
    *recorded = 0.0;
    for (int i = 0; i < nch; i++) {
        if (ch[i].at < *done) *done = ch[i].at;
        if (ch[i].recorded > *recorded) *recorded = ch[i].recorded;
    }
}

/* the status file says how far it is: at each chunk, and in between at most once a second while the
 * recording grows, so that "N s behind" is true before the first chunk is through (a long one, in speech
 * with no pause) */
typedef struct {
    struct timespec at;
    double done, recorded;
} told;

static void tell(job *j, const channel *ch, int nch, told *last, bool now)
{
    double done, recorded;
    times(ch, nch, &done, &recorded);
    if (!now && (seconds_since(&last->at) < STATUS_EVERY || (fabs(done - last->done) < 0.05 && fabs(recorded - last->recorded) < 0.05)))
        return;
    tbs_status_live(j->recording, done, recorded, NULL);
    clock_gettime(CLOCK_MONOTONIC, &last->at);
    last->done = done;
    last->recorded = recorded;
}

/* what was said so far, for whoever reads it while the recording goes on */
static void publish(job *j, channel *ch, int nch, tb_transcript *t, const char *json, told *last)
{
    tb_transcript_tally(t);
    double done, recorded;
    times(ch, nch, &done, &recorded);
    tb_transcript_sort(t);
    t->live = true;
    t->seconds = recorded;
    const char *code = j->fixed[0] ? j->fixed : j->detected;
    tb_copy(t->language, sizeof t->language, code);
    int lang = code[0] ? whisper_lang_id(code) : -1;
    const char *full = lang >= 0 ? whisper_lang_str_full(lang) : NULL;
    tb_copy(t->language_name, sizeof t->language_name, full ? full : "");
    if (t->language_name[0] >= 'a' && t->language_name[0] <= 'z') t->language_name[0] = (char)(t->language_name[0] - 'a' + 'A');
    char err[TB_PATH + 256];
    if (!tb_transcript_write_json(t, json, err, sizeof err)) tbs_note(j, "%s", err);
    tell(j, ch, nch, last, true);
}

/* Too heavy for the processor to keep up with speech: medium, large and turbo have 24 layers or more
 * in the audio encoder, which is what the processor spends its time on. Read from the model file's
 * header (magic, then n_vocab, n_audio_ctx, n_audio_state, n_audio_head, n_audio_layer, int32 each);
 * by the name when the header cannot be read. */
static bool is_heavy(const job *j)
{
    int32_t head[6];
    FILE *f = fopen(j->model_path, "re");
    bool read = f && fread(head, sizeof head, 1, f) == 1;
    if (f) fclose(f);
    if (read && (uint32_t)head[0] == 0x67676d6cu && head[5] > 0) return head[5] >= 24;
    return strncmp(j->model_name, "large", 5) == 0 || strncmp(j->model_name, "medium", 6) == 0;
}

/* the model for the live pass: the configured one on a card with room for it; else, on the
 * processor, a model light enough to keep up from the models' folder (base, else small, which a user
 * may have put there; else tiny, which tapebox-models always fetches: rough, but the full pass with
 * the configured model replaces it), else the configured one unless it is a heavy one. False: there
 * is none that keeps up (a heavy model on the processor is slower than speech: it would only skip,
 * holding the cores for nothing). */
static bool pick_model(job *j, bool card)
{
    if (card && j->device != DEV_CPU && tbs_card_has_room(j->model_path)) return true;
    j->device = DEV_CPU;
    static const char *const light[] = {"base", "small", "tiny"};
    char dir[TB_PATH];
    tb_copy(dir, sizeof dir, j->vad_path); /* the models are in one folder: the silence model's */
    char *slash = strrchr(dir, '/');
    if (!slash) return !is_heavy(j);
    *slash = '\0';
    for (size_t i = 0; i < TB_LEN(light); i++) {
        char path[TB_PATH];
        struct stat st;
        if (snprintf(path, sizeof path, "%s/ggml-%s.bin", dir, light[i]) >= (int)sizeof path) continue;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        tb_copy(j->model_path, sizeof j->model_path, path);
        tb_copy(j->model_name, sizeof j->model_name, light[i]);
        return true;
    }
    return !is_heavy(j);
}

/* TAPEBOX_LIVE_STALL: a second to a day */
static double stall_seconds(void)
{
    const char *v = getenv("TAPEBOX_LIVE_STALL");
    char *end = NULL;
    double s = v && v[0] ? strtod(v, &end) : STALL_DEFAULT;
    if (v && v[0] && (end == v || *end != '\0' || !isfinite(s))) s = STALL_DEFAULT;
    return s < 1.0 ? 1.0 : s > 86400.0 ? 86400.0 : s;
}

/* the engine's start time (/proc/PID/stat), taken when the follower starts (the engine has just
 * started it): the same PID later is still it, whatever its name. 0: already gone. */
static unsigned long long engine_start(long pid)
{
    char comm[64], state = 0;
    unsigned long long start = 0;
    if (pid <= 0 || !tb_proc_stat((pid_t)pid, comm, sizeof comm, &state, &start)) return 0;
    return state == 'Z' || state == 'X' || state == 'x' ? 0 : start;
}

/* the engine that makes the recording is still there (paused, or quiet) */
static bool engine_alive(long pid, unsigned long long start)
{
    return start != 0 && tb_proc_same((pid_t)pid, start);
}

/* what the engine says about the recording when asked */
typedef enum {
    ENGINE_UNKNOWN, /* no answer (no socket, an engine that does not answer): the files and the PID decide */
    ENGINE_ON_IT,   /* it records this one, or holds it paused */
    ENGINE_DONE,    /* it is idle or records another one: this one is over */
    ENGINE_DONE_SKIP /* over, and it would not have it written down (transcription off, a failed recording) */
} engine_says;

/* The engine's status, asked on its socket: the recording is over when the engine no longer records it.
 * Its word (.done) is written before it answers anything else, so an engine that is done with the
 * recording and left no .done could not write it (a removed folder, a full disk). */
static engine_says ask_engine(const char *recording)
{
    char dir[TB_PATH];
    if (!tb_run_dir(dir, sizeof dir, false)) return ENGINE_UNKNOWN;
    int fd = tb_conn_connect(dir);
    if (fd < 0) return ENGINE_UNKNOWN;
    static char line[65536]; /* the engine's answers are 32 KB at most */
    size_t len = 0;
    bool got = false;
    struct timespec asked;
    clock_gettime(CLOCK_MONOTONIC, &asked);
    if (tb_conn_send(fd, "status\n")) {
        while (len < sizeof line - 1 && !tbs_stop_asked) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            long spent = (long)(now.tv_sec - asked.tv_sec) * 1000L + (now.tv_nsec - asked.tv_nsec) / 1000000L;
            struct pollfd p = {.fd = fd, .events = POLLIN};
            int ready = spent < ASK_TIMEOUT_MS ? poll(&p, 1, (int)(ASK_TIMEOUT_MS - spent)) : 0;
            if (ready < 0 && errno == EINTR) continue;
            if (ready <= 0) break;
            ssize_t n = recv(fd, line + len, sizeof line - 1 - len, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            len += (size_t)n;
            char *nl = memchr(line, '\n', len);
            if (nl) {
                *nl = '\0';
                got = true;
                break;
            }
        }
    }
    close(fd);
    if (!got) return ENGINE_UNKNOWN;
    line[len] = '\0';
    char re[16] = "", state[16] = "", file[TB_PATH] = "", last[TB_PATH] = "", error[256] = "";
    if (!tb_json_str(line, "re", re, sizeof re) || !tb_streq(re, "status") || !tb_json_str(line, "state", state, sizeof state))
        return ENGINE_UNKNOWN;
    tb_json_str(line, "file", file, sizeof file);
    if ((tb_streq(state, "recording") || tb_streq(state, "paused")) && tb_streq(file, recording)) return ENGINE_ON_IT;
    bool transcribe = true;
    tb_json_bool(line, "transcribe", &transcribe);
    tb_json_str(line, "last", last, sizeof last);
    tb_json_str(line, "error", error, sizeof error);
    /* what the engine itself would have said: nothing for a recording that ended in an error */
    if (!transcribe || (tb_streq(last, recording) && error[0])) return ENGINE_DONE_SKIP;
    return ENGINE_DONE;
}

/* the engine's word: "skip" (do not write it down), else "ok SECONDS" */
static bool says_skip(const char *done)
{
    char line[32] = "";
    FILE *f = fopen(done, "re");
    if (!f) return false;
    bool skip = fgets(line, sizeof line, f) && strncmp(line, "skip", 4) == 0;
    fclose(f);
    return skip;
}

/* told to stop: the engine must not start a pass of its own behind our back (it looks for this) */
static void mark_stopped(const tb_live_files *lf)
{
    int fd = open(lf->stopped, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd >= 0) close(fd);
}

/* the recording can be read (after a crash, its file may be empty or cut short of a header) */
static bool readable(const char *path)
{
    char err[TB_PATH + 256];
    tb_audio *a = tb_audio_open(path, err, sizeof err);
    if (!a) return false;
    tb_audio_close(a);
    return true;
}

/* the recogniser, once there is a turn: false when it failed (said), or when none keeps up (*waiting) */
static bool open_live(job *j, bool *waiting)
{
    *waiting = !pick_model(j, true);
    if (*waiting) return true;
    if (!tbs_open_recogniser(j)) return false;
    if (!j->gpu && is_heavy(j)) {
        /* the card was taken between the look and the load: on the processor, a light one or none */
        whisper_free(j->ctx);
        j->ctx = NULL;
        *waiting = !pick_model(j, false);
        if (!*waiting && !tbs_open_recogniser(j)) return false;
    }
    return true;
}

int tbs_follow(job *j)
{
    tb_live_files lf;
    char err[TB_PATH + 256];
    /* the full pass at the end starts from the job as it was asked for: the live set-up changes it */
    job *final = malloc(sizeof *final);
    if (!final) return tbs_fail(j, "out of memory");
    *final = *j;
    final->follow = false;
    final->engine_pid = 0;
    if (!tb_live_files_for(j->recording, &lf)) {
        free(final);
        return tbs_fail(j, "that path is too long");
    }
    if (!tb_streq(j->language, "auto") && whisper_lang_id(j->language) < 0) {
        free(final);
        return tbs_fail(j, "\"%s\" is not a language Whisper knows (fr, en, de...: two letters, or auto)", j->language);
    }
    if (!tbs_find_models(j)) {
        free(final);
        return 1;
    }
    char configured[TB_PATH];
    tb_copy(configured, sizeof configured, j->model_path);
    {
        char voices[TB_PATH];
        tb_known_path(voices, sizeof voices);
        if (!tb_known_load(&j->known, voices, err, sizeof err)) tbs_note(j, "%s: no voice is recognised", err);
    }
    unsigned long long engine = engine_start(j->engine_pid);
    if (!tbs_take_turn(j)) {
        mark_stopped(&lf);
        free(final);
        return 130;
    }
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    /* one thread less than the full pass (cores/2): the recorder and the rest of the machine first */
    j->threads = cores >= 4 ? (int)(cores / 2) - 1 : 1;
    if (j->threads > 7) j->threads = 7;
    j->voices = 0; /* no telling voices apart live: that needs the whole recording */
    bool waiting = false;
    if (!open_live(j, &waiting)) {
        free(final);
        return 1;
    }
    struct whisper_vad_context *vad = NULL;
    if (waiting) {
        /* said once; the turn is the others' until the full pass */
        tbs_note(j, "%s", WAIT_MSG);
        tbs_status_live(j->recording, 0.0, 0.0, WAIT_MSG);
        tbs_give_turn();
    } else {
#ifdef TB_HAVE_VOICE
        /* the speaker model only to recognise the voices somebody named */
        if (j->known.n > 0) {
            struct stat st;
            bool there = j->voice_path[0] && stat(j->voice_path, &st) == 0;
            j->voice = there ? tb_voice_open(j->voice_path, 1, err, sizeof err) : NULL;
            if (j->voice)
                j->dim = (size_t)tb_voice_dim(j->voice);
            else if (!there)
                tbs_note(j, "the speaker model is not there (%s): the remembered voices are not recognised live", j->voice_path);
            else
                tbs_note(j, "%s: the remembered voices are not recognised live", err);
        }
#endif
        struct whisper_vad_context_params vp = whisper_vad_default_context_params();
        vp.n_threads = 1;
        vp.use_gpu = false;
        vad = whisper_vad_init_from_file_with_params(j->vad_path, vp);
        if (!vad) {
            free(final);
            return tbs_fail(j, "the model that finds the silences cannot be loaded: %s", j->vad_path);
        }
    }

    channel ch[2] = {
        {.key = "mic", .path = lf.mic, .fd = -1, .id = "mic-1", .name = j->me, .src = {.kind = SRC_MIC}},
        {.key = "them", .path = lf.them, .fd = -1, .id = "them-1", .name = "Them", .src = {.kind = SRC_CALL}},
    };
    tb_transcript t;
    tb_transcript_init(&t);
    const char *name = strrchr(j->recording, '/');
    tb_copy(t.recording, sizeof t.recording, name ? name + 1 : j->recording);
    tb_copy(t.model, sizeof t.model, j->model_name);
    int rc = 0;
    for (int i = 0; i < 2 && rc == 0; i++) {
        ch[i].buf = waiting ? NULL : malloc(BUF_SAMPLES * sizeof *ch[i].buf);
        if (!waiting && !ch[i].buf) rc = tbs_fail(j, "out of memory");
        clock_gettime(CLOCK_MONOTONIC, &ch[i].grew);
    }
    if (rc == 0 && !waiting) tbs_status_live(j->recording, 0.0, 0.0, NULL);
    double stall = stall_seconds();
    double ask_after = stall < ASK_AFTER ? stall : ASK_AFTER;
    struct timespec last_asked = {0, 0};
    told last_told = {.done = 0.0, .recorded = 0.0};
    clock_gettime(CLOCK_MONOTONIC, &last_told.at);
    bool ended = false, crashed = false, skip = false, live_failed = false;
    while (rc == 0) {
        if (tbs_stop_asked) {
            rc = 130;
            break;
        }
        /* looked at before the files: what the engine wrote before its word is then all there */
        if (!ended && !crashed && access(lf.done, F_OK) == 0) {
            ended = true;
            skip = says_skip(lf.done);
            if (skip) break; /* nothing more is written down */
        }
        bool over = ended || crashed;
        bool worked = false, changed = false;
        if (waiting) {
            /* only whether the files still grow, for the crash rule */
            for (int i = 0; i < 2 && rc == 0; i++) {
                struct stat st;
                bool there;
                if (!look(j, &ch[i], over, &st, &there)) rc = 1;
            }
            if (rc != 0 || over) break;
        } else {
            /* Over, and the language known (said, or heard long enough): what is still behind is not written down
             * live, the full pass does it all again and is what counts. Else the rest is gone through, for the
             * language the full pass keeps. */
            bool hurry = over && (j->fixed[0] || !tb_streq(j->language, "auto"));
            /* the channel furthest behind first */
            int first = ch[1].at < ch[0].at ? 1 : 0;
            for (int k = 0; k < 2 && rc == 0 && !hurry; k++)
                if (!step(j, &ch[(first + k) % 2], vad, over, &t, &worked, &changed)) rc = tbs_stop_asked ? 130 : 1;
#ifdef TB_TEST_HOOKS
            /* tests/live.sh: the live pass failing at the end (a card taken, memory gone) */
            if (rc == 0 && over && getenv("TAPEBOX_TEST_LIVE_FAIL")) rc = tbs_fail(j, "the live pass failed (test)");
#endif
            if (rc != 0) break;
            if (changed) publish(j, ch, 2, &t, lf.json, &last_told);
            if (hurry || (over && ch[0].eof && ch[1].eof && ch[0].have == 0 && ch[1].have == 0)) {
                publish(j, ch, 2, &t, lf.json, &last_told);
                break;
            }
            if (!changed) tell(j, ch, 2, &last_told, false);
        }
        if (!over) {
            /* nothing grew for a long time and no word came: a pause while the engine lives (wait, as
             * long as it takes), else the engine is gone and what it wrote is all there is */
            double still = seconds_since(&ch[0].grew) < seconds_since(&ch[1].grew) ? seconds_since(&ch[0].grew) : seconds_since(&ch[1].grew);
            bool alive = engine_alive(j->engine_pid, engine);
            if (still >= stall && !alive) {
                crashed = true;
                tbs_note(j, "the recorder stopped without a word: what it wrote is written down");
                continue;
            }
            /* The engine lives, but is it still at this recording? One that finished it without a word
             * (it could not write it) would be waited for as long as it lives, the turn held all along:
             * the turn of every transcription after this one. Asked; no answer is no news. */
            if (alive && still >= ask_after && (last_asked.tv_sec == 0 || seconds_since(&last_asked) >= ASK_EVERY)) {
                clock_gettime(CLOCK_MONOTONIC, &last_asked);
                engine_says says = ask_engine(j->recording);
                if ((says == ENGINE_DONE || says == ENGINE_DONE_SKIP) && access(lf.done, F_OK) != 0) {
                    if (says == ENGINE_DONE_SKIP) {
                        tbs_note(j, "the recorder finished this recording without a word, and would not have it written down");
                        skip = true;
                        break;
                    }
                    tbs_note(j, "the recorder finished this recording without a word: what it wrote is written down");
                    crashed = true;
                    continue;
                }
            }
        }
        if (!worked) {
            struct timespec tick = {.tv_sec = 0, .tv_nsec = TICK_NS};
            (void)nanosleep(&tick, NULL); /* a signal ends it early */
        }
    }
    if (rc == 1 && (ended || crashed)) {
        /* the engine left the recording to us: the live pass is a preview, the full pass is what is
         * owed. Its recogniser may be what failed: not handed over. */
        live_failed = true;
        tbs_note(j, "the live pass failed at the end: the full pass goes on");
        rc = 0;
    }
    /* the live pass is over: its memory and models go before the full pass needs its own */
    for (int i = 0; i < 2; i++) {
        if (ch[i].fd >= 0) close(ch[i].fd);
        for (size_t k = 0; k < ch[i].src.nsaid; k++) tbs_free_heard(&ch[i].src.said[k]);
        free(ch[i].src.said);
        free(ch[i].buf);
        free(ch[i].spans);
    }
    tb_transcript_free(&t);
    if (vad) whisper_vad_free(vad);
#ifdef TB_HAVE_VOICE
    tb_voice_close(j->voice);
    j->voice = NULL;
#endif
    if (rc == 0 && skip) {
        /* the engine does not want it written down (transcription turned off, too short) */
        tb_live_remove(&lf);
        tbs_status(j->recording, "stopped", 0, NULL);
    } else if (rc == 0 && crashed && !readable(j->recording)) {
        /* the live files are all that is left of it: kept, for somebody to look at (the sweep takes them) */
        rc = tbs_fail(j, "the recorder stopped and the recording cannot be read");
    } else if (rc == 0) {
        /* the same model, where it was going to be loaded anyway: no second load */
        if (j->ctx && !live_failed && tb_streq(j->model_path, configured) && (j->gpu || final->device == DEV_CPU)) {
            final->ctx = j->ctx;
            final->gpu = j->gpu;
            j->ctx = NULL;
        } else if (j->ctx) {
            whisper_free(j->ctx);
            j->ctx = NULL;
        }
        tb_copy(final->fixed, sizeof final->fixed, j->fixed); /* the language heard live holds */
        rc = tbs_transcribe(final);
        if (rc == 0) tb_live_remove(&lf); /* else left for a look; the sweep takes them after a day */
        tbs_close_all(final);
    }
    if (rc == 130) {
        /* before the engine's word it looks for .stopped (no pass of its own); after it, nobody will:
         * the files go */
        if (ended || crashed)
            tb_live_remove(&lf);
        else
            mark_stopped(&lf);
        tbs_status(j->recording, "stopped", 0, NULL);
    }
    free(final);
    return rc;
}
