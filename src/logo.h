/* logo: tapebox's animated logo. The big one is a spinning 3D cassette drawn like donut.c (surface points,
 * rotated and projected, a z-buffer, a luminance ramp, coloured by the light along coolterm's gradient) with its
 * reels turning inside, over the TAPEBOX block wordmark with a travelling gradient wave. Smaller rectangles get a
 * smaller cassette and a spaced one-line name, then a one-line spinner, then a still glyph.
 * Pure: the picture is a function of `now` (seconds, the caller's clock) and the state only, so a frame can be
 * drawn again identically and tested; nothing allocates (the canvas is on the stack), everything is clipped to r. */
#ifndef TB_LOGO_H
#define TB_LOGO_H

#include <stdbool.h>

#include "status.h"
#include "term.h"

#define TB_LOGO_CASSETTE_W 46 /* the biggest cassette, cells */
#define TB_LOGO_CASSETTE_H 17
#define TB_LOGO_WORD_W 41     /* the block wordmark: 7 letters of 5 columns, a column between */
#define TB_LOGO_WORD_H 5

enum tb_logo_form {
    TB_LOGO_NONE,   /* nothing fits */
    TB_LOGO_GLYPH,  /* ◉▸◉, still */
    TB_LOGO_LINE,   /* a spinner and the gradient name on one line */
    TB_LOGO_MEDIUM, /* a 30x11 cassette over a spaced T A P E B O X */
    TB_LOGO_LARGE,  /* a cassette up to 46x17 over the 5-row wordmark */
};
/* the form a w x h rectangle gets: LARGE from 41x13, MEDIUM from 30x12, LINE from 9x1, GLYPH from 3x1 */
enum tb_logo_form tb_logo_form(int w, int h);
/* the rows a form uses at most, and its width (for the layout) */
int tb_logo_rows(enum tb_logo_form f);
int tb_logo_cols(enum tb_logo_form f);
/* the form moves (the window then draws 30 frames a second while it is seen) */
bool tb_logo_animated(enum tb_logo_form f);

/* Draws the form that fits r, centred in it. Idle: a slow spin; recording: faster, red reels and a red-tinted
 * rim (level 0..1 brightens the reels); paused: it rocks to and fro facing you. */
void tb_logo_draw(tb_term *t, tb_rect r, double now, enum tb_state st, float level);

#endif
