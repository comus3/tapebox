/* chunk: where the transcriber that follows a recording while it is made cuts what it has heard so
 * far into pieces for the recogniser. A piece ends in a pause once enough was said (a sentence is not
 * cut in two), in a long silence whatever was said before it, or, in speech with no pause long enough
 * (a talk, a video), TB_CHUNK_MAX after it started, at the quietest moment of its last TB_CHUNK_QUIET
 * seconds (between two words, where there is one): the first live words then come within seconds, not
 * after half a minute. Only the live pass cuts like this; the full pass at the end does not. Pure: no
 * model, the sound only as samples. */
#ifndef TB_CHUNK_H
#define TB_CHUNK_H

#include <stdbool.h>
#include <stddef.h>

#define TB_CHUNK_SPEECH 8.0  /* seconds of speech before a pause may end a chunk */
#define TB_CHUNK_PAUSE 0.6   /* the shortest pause that ends one */
#define TB_CHUNK_HOLD 2.0    /* a silence this long ends one however little was said: nothing is held back */
#define TB_CHUNK_MAX 12.0    /* a chunk never waits for more than this */
#define TB_CHUNK_QUIET 2.0   /* ...and with no pause, ends at the quietest moment of its last this-many seconds */
#define TB_LIVE_MAX_LAG 120.0 /* further behind the recording than this: skip ahead */

typedef struct {
    double start, end;
} tb_vspan; /* speech, seconds from the buffer's start, sorted */

/* where to cut the buffered `have` seconds: 0 = wait for more; `have` when ended and no pause ends a
 * chunk earlier. pcm: the buffered sound (`rate` samples a second, at least `have` seconds), where the
 * quietest moment is looked for when no pause comes in time; NULL: cut at TB_CHUNK_MAX itself. */
double tb_chunk_cut(const tb_vspan *speech, size_t n, const float *pcm, int rate, double have, bool ended);
/* the middle of the quietest 20 ms of pcm between from and to (seconds); from when there is no sound
 * there */
double tb_chunk_quietest(const float *pcm, int rate, double from, double to);
/* seconds of speech before upto */
double tb_chunk_speech(const tb_vspan *speech, size_t n, double upto);
/* recorded - done > TB_LIVE_MAX_LAG: true, and skip_to = recorded */
bool tb_live_behind(double done, double recorded, double *skip_to);

#endif
