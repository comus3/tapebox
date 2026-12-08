/* term: the terminal UI's renderer. Two cell grids (what the terminal shows / what we want it to show),
 * a frame writes only the cells that changed into one preallocated buffer, plus drawing helpers.
 * Pure: it never touches a file descriptor (tty.c does). Nothing here allocates after init/resize. */
#ifndef TB_TERM_H
#define TB_TERM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct { uint8_t r, g, b; } tb_rgb;
enum { TB_A_BOLD = 1, TB_A_DIM = 2, TB_A_UNDER = 4, TB_A_REVERSE = 8 };
/* ch: one UTF-8 character, "" = the right half of a wide character (never written on its own) */
typedef struct { char ch[5]; tb_rgb fg, bg; uint8_t attr; bool bg_set; } tb_cell;
typedef struct { int w, h; tb_cell *cells; } tb_grid;
typedef struct {
    tb_grid front, back;
    char *out;                 /* the last frame's bytes (NUL-terminated for the tests' sake) */
    size_t out_cap, out_len;
    tb_rgb default_bg;         /* what "no background" looks like, for callers that mix colours with it */
    bool full;                 /* next frame repaints everything (first frame, after a resize) */
} tb_term;

typedef struct { int x, y, w, h; } tb_rect;

bool tb_term_init(tb_term *t, int w, int h);      /* allocates; false on OOM or a silly size */
bool tb_term_resize(tb_term *t, int w, int h);    /* reallocates, forces a full redraw; on failure t is unchanged */
void tb_term_free(tb_term *t);
void tb_term_clear(tb_term *t);                   /* back buffer to spaces, transparent bg */
/* Writes the diff back->front into t->out (CSI ?2026h ... ?2026l, cursor moves, SGR coalesced), makes
 * front equal back (back is kept: drawing on top of the last frame works), returns the byte count. */
size_t tb_term_frame(tb_term *t);

/* drawing into back, all clipped to the grid and to the clip rect */
void tb_put(tb_term *t, int x, int y, const char *utf8, tb_rgb fg, uint8_t attr);
int  tb_text(tb_term *t, tb_rect clip, int x, int y, const char *utf8, tb_rgb fg, uint8_t attr); /* cells written */
void tb_fill_bg(tb_term *t, tb_rect r, tb_rgb bg);
void tb_box(tb_term *t, tb_rect r, tb_rgb border, const char *title, tb_rgb title_from, tb_rgb title_to); /* ╭╮╰╯ */
/* the same with heavy lines and corners (┏┓┗┛━┃), for a panel that has focus */
void tb_box_ex(tb_term *t, tb_rect r, tb_rgb border, const char *title, tb_rgb title_from, tb_rgb title_to, bool heavy);
tb_rgb tb_grad(float t);                          /* coolterm's stops, t clamped to 0..1 */
tb_rgb tb_mix(tb_rgb a, tb_rgb b, float t);
/* braille: values 0..1, one per dot column (2 per cell), area filled from the bottom; the colour callback
 * gets the cell's height (0 bottom .. 1 top); a NULL callback colours by tb_grad */
void tb_braille_area(tb_term *t, tb_rect r, const float *v, int n, tb_rgb (*color)(float, void *), void *ctx);
void tb_vbar(tb_term *t, tb_rect r, float fill, tb_rgb (*color)(float, void *), void *ctx); /* eighths ▁..█ */
void tb_hbar(tb_term *t, tb_rect r, float fill, tb_rgb fg);                             /* eighths ▏..█ */
int  tb_utf8_cells(const char *s);                /* display cells (East Asian wide = 2, combining = 0) */

#endif
