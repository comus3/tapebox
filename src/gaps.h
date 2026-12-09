/* gaps: speech the recogniser skipped. Whisper sometimes returns nothing for a stretch where somebody
 * speaks (sparse, noisy speech, most of all after it was shown a style prompt). The voice activity
 * detector knows where the speech is; the sentences returned say what was covered; what is left is
 * worth a second look. Pure: times only. */
#ifndef TB_GAPS_H
#define TB_GAPS_H

#include <stdbool.h>
#include <stddef.h>

#define TB_GAP_MIN 1.5 /* less speech than this left uncovered is not worth another pass */

typedef struct {
    double start, end;
} tb_stretch; /* a stretch of time in seconds */

/* The parts of `speech` (sorted, not overlapping) that no stretch of `covered` (sorted by start, may
 * overlap) reaches. Pieces with no covered stretch between them are one span (from the first one's
 * start to the last one's end), kept when they hold at least `min` seconds of speech together. Into
 * out (room for as many as there are speech and covered stretches, plus one); returns how many. */
size_t tb_gaps_missed(const tb_stretch *speech, size_t nspeech, const tb_stretch *covered, size_t ncovered, double min,
                      tb_stretch *out, size_t max);

#endif
