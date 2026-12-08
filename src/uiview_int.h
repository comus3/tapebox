/* uiview_int: what the panel files of the view share. Not for other modules. */
#ifndef TB_UIVIEW_INT_H
#define TB_UIVIEW_INT_H

#include "uicolor.h"
#include "uiview.h"

void tbv_hit(tb_hits *hits, tb_rect r, enum tb_hit_kind kind, int index);
/* for popups: may use the slots the panels leave free, so a popup's regions are never the ones dropped */
void tbv_hit_top(tb_hits *hits, tb_rect r, enum tb_hit_kind kind, int index);
tb_rect tbv_inner(tb_rect r);
bool tbv_in(tb_rect r, int x, int y);
/* gradient text, one character at a time; returns the cells written */
int tbv_gtext(tb_term *t, tb_rect clip, int x, int y, const char *s, tb_rgb from, tb_rgb to, uint8_t attr);
/* copies whole characters while they fit in `cells` display cells */
void tbv_copy_cells(char *dst, size_t n, const char *src, int cells);
/* the same, but text that does not fit ends in an ellipsis, cut at a word boundary where there is one */
void tbv_ellipsize(char *dst, size_t n, const char *src, int cells);
void tbv_clear(tb_term *t, tb_rect r);
void tbv_size_text(long long bytes, char *out, size_t n);
/* a panel frame; `focused` gives it the bright heavy border and a "▸" before the title */
void tbv_box(tb_term *t, tb_rect r, const char *title, const char *extra, bool focused);
/* the name of a mixer strip */
const char *tbv_strip_name(int i);

/* big: the time axis and a lane per channel under the mix */
void tbv_mix_draw(tb_term *t, tb_rect r, const tb_view *v, bool big);
/* rows: the strips as horizontal bars, one or two rows each (short and narrow screens) */
void tbv_mixer_draw(tb_term *t, tb_rect r, const tb_view *v, tb_hits *hits, bool rows);
void tbv_res_draw(tb_term *t, tb_rect r, const tb_view *v);
void tbv_recs_draw(tb_term *t, tb_rect r, tb_view *v, tb_hits *hits);
void tbv_transcript_draw(tb_term *t, tb_rect r, tb_view *v, tb_hits *hits);

#endif
