/* cassette: the deck's tape gimmick. Two reels whose spokes turn with the level, the tape moving from the
 * left reel to the right as the recording grows (one full tape = 1 hour), a window with the name and time.
 * Pure drawing: no allocation, clipped to its rectangle. */
#ifndef TB_CASSETTE_H
#define TB_CASSETTE_H

#include <stdbool.h>

#include "status.h"
#include "term.h"

/* r.w >= 44 and r.h >= 13 draws the detailed cassette (13 rows), r.h >= 9 and r.w >= 30 the whole cassette (9 rows);
 * smaller rectangles get a flat one-to-three line version.
 * tape: 0..1 (the part wound on the right reel); rec_lamp_on: the caller blinks it. */
void tb_cassette_draw(tb_term *t, tb_rect r, float angle, float tape, bool rec_lamp_on, const char *name, const char *clock);
/* The reel angle after dt seconds: still when idle, speed set by the level while recording, a slow
 * back-and-forth when paused (a function of `now`, the caller's clock in seconds: this is pure). The
 * spokes are 4 positions per turn, so the angle is in quarter turns. */
float tb_cassette_advance(float angle, float level01, enum tb_state st, double dt, double now);

#endif
