#include <math.h>
#include <stddef.h>

#include "check.h"
#include "gaps.h"

static int near(double a, double b)
{
    return fabs(a - b) < 1e-9;
}

static void test_none_missed(void)
{
    const tb_stretch speech[] = {{0.0, 5.0}, {8.0, 12.0}};
    const tb_stretch said[] = {{0.0, 4.5}, {7.5, 12.5}};
    tb_stretch out[8];
    /* the recogniser's sentences reach both islands (a few tenths short of the end is rounding) */
    CHECK(tb_gaps_missed(speech, 2, said, 2, TB_GAP_MIN, out, 8) == 0);
    CHECK(tb_gaps_missed(NULL, 0, NULL, 0, TB_GAP_MIN, out, 8) == 0);
}

static void test_whole_island_skipped(void)
{
    /* the bug: an island of 66 s (0:18 to 1:24) with nothing said about it */
    const tb_stretch speech[] = {{0.0, 4.0}, {18.0, 84.0}, {90.0, 100.0}};
    const tb_stretch said[] = {{0.5, 4.0}, {90.0, 100.0}};
    tb_stretch out[8];
    size_t n = tb_gaps_missed(speech, 3, said, 2, TB_GAP_MIN, out, 8);
    CHECK(n == 1);
    CHECK(near(out[0].start, 18.0) && near(out[0].end, 84.0));
}

static void test_part_of_island(void)
{
    const tb_stretch speech[] = {{10.0, 40.0}};
    const tb_stretch said[] = {{10.0, 15.0}, {14.0, 20.0}, {30.0, 31.0}}; /* the first two overlap */
    tb_stretch out[8];
    size_t n = tb_gaps_missed(speech, 1, said, 3, TB_GAP_MIN, out, 8);
    CHECK(n == 2);
    CHECK(near(out[0].start, 20.0) && near(out[0].end, 30.0));
    CHECK(near(out[1].start, 31.0) && near(out[1].end, 40.0));
}

static void test_short_left_alone(void)
{
    const tb_stretch speech[] = {{0.0, 1.4}, {5.0, 10.0}};
    const tb_stretch said[] = {{5.0, 8.7}};
    tb_stretch out[8];
    /* 1.4 s with nothing said, and 1.3 s at the end of the second island: both under the threshold */
    CHECK(tb_gaps_missed(speech, 2, said, 1, TB_GAP_MIN, out, 8) == 0);
    /* the same with a lower threshold */
    CHECK(tb_gaps_missed(speech, 2, said, 1, 1.0, out, 8) == 2);
}

static void test_sparse_words_together(void)
{
    /* what the real recording looked like: sparse short words (radio chatter) over a minute, a covered
     * sentence before and after; each alone is under a second, together they are worth a look */
    const tb_stretch speech[] = {{0.0, 3.0}, {4.3, 18.9}, {32.0, 32.9}, {38.8, 39.6}, {46.2, 47.4}, {73.2, 74.1}, {80.9, 89.1}};
    const tb_stretch said[] = {{0.0, 3.0}, {4.3, 18.3}, {87.8, 89.1}};
    tb_stretch out[16];
    size_t n = tb_gaps_missed(speech, 7, said, 3, TB_GAP_MIN, out, 16);
    CHECK(n == 1);
    CHECK(near(out[0].start, 18.3) && near(out[0].end, 87.8));
    /* a few words only: left alone */
    const tb_stretch few[] = {{18.0, 18.5}, {30.0, 30.4}};
    CHECK(tb_gaps_missed(few, 2, NULL, 0, TB_GAP_MIN, out, 16) == 0);
}

static void test_room(void)
{
    const tb_stretch speech[] = {{0.0, 3.0}, {10.0, 13.0}};
    tb_stretch out[1];
    CHECK(tb_gaps_missed(speech, 2, NULL, 0, TB_GAP_MIN, out, 1) == 1);
}

int main(void)
{
    test_none_missed();
    test_whole_island_skipped();
    test_part_of_island();
    test_short_left_alone();
    test_sparse_words_together();
    test_room();
    return check_result("test_gaps");
}
