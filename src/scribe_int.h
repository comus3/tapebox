/* scribe_int.h: what the two halves of tapebox-scribe share: scribe.c (a finished recording, the
 * commands) and follow.c (a recording followed while it is made, from the engine's live tap). */
#ifndef TB_SCRIBE_INT_H
#define TB_SCRIBE_INT_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>

#include "audio.h"
#include "cluster.h"
#include "known.h"
#include "util.h"
#ifdef TB_HAVE_VOICE
#include "voice.h"
#endif

struct whisper_context;

#define MAX_VOICES 16

enum { SRC_MIC, SRC_CALL, SRC_OTHER, SRC_MIX, SRC_COUNT };
enum { DEV_AUTO, DEV_GPU, DEV_CPU };
#define VOICES_AUTO (-1)

typedef struct {
    double start, end;
    char *text;
} word;

/* one sentence as the recogniser returned it */
typedef struct {
    double start, end;
    char *text;
    word *words;
    size_t nwords, cap;
} heard;

typedef struct {
    int kind;
    char path[TB_PATH];
    tb_audio *audio;
    double seconds;
    heard *said;
    size_t nsaid, said_cap;
    tb_span *spans; /* the pieces a voice was read from, in order */
    float *voices;  /* one row per piece */
    size_t nspans, spans_cap;
    double speech;  /* seconds somebody speaks */
    int count;      /* voices told apart */
    float *middle;  /* what each of them sounds like: count rows (NULL: nobody listened) */
    int who[MAX_VOICES]; /* the remembered voice each of them is (an index into the job's list), or -1 */
} source;

typedef struct {
    /* asked for */
    const char *recording, *language, *model, *prompt, *me;
    int device, voices;
    bool events, other, keep_echo, verbose;
    bool follow;     /* --follow: the recording is still being made; written down from the engine's live tap */
    long engine_pid; /* --engine-pid: the engine that makes it */
    double block;
    /* found */
    char model_path[TB_PATH], vad_path[TB_PATH], voice_path[TB_PATH], model_name[64];
    source src[SRC_COUNT];
    int nsrc;
    struct whisper_context *ctx;
#ifdef TB_HAVE_VOICE
    tb_voice *voice;
#endif
    size_t dim;
    tb_knowns known; /* the voices somebody named and had remembered */
    bool voice_broken; /* the speaker model failed: no voices told apart from then on */
    int threads;
    bool gpu;
    const char *style; /* a few punctuated words the recogniser is shown first, once it was caught without punctuation */
    char said_first[640]; /* what the recogniser is shown first: the style, then the words to expect */
    char fixed[16];    /* the language, once enough speech was heard to trust what was detected */
    char detected[16]; /* the first language detected */
    char run_lang[16]; /* live: the language of the last chunks... */
    double run_speech; /* ...and the seconds of speech heard in it in a row */
    /* where the work stands */
    double total, before; /* seconds of sound to go through; of the sources already done */
    double block_at, block_len;
    const source *now;
    int shown;
} job;

extern volatile sig_atomic_t tbs_stop_asked;

/* RUN_DIR/scribe.json: where the transcription stands (see scribe.c) */
void tbs_status(const char *recording, const char *state, int percent, const char *msg);
/* the same while a recording is followed: state "live", how far it is written down and recorded */
void tbs_status_live(const char *recording, double seconds_done, double seconds_recorded, const char *msg);
/* says what went wrong (stderr, the status file, an event); returns 1 */
int tbs_fail(const job *j, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void tbs_note(const job *j, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
bool tbs_find_models(job *j);
/* one transcriber at a time; false: asked to stop while waiting */
bool tbs_take_turn(const job *j);
/* lets the turn go before the end (a follower that only waits for the full pass) */
void tbs_give_turn(void);
/* a graphics card with room for this model now */
bool tbs_card_has_room(const char *model_path);
/* from j->model_path and j->device */
bool tbs_open_recogniser(job *j);
/* one block of a source through the recogniser: its sentences are added to s->said */
bool tbs_transcribe_block(job *j, source *s, const float *block, size_t n, double at);
/* the full pass over a finished recording; the turn and the recogniser are taken over when the job
 * already has them (a follower ending in it) */
int tbs_transcribe(job *j);
void tbs_close_all(job *j);
void tbs_free_heard(heard *h);
/* follow.c: the recording while it is made */
int tbs_follow(job *j);

#endif
