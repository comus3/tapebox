/* recs: the recordings of a folder for the terminal UI: the list (per-channel files hang under their
 * recording, transcripts are found by name), the renames and copies planned without overwriting
 * anything, and what the transcriber at work says. The rules are those of the other window's list
 * (the same folder must read the same in both). */
#ifndef TB_RECS_H
#define TB_RECS_H

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

#define TB_REC_MAX 1024
#define TB_MOVE_MAX 6 /* a recording, its 3 per-channel files, its transcript's json and text */

typedef struct {
    char path[TB_PATH], name[256], ext[8]; /* name: without folder and extension; ext: "flac" */
    double mtime;
    long long size;
    double seconds; /* < 0: not known (the scan never opens a file) */
    bool stems;
    char stem_path[3][TB_PATH]; /* the per-channel files, sorted by name; unused ones are "" */
    char transcript[TB_PATH];   /* NAME.transcript.json when there is one for this file, else "" */
} tb_rec;

typedef struct {
    tb_rec *items; /* TB_REC_MAX, allocated once by tb_recs_init */
    int n;
} tb_recs;

bool tb_recs_init(tb_recs *r);
void tb_recs_free(tb_recs *r);
/* the sound files of `folder`, newest first (ties by name); `writing`: the file a recording is writing
 * (it and its per-channel files are left out; "" or NULL for none). Returns the count, -1 when the
 * folder cannot be read. Past TB_REC_MAX files the newest are kept. No memory is allocated. */
int tb_recs_scan(tb_recs *r, const char *folder, const char *writing);
/* path is `writing` or one of its per-channel files: a file still being written ("" or NULL: none is) */
bool tb_recs_is_writing(const char *path, const char *writing);

typedef struct {
    char from[TB_PATH], to[TB_PATH];
} tb_move;
/* The moves that give `rec` a new name: the recording, its per-channel files, its transcript (json and
 * text). The name is tidied the way the other window does (control characters dropped, '/' becomes '-',
 * spaces and dots trimmed at both ends). false and `why` when the name is empty or too long (over 120
 * bytes) or a target is already there; true with 0 moves when the name is the one it has. */
bool tb_recs_rename_plan(const tb_rec *rec, const char *new_name, tb_move *moves, int *nmoves, char *why, size_t n);
/* where "save a copy" writes: NAME.fmt in the recording's folder, NAME (2).fmt ... never an existing file */
bool tb_recs_copy_target(const tb_rec *rec, const char *fmt, char *out, size_t n);

typedef struct {
    char recording[TB_PATH], state[16], msg[200];
    int percent;
    long pid;
    double seconds_done, seconds_recorded; /* 0 unless state is "live" */
} tb_scribe_info;
/* RUN_DIR/scribe.json; false (and *out all zero) when absent, malformed, or "working"/"live" with a process that is
 * not a live tapebox-scribe */
bool tb_scribe_read(const char *run_dir, tb_scribe_info *out);
/* is this pid a running tapebox-scribe (a "failed" that is followed by the full pass has its process still) */
bool tb_scribe_alive(long pid);

/* RUN_DIR/scribe.json: the recording being written down (its path), state ("working", "done", "failed",
 * "stopped"), percent 0..100 and a message. false when there is none, or when it says "working" but
 * its process is gone (a transcriber that died). */
bool tb_scribe_status(const char *run_dir, char *recording, size_t rn, char *state, size_t sn, int *percent, char *msg, size_t mn);

/* the same, and the transcriber's process id too (0 when the file does not say): what stopping it needs */
bool tb_scribe_status_pid(const char *run_dir, char *recording, size_t rn, char *state, size_t sn, int *percent, char *msg, size_t mn, long *pid);

#endif
