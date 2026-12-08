/* logo: the form for each size, a picture that is a function of the clock only, clipped to its rectangle, the
 * recording look, the wordmark and the small forms. */
#include <string.h>

#include "check.h"
#include "logo.h"

static const tb_cell *at(const tb_term *t, int x, int y)
{
    return &t->back.cells[(size_t)y * (size_t)t->back.w + (size_t)x];
}

static bool same_grid(const tb_term *a, const tb_term *b)
{
    for (int i = 0; i < a->back.w * a->back.h; i++) {
        const tb_cell *x = &a->back.cells[i], *y = &b->back.cells[i];
        if (strcmp(x->ch, y->ch) != 0 || memcmp(&x->fg, &y->fg, sizeof x->fg) != 0) return false;
    }
    return true;
}

static void row_text(const tb_term *t, int y, char *out, size_t n)
{
    size_t o = 0;
    for (int x = 0; x < t->back.w; x++) {
        const char *c = at(t, x, y)->ch;
        size_t len = strlen(c);
        if (o + len + 1 >= n) break;
        memcpy(out + o, c, len);
        o += len;
    }
    out[o] = 0;
}

static bool has(const tb_term *t, const char *needle)
{
    char row[4096];
    for (int y = 0; y < t->back.h; y++) {
        row_text(t, y, row, sizeof row);
        if (strstr(row, needle)) return true;
    }
    return false;
}

static int count_rgb(const tb_term *t, tb_rgb c)
{
    int n = 0;
    for (int i = 0; i < t->back.w * t->back.h; i++) {
        const tb_cell *x = &t->back.cells[i];
        if (strcmp(x->ch, " ") != 0 && x->fg.r == c.r && x->fg.g == c.g && x->fg.b == c.b) n++;
    }
    return n;
}

static void test_forms(void)
{
    CHECK(tb_logo_form(46, 23) == TB_LOGO_LARGE && tb_logo_form(41, 13) == TB_LOGO_LARGE);
    CHECK(tb_logo_form(40, 23) == TB_LOGO_MEDIUM && tb_logo_form(46, 12) == TB_LOGO_MEDIUM && tb_logo_form(30, 12) == TB_LOGO_MEDIUM);
    CHECK(tb_logo_form(29, 12) == TB_LOGO_LINE && tb_logo_form(30, 11) == TB_LOGO_LINE && tb_logo_form(9, 1) == TB_LOGO_LINE);
    CHECK(tb_logo_form(8, 5) == TB_LOGO_GLYPH && tb_logo_form(3, 1) == TB_LOGO_GLYPH);
    CHECK(tb_logo_form(2, 9) == TB_LOGO_NONE && tb_logo_form(50, 0) == TB_LOGO_NONE && tb_logo_form(-4, -4) == TB_LOGO_NONE);
    CHECK(tb_logo_animated(TB_LOGO_LARGE) && tb_logo_animated(TB_LOGO_LINE) && !tb_logo_animated(TB_LOGO_GLYPH) && !tb_logo_animated(TB_LOGO_NONE));
    CHECK(tb_logo_rows(TB_LOGO_LARGE) == 23 && tb_logo_cols(TB_LOGO_LARGE) == 46 && tb_logo_rows(TB_LOGO_MEDIUM) == 13);
}

static void test_pure_and_clipped(void)
{
    tb_term a, b;
    CHECK(tb_term_init(&a, 80, 30) && tb_term_init(&b, 80, 30));
    tb_rect r = {10, 3, 46, 23};
    /* the same clock: the same picture */
    for (int s = 0; s < 3; s++) {
        enum tb_state st = s == 0 ? TB_IDLE : s == 1 ? TB_RECORDING : TB_PAUSED;
        tb_term_clear(&a);
        tb_term_clear(&b);
        tb_logo_draw(&a, r, 1234.567, st, 0.4f);
        tb_logo_draw(&b, r, 1234.567, st, 0.4f);
        CHECK(same_grid(&a, &b));
        /* another moment: it moved (the spin, the reels, the wave) */
        tb_term_clear(&b);
        tb_logo_draw(&b, r, 1234.567 + 0.3, st, 0.4f);
        CHECK(!same_grid(&a, &b));
    }
    /* nothing outside the rectangle, and the cassette is at most 46x17 above the 5-row wordmark */
    tb_term_clear(&a);
    tb_logo_draw(&a, r, 50.0, TB_IDLE, 0.0f);
    int minx = 999, maxx = -1, miny = 999, maxy = -1, blocks = 0;
    for (int y = 0; y < 30; y++)
        for (int x = 0; x < 80; x++) {
            if (strcmp(at(&a, x, y)->ch, " ") == 0) continue;
            CHECK(x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h);
            if (strcmp(at(&a, x, y)->ch, "\xe2\x96\x88") == 0) {
                blocks++;
                continue;
            }
            minx = x < minx ? x : minx;
            maxx = x > maxx ? x : maxx;
            miny = y < miny ? y : miny;
            maxy = y > maxy ? y : maxy;
        }
    CHECK(maxx >= 0 && maxx - minx + 1 <= 46 && maxy - miny + 1 <= 17 && maxx - minx > 20); /* a cassette, not a speck */
    CHECK(blocks == 88); /* every pixel of T A P E B O X */
    /* a rectangle half off the screen, and a silly clock: nothing may fault */
    tb_logo_draw(&a, (tb_rect){-20, -10, 46, 23}, 1e300, TB_RECORDING, 9.0f);
    tb_logo_draw(&a, (tb_rect){70, 25, 46, 23}, -5.0, TB_PAUSED, -1.0f);
    tb_term_free(&a);
    tb_term_free(&b);
}

static void test_looks(void)
{
    tb_term t;
    CHECK(tb_term_init(&t, 60, 26));
    const tb_rgb rec = {255, 74, 54};
    /* recording: red reels (some moment shows them through the windows) */
    int red = 0, red_idle = 0;
    for (int k = 0; k < 8; k++) {
        tb_term_clear(&t);
        tb_logo_draw(&t, (tb_rect){0, 0, 46, 23}, 3.0 + k * 0.7, TB_RECORDING, 0.0f);
        red += count_rgb(&t, rec);
        tb_term_clear(&t);
        tb_logo_draw(&t, (tb_rect){0, 0, 46, 23}, 3.0 + k * 0.7, TB_IDLE, 0.0f);
        red_idle += count_rgb(&t, rec);
    }
    CHECK(red > 0 && red_idle == 0);
    /* medium: the spaced name under a 30x11 cassette */
    tb_term_clear(&t);
    tb_logo_draw(&t, (tb_rect){0, 0, 34, 13}, 7.0, TB_IDLE, 0.0f);
    CHECK(has(&t, "T A P E B O X"));
    /* the one-liner: a spinner and the name */
    tb_term_clear(&t);
    tb_logo_draw(&t, (tb_rect){0, 0, 20, 1}, 7.0, TB_IDLE, 0.0f);
    CHECK(has(&t, "TAPEBOX"));
    CHECK(has(&t, "\xe2\x97\x90") || has(&t, "\xe2\x97\x93") || has(&t, "\xe2\x97\x91") || has(&t, "\xe2\x97\x92"));
    /* the glyph */
    tb_term_clear(&t);
    tb_logo_draw(&t, (tb_rect){0, 0, 5, 2}, 7.0, TB_IDLE, 0.0f);
    CHECK(has(&t, "\xe2\x97\x89\xe2\x96\xb8\xe2\x97\x89"));
    tb_term_free(&t);
}

int main(void)
{
    test_forms();
    test_pure_and_clipped();
    test_looks();
    return check_result("logo");
}
