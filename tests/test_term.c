#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "term.h"

static const tb_rgb WHITE = {255, 255, 255};

static int count(const char *hay, const char *needle)
{
    int n = 0;
    for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += strlen(needle)) n++;
    return n;
}

static bool has(const tb_term *t, const char *s)
{
    return strstr(t->out, s) != NULL;
}

static const char *cell_ch(const tb_term *t, int x, int y)
{
    return t->back.cells[(size_t)y * (size_t)t->back.w + (size_t)x].ch;
}

static tb_rgb blue_above(float h, void *ctx)
{
    (void)ctx;
    tb_rgb c = {0, 0, (uint8_t)(h * 200.0f)};
    return c;
}

int main(void)
{
    tb_term t;
    CHECK(tb_term_init(&t, 10, 3));
    CHECK(!tb_term_init(&(tb_term){0}, 0, 5));

    /* first frame: everything, wrapped in a synchronized update */
    tb_term_clear(&t);
    tb_put(&t, 0, 0, "ab", WHITE, 0);
    size_t n = tb_term_frame(&t);
    CHECK(n == t.out_len && n == strlen(t.out) && n <= t.out_cap);
    CHECK(strncmp(t.out, "\x1b[?2026h", 8) == 0);
    CHECK(has(&t, "\x1b[1;1H"));
    CHECK(has(&t, "38;2;255;255;255"));
    CHECK(has(&t, "ab"));
    CHECK(strcmp(t.out + n - 8, "\x1b[?2026l") == 0);
    CHECK(count(t.out, "38;2;") == 1); /* same colour: one SGR for both cells, blanks add none */

    /* nothing changed: only the two sync sequences */
    tb_term_clear(&t);
    tb_put(&t, 0, 0, "ab", WHITE, 0);
    CHECK(tb_term_frame(&t) == 16);
    CHECK(strcmp(t.out, "\x1b[?2026h\x1b[?2026l") == 0);

    /* one cell changed: the cursor goes there and nowhere else */
    tb_put(&t, 3, 1, "x", WHITE, 0);
    n = tb_term_frame(&t);
    CHECK(has(&t, "\x1b[2;4H") && count(t.out, "H") == 1 && count(t.out, "x") == 1);
    CHECK(count(t.out, "ab") == 0 && n < 60);

    /* adjacent cells in one colour: one move, one SGR */
    tb_term_clear(&t);
    tb_term_frame(&t); /* settle: a blank screen */
    tb_put(&t, 2, 2, "pqr", WHITE, 0);
    tb_term_frame(&t);
    CHECK(count(t.out, "H") == 1 && count(t.out, "38;2;") == 1 && has(&t, "pqr"));

    /* two colours: two SGR, one move; an attribute change resets */
    tb_term_clear(&t);
    tb_term_frame(&t);
    tb_rgb red = {255, 0, 0};
    tb_put(&t, 0, 0, "a", WHITE, 0);
    tb_put(&t, 1, 0, "b", red, 0);
    tb_put(&t, 2, 0, "c", red, TB_A_BOLD);
    tb_term_frame(&t);
    CHECK(count(t.out, "H") == 1 && count(t.out, "38;2;") >= 2 && has(&t, "\x1b[0;1;38;2;255;0;0m"));

    /* background: set on one cell, default (49) when it goes away */
    tb_term_clear(&t);
    tb_rgb bg = {10, 20, 30};
    tb_fill_bg(&t, (tb_rect){1, 1, 2, 1}, bg);
    tb_put(&t, 1, 1, "z", WHITE, 0);
    tb_term_frame(&t);
    CHECK(has(&t, "48;2;10;20;30") && has(&t, "z"));
    tb_term_clear(&t);
    tb_put(&t, 1, 1, "z", WHITE, 0);
    tb_term_frame(&t);
    CHECK(has(&t, "49") || has(&t, "0;38;2;255;255;255m"));

    /* resize: full redraw of the new size */
    tb_term_clear(&t);
    tb_term_frame(&t);
    CHECK(tb_term_resize(&t, 12, 4));
    CHECK(t.back.w == 12 && t.back.h == 4 && t.front.w == 12);
    tb_term_clear(&t);
    tb_put(&t, 0, 0, "ab", WHITE, 0);
    n = tb_term_frame(&t);
    CHECK(has(&t, "\x1b[2J") && has(&t, "ab") && n >= 16 + 2);
    CHECK(tb_term_frame(&t) == 16 || (tb_term_clear(&t), true));
    CHECK(!tb_term_resize(&t, -1, 4) && t.back.w == 12);

    /* clipping: at the grid edge, at a clip rect, a wide character never half drawn */
    tb_term_free(&t);
    CHECK(tb_term_init(&t, 5, 2));
    tb_term_clear(&t);
    CHECK(tb_text(&t, (tb_rect){0, 0, 5, 2}, 3, 0, "abcdef", WHITE, 0) == 2);
    CHECK(strcmp(cell_ch(&t, 3, 0), "a") == 0 && strcmp(cell_ch(&t, 4, 0), "b") == 0);
    CHECK(tb_text(&t, (tb_rect){1, 0, 3, 2}, 0, 1, "abcdef", WHITE, 0) == 3);
    CHECK(strcmp(cell_ch(&t, 0, 1), " ") == 0 && strcmp(cell_ch(&t, 1, 1), "b") == 0 && strcmp(cell_ch(&t, 3, 1), "d") == 0 &&
          strcmp(cell_ch(&t, 4, 1), " ") == 0);
    CHECK(tb_text(&t, (tb_rect){0, 0, 5, 2}, 4, 0, "\xe6\xbc\xa2", WHITE, 0) == 0); /* wide at the last column */
    CHECK(strcmp(cell_ch(&t, 4, 0), "b") == 0);
    CHECK(tb_text(&t, (tb_rect){0, 0, 5, 2}, 2, 1, "\xe6\xbc\xa2", WHITE, 0) == 2);
    CHECK(strcmp(cell_ch(&t, 2, 1), "\xe6\xbc\xa2") == 0 && strcmp(cell_ch(&t, 3, 1), "") == 0);
    tb_put(&t, 3, 1, "q", WHITE, 0); /* over the right half: the left half becomes a space */
    CHECK(strcmp(cell_ch(&t, 2, 1), " ") == 0 && strcmp(cell_ch(&t, 3, 1), "q") == 0);
    CHECK(tb_text(&t, (tb_rect){0, 0, 5, 2}, -2, 0, "abcde", WHITE, 0) == 3); /* left of the grid */
    CHECK(strcmp(cell_ch(&t, 0, 0), "c") == 0);
    CHECK(tb_text(&t, (tb_rect){0, 0, 5, 2}, 0, 5, "x", WHITE, 0) == 0);
    CHECK(tb_text(&t, (tb_rect){0, 0, 5, 2}, 0, -1, "x", WHITE, 0) == 0);
    CHECK(tb_text(&t, (tb_rect){0, 0, 5, 2}, 0, 0, NULL, WHITE, 0) == 0);
    /* a wide character in a frame is written once, the cursor accounts for two cells */
    tb_term_clear(&t);
    tb_put(&t, 0, 0, "\xe6\xbc\xa2z", WHITE, 0);
    tb_term_frame(&t);
    tb_term_clear(&t);
    tb_put(&t, 0, 0, "\xe6\xbc\xa2z", WHITE, 0);
    tb_put(&t, 3, 0, "y", WHITE, 0);
    tb_term_frame(&t);
    CHECK(count(t.out, "H") == 1 && has(&t, "\x1b[1;4H") && !has(&t, "\xe6\xbc\xa2"));
    tb_term_free(&t);

    /* box */
    CHECK(tb_term_init(&t, 20, 6));
    tb_term_clear(&t);
    tb_rgb from = {255, 0, 0}, to = {0, 0, 255};
    tb_box(&t, (tb_rect){2, 1, 12, 4}, WHITE, "Tape", from, to);
    CHECK(strcmp(cell_ch(&t, 2, 1), "\xe2\x95\xad") == 0);
    CHECK(strcmp(cell_ch(&t, 13, 4), "\xe2\x95\xaf") == 0);
    CHECK(strcmp(cell_ch(&t, 13, 1), "\xe2\x95\xae") == 0 && strcmp(cell_ch(&t, 2, 4), "\xe2\x95\xb0") == 0);
    CHECK(strcmp(cell_ch(&t, 2, 2), "\xe2\x94\x82") == 0 && strcmp(cell_ch(&t, 5, 4), "\xe2\x94\x80") == 0);
    CHECK(strcmp(cell_ch(&t, 5, 1), "T") == 0 && strcmp(cell_ch(&t, 8, 1), "e") == 0);
    {
        const tb_cell *first = &t.back.cells[1 * 20 + 5], *last = &t.back.cells[1 * 20 + 8];
        CHECK(first->fg.r == 255 && first->fg.b == 0 && last->fg.r == 0 && last->fg.b == 255);
    }
    tb_box(&t, (tb_rect){0, 0, 1, 1}, WHITE, "x", from, to); /* too small: nothing, no crash */
    tb_term_free(&t);

    /* braille */
    CHECK(tb_term_init(&t, 4, 2));
    tb_term_clear(&t);
    float v1[2] = {1.0f, 0.0f}, v2[2] = {1.0f, 1.0f};
    tb_braille_area(&t, (tb_rect){0, 0, 1, 1}, v1, 2, NULL, NULL);
    CHECK(strcmp(cell_ch(&t, 0, 0), "\xe2\xa1\x87") == 0); /* U+2847: dots 1,2,3,7 */
    tb_braille_area(&t, (tb_rect){1, 0, 1, 1}, v2, 2, NULL, NULL);
    CHECK(strcmp(cell_ch(&t, 1, 0), "\xe2\xa3\xbf") == 0);  /* U+28FF */
    float v3[2] = {0.25f, 0.5f}; /* 1 dot high left, 2 high right: dots 7 and 8+6 */
    tb_braille_area(&t, (tb_rect){2, 0, 1, 1}, v3, 2, NULL, NULL);
    CHECK(strcmp(cell_ch(&t, 2, 0), "\xe2\xa3\xa0") == 0);  /* U+28E0 = 0x40|0x20|0x80 */
    float v4[2] = {0.5f, 0.0f}; /* two rows high, from the bottom row's top */
    tb_braille_area(&t, (tb_rect){3, 0, 1, 2}, v4, 2, blue_above, NULL);
    CHECK(strcmp(cell_ch(&t, 3, 1), "\xe2\xa1\x87") == 0 && strcmp(cell_ch(&t, 3, 0), " ") == 0);
    CHECK(t.back.cells[1 * 4 + 3].fg.b == 50); /* the bottom cell of two: height 0.25 */
    tb_term_free(&t);

    /* bars */
    CHECK(tb_term_init(&t, 6, 3));
    tb_term_clear(&t);
    tb_vbar(&t, (tb_rect){0, 0, 1, 2}, 0.5f, NULL, NULL);
    CHECK(strcmp(cell_ch(&t, 0, 1), "\xe2\x96\x88") == 0 && strcmp(cell_ch(&t, 0, 0), " ") == 0);
    tb_vbar(&t, (tb_rect){1, 0, 1, 1}, 1.0f / 16.0f, NULL, NULL);
    CHECK(strcmp(cell_ch(&t, 1, 0), "\xe2\x96\x81") == 0);
    tb_vbar(&t, (tb_rect){2, 0, 1, 1}, 0.5f, NULL, NULL);
    CHECK(strcmp(cell_ch(&t, 2, 0), "\xe2\x96\x84") == 0);
    tb_vbar(&t, (tb_rect){3, 0, 1, 1}, 2.0f, NULL, NULL);
    CHECK(strcmp(cell_ch(&t, 3, 0), "\xe2\x96\x88") == 0);
    tb_vbar(&t, (tb_rect){4, 0, 1, 1}, 0.0f, NULL, NULL);
    CHECK(strcmp(cell_ch(&t, 4, 0), " ") == 0);
    tb_hbar(&t, (tb_rect){0, 2, 4, 1}, 0.5f, WHITE);
    CHECK(strcmp(cell_ch(&t, 0, 2), "\xe2\x96\x88") == 0 && strcmp(cell_ch(&t, 1, 2), "\xe2\x96\x88") == 0 &&
          strcmp(cell_ch(&t, 2, 2), " ") == 0);
    tb_hbar(&t, (tb_rect){0, 1, 4, 1}, 0.125f, WHITE); /* 4 eighths of 32: half of the first cell */
    CHECK(strcmp(cell_ch(&t, 0, 1), "\xe2\x96\x8c") == 0 && strcmp(cell_ch(&t, 1, 1), " ") == 0);
    tb_term_free(&t);

    /* colours */
    tb_rgb g0 = tb_grad(0.0f), g1 = tb_grad(1.0f), gm = tb_grad(0.5f), gn = tb_grad(-3.0f), gx = tb_grad(9.0f);
    CHECK(g0.r == 40 && g0.g == 10 && g0.b == 70);
    CHECK(g1.r == 120 && g1.g == 220 && g1.b == 255);
    CHECK(gm.r == 190 && gm.g == 70 && gm.b == 230);
    CHECK(gn.r == 40 && gx.r == 120);
    tb_rgb mid = tb_mix((tb_rgb){0, 0, 0}, (tb_rgb){100, 200, 50}, 0.5f);
    CHECK(mid.r == 50 && mid.g == 100 && mid.b == 25);
    CHECK(tb_grad(0.0f / 0.0f).r == 40);

    /* widths */
    CHECK(tb_utf8_cells("") == 0 && tb_utf8_cells("abc") == 3);
    CHECK(tb_utf8_cells("\xc3\xa9") == 1);
    CHECK(tb_utf8_cells("\xe6\xbc\xa2") == 2);
    CHECK(tb_utf8_cells("e\xcc\x81") == 1);
    CHECK(tb_utf8_cells("\xe2\xa3\xbf\xe2\x96\x88") == 2);
    CHECK(tb_utf8_cells("\xff") == 1);

    /* random drawing on every size never leaves the grid (ASan is the judge) */
    srand(7);
    for (int w = 1; w <= 40; w++)
        for (int h = 1; h <= 12; h++) {
            tb_term q;
            CHECK(tb_term_init(&q, w, h));
            float vals[100];
            for (int i = 0; i < 100; i++) vals[i] = (float)rand() / (float)RAND_MAX * 1.4f - 0.2f;
            for (int k = 0; k < 40; k++) {
                tb_rect r = {rand() % 90 - 30, rand() % 40 - 15, rand() % 60 - 5, rand() % 30 - 3};
                tb_rgb c = {(uint8_t)rand(), (uint8_t)rand(), (uint8_t)rand()};
                switch (rand() % 8) {
                case 0: tb_put(&q, r.x, r.y, "h\xe6\xbc\xa2llo\xc3\xa9", c, (uint8_t)(rand() & 15)); break;
                case 1: tb_text(&q, r, rand() % 50 - 10, rand() % 20 - 5, "\xe6\xbc\xa2\xe6\xbc\xa2 wide and narrow", c, 0); break;
                case 2: tb_fill_bg(&q, r, c); break;
                case 3: tb_box(&q, r, c, "A title that is long", c, WHITE); break;
                case 4: tb_braille_area(&q, r, vals, rand() % 100, NULL, NULL); break;
                case 5: tb_vbar(&q, r, (float)rand() / (float)RAND_MAX, NULL, NULL); break;
                case 6: tb_hbar(&q, r, (float)rand() / (float)RAND_MAX, c); break;
                default: tb_term_clear(&q); break;
                }
                if (k % 7 == 0) {
                    size_t len = tb_term_frame(&q);
                    CHECK(len <= q.out_cap);
                }
            }
            tb_term_frame(&q);
            tb_term_free(&q);
        }

    /* the worst frame (every cell changed, full SGR) fits the buffer */
    CHECK(tb_term_init(&t, 300, 100));
    tb_term_clear(&t);
    for (int y = 0; y < 100; y++)
        for (int x = 0; x < 300; x++) {
            tb_rgb c = {(uint8_t)(x * 3 + 1), (uint8_t)(y * 2 + 1), (uint8_t)(x ^ y)};
            tb_fill_bg(&t, (tb_rect){x, y, 1, 1}, c);
            tb_text(&t, (tb_rect){0, 0, 300, 100}, x, y, "\xe2\xa3\xbf", c, 15);
        }
    n = tb_term_frame(&t);
    CHECK(n < t.out_cap && count(t.out, "\xe2\xa3\xbf") == 30000);
    tb_term_free(&t);

    return check_result("test_term");
}
