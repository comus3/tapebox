#include "gaps.h"

size_t tb_gaps_missed(const tb_stretch *speech, size_t nspeech, const tb_stretch *covered, size_t ncovered, double min,
                      tb_stretch *out, size_t max)
{
    /* first the pieces of speech nothing covers... */
    size_t count = 0;
    for (size_t i = 0; i < nspeech; i++) {
        double at = speech[i].start, end = speech[i].end;
        for (size_t k = 0; k < ncovered && at < end; k++) {
            if (covered[k].end <= at) continue;
            if (covered[k].start >= end) break;
            if (covered[k].start > at && count < max) out[count++] = (tb_stretch){.start = at, .end = covered[k].start};
            if (covered[k].end > at) at = covered[k].end;
        }
        if (end > at && count < max) out[count++] = (tb_stretch){.start = at, .end = end};
    }
    /* ...then runs of them with no covered stretch in between (sparse words with silence around them,
     * which the recogniser skipped together): kept when together they hold `min` seconds of speech */
    size_t kept = 0;
    for (size_t i = 0; i < count;) {
        double heard = out[i].end - out[i].start;
        size_t last = i;
        for (size_t next = i + 1; next < count; next++) {
            bool between = false;
            for (size_t k = 0; k < ncovered && !between; k++)
                between = covered[k].start < out[next].start && covered[k].end > out[last].end;
            if (between) break;
            heard += out[next].end - out[next].start;
            last = next;
        }
        if (heard >= min) out[kept++] = (tb_stretch){.start = out[i].start, .end = out[last].end};
        i = last + 1;
    }
    return kept;
}
