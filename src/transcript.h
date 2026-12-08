/* transcript: what was said in a recording, by whom and when. Lines with a time and a speaker, kept
 * as JSON next to the recording (NAME.transcript.json: what programs read, and where a speaker's name
 * is changed) and as plain text to read (NAME.txt, always written from the JSON's content). */
#ifndef TB_TRANSCRIPT_H
#define TB_TRANSCRIPT_H

#include <stdbool.h>
#include <stddef.h>

#define TB_SPEAKER_MAX 24
#define TB_SPEAKER_DIM 512 /* the longest picture of a voice kept */

typedef struct {
    char id[24];     /* "mic", "call-2", "voice-1": what a line points at, never changes */
    char name[96];   /* what is shown: "Me", "Call 2", or what somebody typed */
    char source[16]; /* where the voice was heard: mic, call, other, mix */
    double seconds;  /* how long it speaks */
    bool known;      /* the name comes from the remembered voices (known.h) */
    float *voice;    /* what the voice sounds like (voice.h): dim values of length 1; NULL: nobody listened */
    size_t dim;
} tb_speaker;

typedef struct {
    double start, end; /* seconds from the start of the recording */
    int speaker;       /* index into speakers */
    char *text;
} tb_line;

typedef struct {
    char recording[256];     /* the file name of the recording */
    char language[16];       /* "fr"; "" when unknown */
    char language_name[32];  /* "French" */
    char model[64];          /* what recognised the speech */
    char made[40];           /* when, "2026-12-08 01:23" */
    double seconds;          /* the recording's length */
    size_t dropped;          /* lines left out: sentences the recogniser makes up over noise, loops */
    size_t echoes;           /* lines left out: the call, heard again by the microphone */
    bool live;               /* written while the recording is still made: what was said so far */
    tb_speaker speakers[TB_SPEAKER_MAX];
    int nspeakers;
    tb_line *lines;
    size_t nlines, cap;
} tb_transcript;

void tb_transcript_init(tb_transcript *t);
void tb_transcript_free(tb_transcript *t);
/* the speaker with this id, added when new (name and source are then set); -1 when the table is full */
int tb_transcript_speaker(tb_transcript *t, const char *id, const char *name, const char *source);
/* false when the text is empty once tidied (nothing is added) or memory ran out */
bool tb_transcript_add(tb_transcript *t, double start, double end, int speaker, const char *text);
/* by start time; lines that start together keep their order */
void tb_transcript_sort(tb_transcript *t);
/* leaves out what the recogniser invents (subtitle credits over noise, one sentence in a loop); sorted lines */
void tb_transcript_clean(tb_transcript *t);
/* leaves out the lines of source `in` that say again what source `of` says at that moment (the call
 * coming out of loudspeakers into the microphone); sorted lines */
void tb_transcript_drop_echo(tb_transcript *t, const char *of, const char *in);
/* the speakers' speaking time; a speaker no line points at leaves the table */
void tb_transcript_tally(tb_transcript *t);
bool tb_transcript_rename(tb_transcript *t, const char *id, const char *name);
/* what the speaker's voice sounds like, copied; false: out of memory or more values than a voice has */
bool tb_transcript_set_voice(tb_transcript *t, int speaker, const float *voice, size_t dim);

/* both write beside the file first, then move into place */
bool tb_transcript_write_json(const tb_transcript *t, const char *path, char *err, size_t errlen);
bool tb_transcript_write_text(const tb_transcript *t, const char *path, char *err, size_t errlen);
bool tb_transcript_read_json(tb_transcript *t, const char *path, char *err, size_t errlen);

/* do the words of `said` come, in their order, from `heard`? 0 (nothing) .. 1 (all of them) */
double tb_words_echo(const char *said, const char *heard);

#endif
