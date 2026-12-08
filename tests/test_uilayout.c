/* uilayout: the class for each window shape, the priority stacking, and at every size from 1x1 to 400x150 every
 * shown panel inside the screen and none overlapping. */
#include <string.h>

#include "check.h"
#include "uilayout.h"

static bool inside(tb_rect r, int w, int h)
{
    return r.x >= 0 && r.y >= 0 && r.w > 0 && r.h > 0 && r.x + r.w <= w && r.y + r.h <= h;
}

static bool overlap(tb_rect a, tb_rect b)
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

static void test_stack(void)
{
    tb_layout l;
    /* everything fits: preferred heights, then the rest by weight, in the order given */
    memset(&l, 0, sizeof l);
    const tb_wish a[] = {{TB_P_DECK, 1, 4, 10, 0, false}, {TB_P_RECS, 2, 5, 8, 1, false}, {TB_P_TRANSCRIPT, 3, 5, 8, 3, false}};
    CHECK(tb_stack_panels(&l, (tb_rect){2, 1, 40, 34}, a, 3) == 34);
    CHECK(l.p[TB_P_DECK].h == 10 && l.p[TB_P_DECK].y == 1 && l.p[TB_P_DECK].x == 2 && l.p[TB_P_DECK].w == 40);
    CHECK(l.p[TB_P_RECS].y == 11 && l.p[TB_P_TRANSCRIPT].y == l.p[TB_P_RECS].y + l.p[TB_P_RECS].h);
    CHECK(l.p[TB_P_RECS].h + l.p[TB_P_TRANSCRIPT].h == 24 && l.p[TB_P_TRANSCRIPT].h > l.p[TB_P_RECS].h);
    /* too short for all: the least important goes, the others keep their place in the order */
    memset(&l, 0, sizeof l);
    CHECK(tb_stack_panels(&l, (tb_rect){2, 1, 40, 12}, a, 3) == 12);
    CHECK(l.shown[TB_P_DECK] && l.shown[TB_P_RECS] && !l.shown[TB_P_TRANSCRIPT]);
    CHECK(l.p[TB_P_DECK].h >= 4 && l.p[TB_P_RECS].h >= 5 && l.p[TB_P_DECK].y < l.p[TB_P_RECS].y);
    /* the most important first even when it comes last in the column */
    memset(&l, 0, sizeof l);
    const tb_wish b[] = {{TB_P_MIX, 2, 4, 9, 1, false}, {TB_P_MIXER, 1, 11, 18, 0, false}};
    tb_stack_panels(&l, (tb_rect){0, 0, 30, 12}, b, 2);
    CHECK(!l.shown[TB_P_MIX] && l.shown[TB_P_MIXER] && l.p[TB_P_MIXER].h == 12 && l.p[TB_P_MIXER].y == 0);
    /* an optional one only when the others have their preferred height */
    memset(&l, 0, sizeof l);
    const tb_wish c[] = {{TB_P_LOGO, 3, 13, 13, 0, true}, {TB_P_MIXER, 1, 11, 18, 0, false}};
    tb_stack_panels(&l, (tb_rect){0, 0, 30, 30}, c, 2);
    CHECK(!l.shown[TB_P_LOGO] && l.p[TB_P_MIXER].h == 18);
    memset(&l, 0, sizeof l);
    tb_stack_panels(&l, (tb_rect){0, 0, 30, 31}, c, 2);
    CHECK(l.shown[TB_P_LOGO] && l.p[TB_P_LOGO].h == 13 && l.p[TB_P_LOGO].y == 0 && l.p[TB_P_MIXER].y == 13);
    /* nothing for a column of no width or height */
    memset(&l, 0, sizeof l);
    CHECK(tb_stack_panels(&l, (tb_rect){0, 0, 0, 30}, c, 2) == 0 && !l.shown[TB_P_MIXER]);
    CHECK(tb_stack_panels(&l, (tb_rect){0, 0, 30, 0}, c, 2) == 0 && !l.shown[TB_P_MIXER]);
}

static void test_classes(void)
{
    static const struct { int w, h; enum tb_size s; } T[] = {
        {59, 40, TB_TINY},     {200, 17, TB_TINY},    {20, 5, TB_TINY},     {60, 18, TB_NARROW},  {89, 60, TB_NARROW},
        {80, 30, TB_NARROW},   {89, 29, TB_NARROW},   {90, 29, TB_SHORT},   {300, 29, TB_SHORT},  {90, 18, TB_SHORT},
        {90, 30, TB_MEDIUM},   {149, 80, TB_MEDIUM},  {200, 44, TB_MEDIUM}, {150, 45, TB_LARGE},  {219, 100, TB_LARGE},
        {300, 59, TB_LARGE},   {220, 60, TB_HUGE},    {400, 150, TB_HUGE},
    };
    tb_layout l;
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        tb_layout_compute(&l, T[i].w, T[i].h, 0);
        CHECK(l.size == T[i].s);
        if (l.size != T[i].s) fprintf(stderr, "  %dx%d: class %d, want %d\n", T[i].w, T[i].h, l.size, T[i].s);
    }
    /* tall-narrow: one column, every main panel, no tabs; short ones get tabs */
    tb_layout_compute(&l, 80, 40, 0);
    CHECK(!l.tabs && l.mixer_rows && l.shown[TB_P_DECK] && l.shown[TB_P_MIXER] && l.shown[TB_P_RECS] && l.shown[TB_P_TRANSCRIPT]);
    CHECK(l.p[TB_P_DECK].y < l.p[TB_P_MIXER].y && l.p[TB_P_MIXER].y < l.p[TB_P_RECS].y && l.p[TB_P_RECS].y < l.p[TB_P_TRANSCRIPT].y);
    CHECK(l.p[TB_P_DECK].x == l.p[TB_P_RECS].x && l.p[TB_P_DECK].w == l.p[TB_P_RECS].w);
    tb_layout_compute(&l, 80, 60, 0);
    CHECK(l.shown[TB_P_RES]);
    tb_layout_compute(&l, 80, 22, 2);
    CHECK(l.tabs && l.shown[TB_P_RECS] && !l.shown[TB_P_DECK] && l.p[TB_P_HEADER].h == 2 && l.p[TB_P_RECS].y == 2);
    tb_layout_compute(&l, 80, 22, 1);
    CHECK(l.tabs && l.shown[TB_P_MIXER] && !l.shown[TB_P_RECS]);
    /* wide-short: deck | mixer | mix on one row; recordings and transcript under it when there is room */
    tb_layout_compute(&l, 120, 26, 0);
    CHECK(!l.tabs && l.mixer_rows && l.p[TB_P_DECK].y == l.p[TB_P_MIXER].y && l.p[TB_P_MIXER].y == l.p[TB_P_MIX].y);
    CHECK(l.p[TB_P_DECK].x < l.p[TB_P_MIXER].x && l.p[TB_P_MIXER].x < l.p[TB_P_MIX].x);
    CHECK(l.shown[TB_P_RECS] && l.shown[TB_P_TRANSCRIPT] && l.p[TB_P_RECS].y == l.p[TB_P_TRANSCRIPT].y);
    tb_layout_compute(&l, 120, 19, 3);
    CHECK(l.tabs && l.shown[TB_P_TRANSCRIPT] && !l.shown[TB_P_MIXER]);
    tb_layout_compute(&l, 120, 19, 0);
    CHECK(l.tabs && l.shown[TB_P_MIXER] && l.shown[TB_P_DECK]);
    /* tab 2 is not the same as tab 1: the mixer alone across the width */
    tb_layout_compute(&l, 120, 19, 1);
    CHECK(l.tabs && l.shown[TB_P_MIXER] && !l.shown[TB_P_DECK] && l.p[TB_P_MIXER].w == 116);
    /* no blank rows under the deck: the short row is the flat-cassette deck's height */
    tb_layout_compute(&l, 120, 26, 0);
    CHECK(l.p[TB_P_DECK].h == 11 && l.p[TB_P_RECS].h == 12);
    tb_layout_compute(&l, 80, 20, 0);
    CHECK(l.tabs && l.p[TB_P_DECK].h == 9 && l.p[TB_P_MIX].h == 7);
    /* medium: two columns as before, the logo only where the height allows */
    tb_layout_compute(&l, 120, 40, 0);
    CHECK(!l.tabs && !l.mixer_rows && l.shown[TB_P_TRANSCRIPT] && l.p[TB_P_TRANSCRIPT].x == l.p[TB_P_RECS].x && !l.shown[TB_P_LOGO]);
    tb_layout_compute(&l, 120, 52, 0);
    CHECK(l.shown[TB_P_LOGO] && l.p[TB_P_LOGO].w >= 30 && l.p[TB_P_LOGO].h >= 12);
    /* large: the logo on top of the deck, the resources */
    tb_layout_compute(&l, 160, 48, 0);
    CHECK(l.shown[TB_P_LOGO] && l.shown[TB_P_RES] && l.p[TB_P_LOGO].y < l.p[TB_P_DECK].y && l.p[TB_P_LOGO].h >= 13);
    CHECK(l.shown[TB_P_MIX] && l.shown[TB_P_MIXER] && l.shown[TB_P_RECS] && l.shown[TB_P_TRANSCRIPT] && !l.big_mix);
    /* huge: three columns, the big mix */
    tb_layout_compute(&l, 230, 65, 0);
    CHECK(l.big_mix && l.p[TB_P_DECK].x < l.p[TB_P_MIX].x && l.p[TB_P_MIX].x < l.p[TB_P_RECS].x);
    CHECK(l.p[TB_P_LOGO].x == l.p[TB_P_DECK].x && l.p[TB_P_RES].x == l.p[TB_P_DECK].x && l.p[TB_P_MIXER].x == l.p[TB_P_MIX].x);
    CHECK(l.p[TB_P_LOGO].h >= 23);
    /* the first column's spare rows go to the transcript, not to the resources; the recordings take column 3 */
    CHECK(l.p[TB_P_TRANSCRIPT].x == l.p[TB_P_DECK].x && l.p[TB_P_RES].h <= 9 && l.p[TB_P_RECS].h == 62);
    for (int k = 0; k < 2; k++) {
        int W = k ? 400 : 300, H = k ? 150 : 80;
        tb_layout_compute(&l, W, H, 0);
        int col1 = 0;
        for (int p = TB_P_LOGO; p < TB_P_FOOTER; p++)
            if (l.shown[p] && l.p[p].x == 2) col1 += l.p[p].h;
        CHECK(l.p[TB_P_RES].h <= 9 && col1 >= H - 3 - 10);
    }
    /* large: the recordings get about 10 list rows before the logo is shown or grows */
    tb_layout_compute(&l, 150, 45, 0);
    CHECK(l.size == TB_LARGE && !l.shown[TB_P_LOGO] && l.p[TB_P_RECS].h - 2 - 4 >= 10);
    tb_layout_compute(&l, 160, 50, 0);
    CHECK(l.shown[TB_P_LOGO] && l.p[TB_P_RECS].h - 2 - 4 >= 10 && l.p[TB_P_LOGO].h < 23);
    tb_layout_compute(&l, 160, 70, 0);
    CHECK(l.shown[TB_P_LOGO] && l.p[TB_P_LOGO].h == 23 && l.p[TB_P_RECS].h > 16);
    CHECK(tb_layout_animated(&l));
    tb_layout_compute(&l, 50, 15, 0);
    CHECK(!tb_layout_animated(&l) && l.size == TB_TINY && l.shown[TB_P_HEADER] && !l.shown[TB_P_DECK]);
    tb_layout_compute(&l, 0, 0, 9);
    CHECK(l.size == TB_TINY && !l.shown[TB_P_HEADER]);
}

/* the sweep's sizes: a step of 7 and 5, and every class threshold on both sides */
static const int BW[] = {19, 20, 21, 58, 59, 60, 61, 88, 89, 90, 91, 148, 149, 150, 151, 199, 200, 201, 218, 219, 220, 221, 406, 410};
static const int BH[] = {4, 5, 6, 16, 17, 18, 19, 20, 21, 22, 23, 24, 28, 29, 30, 31, 43, 44, 45, 46, 58, 59, 60, 61};

static void test_every_size(void)
{
    tb_layout l;
    int bad = 0;
    int ws[100], hs[80], nw = 0, nh = 0;
    for (int w = 1; w <= 400; w += 7) ws[nw++] = w;
    for (size_t i = 0; i < sizeof BW / sizeof BW[0]; i++) ws[nw++] = BW[i];
    for (int h = 1; h <= 150; h += 5) hs[nh++] = h;
    for (size_t i = 0; i < sizeof BH / sizeof BH[0]; i++) hs[nh++] = BH[i];
    for (int hi = 0; hi < nh; hi++)
        for (int wi = 0; wi < nw; wi++)
            for (int tab = 0; tab < 4; tab++) {
                int w = ws[wi], h = hs[hi];
                tb_layout_compute(&l, w, h, tab);
                for (int a = 0; a < TB_P_COUNT; a++) {
                    if (!l.shown[a]) continue;
                    if (!inside(l.p[a], w, h)) bad++;
                    for (int b = a + 1; b < TB_P_COUNT; b++)
                        if (l.shown[b] && overlap(l.p[a], l.p[b])) bad++;
                }
                if (l.size != TB_TINY) {
                    /* the essentials: the header (state and clock) and the mixer or the tabs that reach it */
                    if (!l.shown[TB_P_HEADER] || !l.shown[TB_P_FOOTER]) bad++;
                    if (!l.shown[TB_P_MIXER] && !l.tabs) bad++;
                    if (!l.tabs && !(l.shown[TB_P_DECK] && l.shown[TB_P_RECS])) bad++;
                    /* a blank column inside the frame on each side */
                    for (int a = TB_P_LOGO; a < TB_P_FOOTER; a++)
                        if (l.shown[a] && (l.p[a].x < 2 || l.p[a].x + l.p[a].w > w - 2)) bad++;
                }
                if (bad) {
                    fprintf(stderr, "  bad layout at %dx%d tab %d\n", w, h, tab);
                    CHECK(bad == 0);
                    return;
                }
            }
    CHECK(bad == 0);
}

int main(void)
{
    test_stack();
    test_classes();
    test_every_size();
    return check_result("uilayout");
}
