/* chunk: see chunk.h. */
#include "chunk.h"

/* the times are sums and differences of seconds: a pause of exactly 0.6 s must not miss by a rounding */
#define EPS 1e-6

#define QUIET_WINDOW 0.02 /* s: about a syllable's smallest part; the gap between two words is longer */
#define QUIET_HOP 0.01

double tb_chunk_quietest(const float *pcm, int rate, double from, double to)
{
    if (!pcm || rate <= 0 || !(to > from) || from < 0.0) return from;
    size_t win = (size_t)(QUIET_WINDOW * rate), hop = (size_t)(QUIET_HOP * rate);
    if (win == 0) win = 1;
    if (hop == 0) hop = 1;
    size_t a = (size_t)(from * rate), b = (size_t)(to * rate);
    if (b < a + win) return from;
    double best = -1.0;
    size_t at = a;
    for (size_t s = a; s + win <= b; s += hop) {
        double e = 0.0;
        for (size_t k = s; k < s + win; k++) e += (double)pcm[k] * (double)pcm[k];
        /* the latest of equally quiet moments: the chunk as long as it may be */
        if (best < 0.0 || e <= best) {
            best = e;
            at = s;
        }
    }
    return (double)(at + win / 2) / rate;
}

double tb_chunk_cut(const tb_vspan *speech, size_t n, const float *pcm, int rate, double have, bool ended)
{
    double said = 0.0;
    for (size_t i = 0; i < n; i++) {
        said += speech[i].end - speech[i].start;
        /* after enough speech a short pause ends the chunk; before that only a long silence does, so
         * that a few words followed by nothing (a pause, somebody listening) are not held back */
        double need = said >= TB_CHUNK_SPEECH - EPS ? TB_CHUNK_PAUSE : TB_CHUNK_HOLD;
        if (i + 1 < n) {
            if (speech[i + 1].start - speech[i].end >= need - EPS) return (speech[i].end + speech[i + 1].start) / 2.0;
        } else if (have - speech[i].end >= need - EPS) {
            /* the pause after the last words: only once the whole of it is heard (it may go on) */
            return speech[i].end + TB_CHUNK_PAUSE / 2.0;
        }
    }
    if (have >= TB_CHUNK_MAX) return pcm ? tb_chunk_quietest(pcm, rate, TB_CHUNK_MAX - TB_CHUNK_QUIET, TB_CHUNK_MAX) : TB_CHUNK_MAX;
    return ended ? have : 0.0;
}

double tb_chunk_speech(const tb_vspan *speech, size_t n, double upto)
{
    double said = 0.0;
    for (size_t i = 0; i < n && speech[i].start < upto; i++) said += (speech[i].end < upto ? speech[i].end : upto) - speech[i].start;
    return said;
}

bool tb_live_behind(double done, double recorded, double *skip_to)
{
    if (recorded - done <= TB_LIVE_MAX_LAG) return false;
    *skip_to = recorded;
    return true;
}
