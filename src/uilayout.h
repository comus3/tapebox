/* uilayout: where the terminal UI's panels go for a window size. Tiled windows get any shape, so the class is
 * chosen by width AND height, and inside it each column is filled by priority: the panels that matter most get
 * their rows first, the others come in as the height allows, and what does not fit is left out (or reached
 * by tabs). Pure arithmetic: no drawing, no allocation. Every shown rectangle lies inside the screen and no two
 * overlap. */
#ifndef TB_UILAYOUT_H
#define TB_UILAYOUT_H

#include <stdbool.h>

#include "term.h"

/*   TINY     w < 60 or h < 18: one card (the state, the clock, the microphone's meter)
 *   NARROW   w < 90 (tall-narrow): one column, deck, mixer as bars, recordings, transcript, resources by
 *            priority; tabs when the four first do not fit (the short ones, 60-89 x 18-29)
 *   SHORT    h < 30, w >= 90 (wide-short): a row deck | mixer as bars | mix; recordings and transcript side by
 *            side under it, or by tabs when there is no room
 *   MEDIUM   two columns (deck, recordings, transcript | logo, mix, mixer, resources as the height allows)
 *   LARGE    w >= 150 and h >= 45: the logo over the deck and the recordings | mix, mixer, transcript, resources
 *   HUGE     w >= 220 and h >= 60: three columns: logo, deck, resources | the big mix (time axis, a lane per
 *            channel) and tall meters | recordings and transcript */
enum tb_size { TB_TINY, TB_NARROW, TB_SHORT, TB_MEDIUM, TB_LARGE, TB_HUGE };
enum tb_panel { TB_P_HEADER, TB_P_LOGO, TB_P_DECK, TB_P_MIX, TB_P_MIXER, TB_P_RECS, TB_P_TRANSCRIPT, TB_P_RES, TB_P_FOOTER, TB_P_COUNT };

typedef struct {
    enum tb_size size;
    tb_rect p[TB_P_COUNT];
    bool shown[TB_P_COUNT];
    int tab;         /* 0 deck, 1 mixer, 2 recordings, 3 transcript: what the tabs show (when `tabs`) */
    bool tabs;       /* not everything fits: the header's second row is a tab strip */
    bool mixer_rows; /* the mixer is drawn as horizontal bars, a row or two per channel */
    bool big_mix;    /* the mix has a time axis and a lane per channel */
} tb_layout;

/* tiny: only p[TB_P_HEADER] is shown, and it is the whole screen (the card) */
void tb_layout_compute(tb_layout *l, int w, int h, int tab);
/* the screen moves by itself (an animated logo is on it): worth 30 frames a second while it is seen */
bool tb_layout_animated(const tb_layout *l);

/* One panel's wish in a column. prio: 1 first. opt: shown only when every panel kept before it (by priority)
 * can have its preferred height; others are kept while their minimum heights fit. grow: the share of the rows
 * left over once everyone has its preferred height (0: stays there). */
typedef struct {
    enum tb_panel panel;
    int prio, min, pref, grow;
    bool opt;
} tb_wish;
/* Stacks the wishes top to bottom in col, in the order given, and marks them shown; returns the rows used. */
int tb_stack_panels(tb_layout *l, tb_rect col, const tb_wish *w, int n);

#endif
