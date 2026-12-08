#include "uilayout.h"

#include <string.h>

#include "logo.h"

#define MAXW 8

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int tb_stack_panels(tb_layout *l, tb_rect col, const tb_wish *w, int n)
{
    if (n > MAXW) n = MAXW;
    int H = col.h, height[MAXW] = {0}, order[MAXW];
    bool kept[MAXW] = {false};
    /* by priority (a stable sort: equal priorities keep the order given) */
    for (int i = 0; i < n; i++) order[i] = i;
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && w[order[j]].prio < w[order[j - 1]].prio; j--) {
            int s = order[j];
            order[j] = order[j - 1];
            order[j - 1] = s;
        }
    int summin = 0, sumpref = 0;
    for (int k = 0; k < n; k++) {
        const tb_wish *x = &w[order[k]];
        if (col.w <= 0 || x->min <= 0) continue;
        int need = (x->opt ? sumpref : summin) + x->min;
        if (need > H) continue;
        kept[order[k]] = true;
        summin += x->min;
        sumpref += imax(x->min, x->pref);
    }
    int left = H;
    for (int i = 0; i < n; i++)
        if (kept[i]) {
            height[i] = w[i].min;
            left -= height[i];
        }
    for (int k = 0; k < n && left > 0; k++) { /* up to the preferred heights, most important first */
        int i = order[k];
        if (!kept[i]) continue;
        int add = imin(left, imax(0, w[i].pref - height[i]));
        height[i] += add;
        left -= add;
    }
    int grow = 0;
    for (int i = 0; i < n; i++)
        if (kept[i]) grow += imax(0, w[i].grow);
    if (grow > 0 && left > 0) { /* the rest by weight; the remainder of the division to the first growing one */
        int share = left, first = -1;
        for (int i = 0; i < n; i++) {
            if (!kept[i] || w[i].grow <= 0) continue;
            if (first < 0) first = i;
            int add = share * w[i].grow / grow;
            height[i] += add;
            left -= add;
        }
        if (first >= 0) {
            height[first] += left;
            left = 0;
        }
    }
    int y = col.y;
    for (int i = 0; i < n; i++) {
        if (!kept[i]) continue;
        l->p[w[i].panel] = (tb_rect){col.x, y, col.w, height[i]};
        l->shown[w[i].panel] = true;
        y += height[i];
    }
    return y - col.y;
}

static void place(tb_layout *l, enum tb_panel p, tb_rect r)
{
    if (r.w <= 0 || r.h <= 0) return;
    l->p[p] = r;
    l->shown[p] = true;
}

/* rows 1 .. h-3 (2 .. with tabs) hold the panels: one blank row stays above the footer rule; columns 2 .. w-3,
 * a blank column on each side inside the frame */
static tb_rect body(const tb_layout *l, int w, int h)
{
    int top = l->tabs ? 2 : 1;
    return (tb_rect){2, top, w - 4, h - 2 - top};
}

static void narrow(tb_layout *l, int w, int h)
{
    l->mixer_rows = true;
    tb_rect all = body(l, w, h);
    /* the four that the tabs would show must fit at their smallest: else tabs */
    if (all.h >= 4 + 6 + 5 + 5) {
        const tb_wish col[] = {
            {TB_P_DECK, 1, 4, 9, 0, false},   {TB_P_MIXER, 2, 6, 11, 0, false},  {TB_P_MIX, 6, 4, 6, 1, true},
            {TB_P_RECS, 3, 5, 8, 3, false},   {TB_P_TRANSCRIPT, 4, 5, 8, 2, false}, {TB_P_RES, 5, 4, 8, 0, true},
        };
        tb_stack_panels(l, all, col, (int)(sizeof col / sizeof col[0]));
        return;
    }
    l->tabs = true;
    all = body(l, w, h);
    switch (l->tab) {
    case 0: {
        /* the deck's useful heights: 15 with the whole cassette, 9 with the flat one (no blank rows) */
        int deck = all.h - 4 >= 15 ? 15 : 9;
        const tb_wish col[] = {{TB_P_DECK, 1, 4, deck, 0, false}, {TB_P_MIX, 2, 4, 6, 1, false}};
        tb_stack_panels(l, all, col, 2);
        break;
    }
    case 1: {
        const tb_wish col[] = {{TB_P_MIX, 2, 4, 6, 1, false}, {TB_P_MIXER, 1, 6, 11, 0, false}};
        tb_stack_panels(l, all, col, 2);
        break;
    }
    case 2: place(l, TB_P_RECS, all); break;
    default: place(l, TB_P_TRANSCRIPT, all); break;
    }
}

/* deck | mixer | mix in one row */
static void top_row(tb_layout *l, tb_rect row)
{
    int dw = clampi(row.w * 30 / 100, 34, 46);
    int mw = clampi(row.w * 40 / 100, 44, 70);
    int rest = row.w - dw - mw - 2;
    if (rest < 14) { /* no room for the mix: the mixer takes it */
        mw = row.w - dw - 1;
        rest = 0;
    }
    place(l, TB_P_DECK, (tb_rect){row.x, row.y, dw, row.h});
    place(l, TB_P_MIXER, (tb_rect){row.x + dw + 1, row.y, mw, row.h});
    if (rest > 0) place(l, TB_P_MIX, (tb_rect){row.x + dw + mw + 2, row.y, rest, row.h});
}

static void short_(tb_layout *l, int w, int h)
{
    l->mixer_rows = true;
    tb_rect all = body(l, w, h);
    int rh = imin(all.h, 11); /* the flat-cassette deck (9) and the mixer as two rows a channel (11) */
    if (all.h - rh >= 6) {
        top_row(l, (tb_rect){all.x, all.y, all.w, rh});
        int y = all.y + rh, bh = all.h - rh;
        int resw = all.w >= 150 ? 46 : 0; /* the resources at the end of the second row, when it is wide */
        int half = (all.w - resw - (resw ? 2 : 1)) / 2;
        place(l, TB_P_RECS, (tb_rect){all.x, y, half, bh});
        place(l, TB_P_TRANSCRIPT, (tb_rect){all.x + half + 1, y, all.w - resw - (resw ? 2 : 1) - half, bh});
        if (resw) place(l, TB_P_RES, (tb_rect){all.x + all.w - resw, y, resw, bh});
        return;
    }
    l->tabs = true;
    all = body(l, w, h);
    if (l->tab == 0) {
        top_row(l, all);
    } else if (l->tab == 1) { /* the mixer alone across the width, two rows a channel, the mix under it */
        const tb_wish col[] = {{TB_P_MIXER, 1, 6, 11, 0, false}, {TB_P_MIX, 2, 4, 6, 1, false}};
        tb_stack_panels(l, all, col, 2);
    } else if (l->tab == 2) place(l, TB_P_RECS, all);
    else place(l, TB_P_TRANSCRIPT, all);
}

static void medium(tb_layout *l, int w, int h)
{
    tb_rect all = body(l, w, h);
    int L = clampi(w * 2 / 5, 40, 60), R = all.w - L - 1;
    const tb_wish left[] = {{TB_P_DECK, 1, 6, 15, 0, false}, {TB_P_RECS, 2, 5, 8, 3, false}, {TB_P_TRANSCRIPT, 3, 6, 6, 2, false}};
    tb_stack_panels(l, (tb_rect){all.x, all.y, L, all.h}, left, 3);
    int logo = R >= 30 ? tb_logo_rows(TB_LOGO_MEDIUM) : 0;
    const tb_wish right[] = {
        {TB_P_LOGO, 4, logo, logo, 0, true}, {TB_P_MIX, 2, 4, 9, 1, false},
        {TB_P_MIXER, 1, 11, 18, 0, false},   {TB_P_RES, 3, 4, 8, 0, true},
    };
    tb_stack_panels(l, (tb_rect){all.x + L + 1, all.y, R, all.h}, right, 4);
}

static void large(tb_layout *l, int w, int h)
{
    tb_rect all = body(l, w, h);
    int L = w >= 200 ? 52 : 48, R = all.w - L - 1;
    /* the recordings get about 10 list rows (16 with the waveform) before the logo comes in; the logo is
     * decoration: without 12 rows to spare it is the header's one-liner */
    const tb_wish left[] = {{TB_P_LOGO, 3, 12, 23, 0, true}, {TB_P_DECK, 1, 6, 15, 0, false}, {TB_P_RECS, 2, 5, 16, 1, false}};
    tb_stack_panels(l, (tb_rect){all.x, all.y, L, all.h}, left, 3);
    const tb_wish right[] = {
        {TB_P_MIX, 2, 4, 9, 1, false},        {TB_P_MIXER, 1, 11, 18, 0, false},
        {TB_P_TRANSCRIPT, 3, 6, 8, 2, false}, {TB_P_RES, 4, 4, 8, 0, false},
    };
    tb_stack_panels(l, (tb_rect){all.x + L + 1, all.y, R, all.h}, right, 4);
}

static void huge(tb_layout *l, int w, int h)
{
    l->big_mix = true;
    tb_rect all = body(l, w, h);
    int c1 = 52, c3 = clampi((w - 60) * 2 / 5, 56, 90), c2 = all.w - c1 - c3 - 2;
    const tb_wish one[] = {{TB_P_LOGO, 3, 13, 23, 0, false}, {TB_P_DECK, 1, 6, 19, 0, false}, {TB_P_RES, 2, 4, 8, 0, false}};
    int used = tb_stack_panels(l, (tb_rect){all.x, all.y, c1, all.h}, one, 3);
    const tb_wish two[] = {{TB_P_MIX, 2, 4, 22, 1, false}, {TB_P_MIXER, 1, 11, 30, 1, false}};
    tb_stack_panels(l, (tb_rect){all.x + c1 + 1, all.y, c2, all.h}, two, 2);
    tb_rect c3r = {all.x + c1 + c2 + 2, all.y, c3, all.h};
    if (all.h - used >= 10) { /* the first column's spare rows hold the transcript; the recordings take the third */
        place(l, TB_P_TRANSCRIPT, (tb_rect){all.x, all.y + used, c1, all.h - used});
        place(l, TB_P_RECS, c3r);
        return;
    }
    const tb_wish three[] = {{TB_P_RECS, 1, 5, 14, 3, false}, {TB_P_TRANSCRIPT, 2, 6, 10, 2, false}};
    tb_stack_panels(l, c3r, three, 2);
}

void tb_layout_compute(tb_layout *l, int w, int h, int tab)
{
    memset(l, 0, sizeof *l);
    l->tab = clampi(tab, 0, 3);
    if (w < 60 || h < 18) {
        l->size = TB_TINY;
        l->p[TB_P_HEADER] = (tb_rect){0, 0, imax(w, 0), imax(h, 0)};
        l->shown[TB_P_HEADER] = w > 0 && h > 0;
        return;
    }
    if (w >= 220 && h >= 60) l->size = TB_HUGE;
    else if (w >= 150 && h >= 45) l->size = TB_LARGE;
    else if (w < 90) l->size = TB_NARROW;
    else if (h < 30) l->size = TB_SHORT;
    else l->size = TB_MEDIUM;
    switch (l->size) {
    case TB_NARROW: narrow(l, w, h); break;
    case TB_SHORT: short_(l, w, h); break;
    case TB_LARGE: large(l, w, h); break;
    case TB_HUGE: huge(l, w, h); break;
    case TB_MEDIUM: medium(l, w, h); break;
    case TB_TINY:
    default: break;
    }
    place(l, TB_P_HEADER, (tb_rect){0, 0, w, l->tabs ? 2 : 1});
    place(l, TB_P_FOOTER, (tb_rect){0, h - 1, w, 1});
}

bool tb_layout_animated(const tb_layout *l)
{
    return l->size != TB_TINY && (l->shown[TB_P_HEADER] || l->shown[TB_P_LOGO]);
}
