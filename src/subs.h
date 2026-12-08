/* subs: subtitles (SRT, WebVTT, ASS) cut from a transcript. A line of speech becomes cues a screen can show:
 * short rows, two to a cue, the line's time shared out by how much each cue says. */
#ifndef TB_SUBS_H
#define TB_SUBS_H

#include <stdbool.h>
#include <stdio.h>

#include "transcript.h"

#define TB_SUB_WIDTH 42 /* characters (code points) per row */
#define TB_SUB_ROWS 2   /* rows per cue */
#define TB_SUB_MIN 1.0  /* seconds given to a line whose end <= start */

typedef struct {
    double start, end;
    int speaker;
    char *text; /* rows joined by '\n' */
    size_t prefix; /* bytes of text that are the speaker's "Name:" (a line's first cue only), else 0 */
} tb_cue;

typedef struct {
    tb_cue *v;
    size_t n, cap;
} tb_cues;

/* the lines that overlap [from, to) (to <= 0: no end; a line with end <= start counts when from <= start < to),
 * clipped to it and shifted by -from; speakers copied */
bool tb_transcript_cut(const tb_transcript *t, double from, double to, tb_transcript *out);
/* greedy wrap at spaces by code points; a word longer than width is cut at width; malloc'd, rows joined by '\n' */
char *tb_sub_wrap(const char *text, int width);
/* one cue per TB_SUB_ROWS rows of "Name: text" (prefix on a line's first cue only); a line's time is shared
 * out by the code points of each cue, boundaries rounded to the millisecond; control characters become spaces */
bool tb_cues_build(tb_cues *c, const tb_transcript *t);
void tb_cues_free(tb_cues *c);
void tb_sub_time(double s, char sep, char *out, size_t n); /* "00:01:02,500" (sep ',') / "00:01:02.500" ('.') */
bool tb_sub_write_srt(FILE *f, const tb_cues *c);
bool tb_sub_write_vtt(FILE *f, const tb_cues *c); /* "WEBVTT\n\n" first; & < > as &amp; &lt; &gt; */
void tb_sub_time_ass(double s, char *out, size_t n); /* "1:02:03.46": ASS counts in centiseconds */
/* 1280x720 ASS, burned into the shared video: style "Sub" (bottom centre, 44 px, white, black outline 3) for
 * the cues, the speaker's "Name:" in its colour ({\c&HBBGGRR&}...{\r}); style "Head" (top left, \an7 at
 * 60,50), shown for the whole length: the title 48 px in the accent, then one row per speaker who speaks
 * "● Name" in its colour, 30 px (more than four speakers share rows, so the legend never reaches the
 * waveform). '\n' -> "\N"; '{' -> U+FF5B, '}' -> U+FF5D, '\' -> U+FF3C so nothing said becomes an override
 * tag; long titles and names are cut with an ellipsis (ASS does not wrap them here) */
bool tb_sub_write_ass(FILE *f, const tb_cues *c, const tb_transcript *t, const char *title, double seconds);

#endif
