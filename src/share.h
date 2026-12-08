/* share: `tapebox share FILE`: what to hand to somebody who was not there, made from a recording and its
 * transcript, written next to the recording (or into --out): a page that plays it with the transcript in step
 * (HTML, one file, nothing fetched), a video for chats (MP4 made by ffmpeg, the subtitles burned in) and
 * subtitles (SRT, WebVTT). */
#ifndef TB_SHARE_H
#define TB_SHARE_H

#include <stdbool.h>
#include <stdio.h>

#include "util.h"

enum { TB_SHARE_HTML = 1u, TB_SHARE_VIDEO = 2u, TB_SHARE_SUBS = 4u };

/* the command line, in the order the README lists it */
#define TB_SHARE_USAGE "tapebox share FILE [--html] [--video] [--subtitles] [--from T] [--to T] [--out DIR] [--open] [--json]"

typedef struct {
    const char *file, *out_dir;
    unsigned kinds; /* 0: all that are possible */
    bool json, open, help; /* help: --help was asked: print the usage, make nothing */
    double from, to;
} tb_share_opts;

bool tb_share_parse(int argc, char **argv, tb_share_opts *o, char *why, size_t n); /* argv after "share" */

typedef struct {
    char kind[8];
    char path[TB_PATH];
    long long bytes;
} tb_share_made; /* kind: html video srt vtt */
typedef struct {
    char kind[8];
    char why[256];
} tb_share_skip;
typedef struct {
    char recording[TB_PATH];
    bool transcript;
    tb_share_made made[4];
    int nmade;
    tb_share_skip skipped[4];
    int nskipped;
    char notes[4][320];
    int nnotes;
    char error[512]; /* "" unless the run failed */
} tb_share_report;

void tb_share_report_json(const tb_share_report *r, FILE *f); /* one line, then '\n' */
int tb_share_exit_code(const tb_share_report *r);            /* error 1, any skipped 2, else 0 */
/* DIR/STEM.EXT, or DIR/STEM (A-B).EXT for a range, A and B as tb_clock with ':' replaced by '.' */
bool tb_share_out_name(const char *dir, const char *stem, double from, double to, const char *ext, char *out, size_t n);
/* NULL when this ffmpeg can make the video, else what it lacks ("libx264", "the aac encoder", "the mov_text
 * encoder", "the subtitles filter (libass)", "the showwavespic filter", then "the NAME filter" for the other
 * filters the frame uses, such as gradients from FFmpeg 4.4); the arguments are the outputs of
 * `ffmpeg -filters` and `ffmpeg -encoders` */
const char *tb_ffmpeg_lacks(const char *filters, const char *encoders);
#define TB_SHARE_CHAT_BYTES (10LL * 1024 * 1024) /* Discord's free upload limit */
/* "" when bytes <= TB_SHARE_CHAT_BYTES, else "NAME is 14.2 MB, over the 10 MB many chats take: share a part
 * with --from MM:SS --to MM:SS" (MB of 2^20 bytes, as the chats count them) */
void tb_share_size_note(const char *name, long long bytes, char *out, size_t n);
int tb_share_main(int argc, char **argv);

#endif
