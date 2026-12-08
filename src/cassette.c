#include "cassette.h"

#include <math.h>
#include <stdio.h>

#include "uicolor.h"

#define WRAP 1024.0f /* a multiple of 4: the spoke picture does not jump when the angle wraps */

float tb_cassette_advance(float angle, float level01, enum tb_state st, double dt, double now)
{
    if (!(dt > 0.0) || dt > 1.0) return angle;
    if (!(level01 > 0.0f)) level01 = 0.0f;
    if (level01 > 1.0f) level01 = 1.0f;
    float a = angle;
    if (st == TB_RECORDING) {
        a += (float)dt * (2.0f + 10.0f * level01);
    } else if (st == TB_PAUSED) {
        a += (float)(dt * 3.0 * sin(now * 5.0)); /* net zero over time: it rocks */
    }
    if (a >= WRAP) a -= WRAP;
    if (a < 0.0f) a += WRAP; /* the rocking may dip below 0; the spoke picture is the same */
    return a;
}

static const char *const SPOKES[4] = {"\xe2\x97\x9c", "\xe2\x97\x9d", "\xe2\x97\x9e", "\xe2\x97\x9f"}; /* ◜◝◞◟ */

static const char *spoke(float a)
{
    return SPOKES[(int)floorf(a) & 3];
}

static void repeat(tb_term *t, tb_rect clip, int x, int y, int n, const char *g, tb_rgb c)
{
    for (int i = 0; i < n; i++) tb_text(t, clip, x + i, y, g, c, 0);
}

static void compact(tb_term *t, tb_rect r, float angle, float tape, bool lamp, const char *name, const char *clock)
{
    if (r.h < 1 || r.w < 1) return;
    if (r.h < 3) {
        tb_text(t, r, r.x, r.y, spoke(angle), TB_C_ACCENT, 0);
        int x = r.x + 2;
        x += tb_text(t, r, x, r.y, name, TB_C_TEXT, TB_A_BOLD) + 1;
        tb_text(t, r, x, r.y, clock, tb_grad(0.85f), TB_A_BOLD);
        if (lamp) tb_text(t, r, r.x + r.w - 5, r.y, "\xe2\x97\x8f REC", TB_C_REC, TB_A_BOLD);
        return;
    }
    tb_text(t, r, r.x, r.y, name, TB_C_TEXT, TB_A_BOLD);
    if (lamp) tb_text(t, r, r.x + r.w - 5, r.y, "\xe2\x97\x8f REC", TB_C_REC, TB_A_BOLD);
    int span = r.w - 10;
    tb_text(t, r, r.x, r.y + 1, "(", TB_C_DIM, 0);
    tb_text(t, r, r.x + 1, r.y + 1, spoke(angle), tb_grad(0.5f + 0.5f * (1.0f - tape)), 0);
    tb_text(t, r, r.x + 2, r.y + 1, ")", TB_C_DIM, 0);
    if (span > 0) {
        repeat(t, r, r.x + 4, r.y + 1, span, "\xe2\x95\x90", tb_mix(TB_C_DIM, TB_C_ACCENT, 0.5f));
        int pos = (int)(tape * (float)(span - 1));
        tb_text(t, r, r.x + 4 + pos, r.y + 1, "\xe2\x96\xbc", lamp ? TB_C_REC : TB_C_ACCENT, 0);
    }
    tb_text(t, r, r.x + r.w - 3, r.y + 1, "(", TB_C_DIM, 0);
    tb_text(t, r, r.x + r.w - 2, r.y + 1, spoke(angle + 1.0f), tb_grad(0.5f + 0.5f * tape), 0);
    tb_text(t, r, r.x + r.w - 1, r.y + 1, ")", TB_C_DIM, 0);
    tb_text(t, r, r.x + (r.w - tb_utf8_cells(clock)) / 2, r.y + 2, clock, tb_grad(0.85f), TB_A_BOLD);
}

static void reel(tb_term *t, tb_rect clip, int x, int y, float amount, float angle)
{
    const char *ring = amount < 0.3f ? "\xe2\x97\xaf" : amount < 0.7f ? "\xe2\x97\x8e" : "\xe2\x97\x89"; /* ◯◎◉ */
    tb_text(t, clip, x, y, "\xe2\x95\xad\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x95\xae", TB_C_DIM, 0); /* ╭───╮ */
    tb_text(t, clip, x, y + 1, "\xe2\x94\x82 ", tb_grad(0.5f + 0.5f * amount), 0);
    tb_text(t, clip, x + 2, y + 1, spoke(angle), tb_grad(0.5f + 0.5f * amount), 0);
    tb_text(t, clip, x + 3, y + 1, " \xe2\x94\x82", tb_grad(0.5f + 0.5f * amount), 0);
    tb_text(t, clip, x, y + 2, "\xe2\x95\xb0\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x95\xaf", TB_C_DIM, 0); /* ╰───╯ */
    tb_text(t, clip, x + 1, y, ring, tb_grad(0.3f + 0.6f * amount), 0);
}

/* a big reel, 7x5: a rim whose colour is the wound tape, the hub, two spokes going round 8 places */
static void big_reel(tb_term *t, tb_rect clip, int x, int y, float amount, float angle)
{
    tb_rgb rim = tb_grad(0.35f + 0.6f * amount), dim = TB_C_DIM;
    tb_text(t, clip, x + 1, y, "\xe2\x95\xad\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x95\xae", dim, 0);         /*  ╭───╮  */
    tb_text(t, clip, x, y + 1, "\xe2\x95\xad\xe2\x95\xaf", rim, 0);                                               /* ╭╯     */
    tb_text(t, clip, x + 5, y + 1, "\xe2\x95\xb0\xe2\x95\xae", rim, 0);                                           /*     ╰╮ */
    tb_text(t, clip, x, y + 2, "\xe2\x94\x82", rim, 0);
    tb_text(t, clip, x + 6, y + 2, "\xe2\x94\x82", rim, 0);
    tb_text(t, clip, x, y + 3, "\xe2\x95\xb0\xe2\x95\xae", rim, 0);                                               /* ╰╮     */
    tb_text(t, clip, x + 5, y + 3, "\xe2\x95\xad\xe2\x95\xaf", rim, 0);                                           /*     ╭╯ */
    tb_text(t, clip, x + 1, y + 4, "\xe2\x95\xb0\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x95\xaf", dim, 0); /*  ╰───╯  */
    tb_text(t, clip, x + 3, y + 2, "\xe2\x97\x89", tb_grad(0.9f), 0);                                                /* the hub ◉ */
    static const int SP[8][2] = {{-1, -1}, {0, -1}, {1, -1}, {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}};
    int k = (int)floorf(angle * 2.0f) & 7; /* two of the 8 places per quarter turn: the same pace as the small reels */
    for (int s = 0; s < 2; s++) {
        const int *d = SP[(k + 4 * s) & 7];
        tb_text(t, clip, x + 3 + d[0], y + 2 + d[1], "\xe2\x80\xa2", tb_grad(0.5f + 0.4f * amount), 0); /* • */
    }
}

/* the detailed cassette: screws, a window with the label, big reels with the tape between, the head opening */
static void big(tb_term *t, tb_rect r, float angle, float tape, bool lamp, const char *name, const char *clock)
{
    int x = r.x, y = r.y, w = r.w;
    tb_box(t, (tb_rect){x, y, w, 13}, TB_C_ACCENT, NULL, TB_C_ACCENT, TB_C_ACCENT);
    tb_rect in = {x + 1, y + 1, w - 2, 11};
    for (int k = 0; k < 2; k++) { /* the screws */
        tb_text(t, in, x + 2, y + 1 + 9 * k, "\xe2\x9c\xb6", TB_C_DIM, 0); /* ✶ */
        tb_text(t, in, x + w - 3, y + 1 + 9 * k, "\xe2\x9c\xb6", TB_C_DIM, 0);
    }
    int wx = x + 5, ww = w - 10; /* the window */
    tb_text(t, in, wx, y + 1, "\xe2\x94\x8c", TB_C_DIM, 0);
    repeat(t, in, wx + 1, y + 1, ww - 2, "\xe2\x94\x80", TB_C_DIM);
    tb_text(t, in, wx + ww - 1, y + 1, "\xe2\x94\x90", TB_C_DIM, 0);
    for (int j = 2; j < 9; j++) {
        tb_text(t, in, wx, y + j, "\xe2\x94\x82", TB_C_DIM, 0);
        tb_text(t, in, wx + ww - 1, y + j, "\xe2\x94\x82", TB_C_DIM, 0);
    }
    tb_text(t, in, wx, y + 9, "\xe2\x94\x94", TB_C_DIM, 0);
    repeat(t, in, wx + 1, y + 9, ww - 2, "\xe2\x94\x80", TB_C_DIM);
    tb_text(t, in, wx + ww - 1, y + 9, "\xe2\x94\x98", TB_C_DIM, 0);
    tb_rect label = {wx + 2, y + 2, ww - 12, 1};
    tb_text(t, label, wx + 2, y + 2, name, TB_C_TEXT, TB_A_BOLD);
    if (lamp) tb_text(t, in, wx + ww - 8, y + 2, "\xe2\x97\x8f REC", TB_C_REC, TB_A_BOLD);
    repeat(t, in, wx + 2, y + 3, ww - 4, "\xe2\x94\x84", tb_mix(TB_C_DIM, TB_C_ACCENT, 0.3f)); /* the label's ruled line ┄ */
    big_reel(t, in, wx + 3, y + 4, 1.0f - tape, angle);
    big_reel(t, in, wx + ww - 10, y + 4, tape, angle + 1.0f);
    int tx = wx + 10, span = ww - 20; /* the tape between the reels, and where it is */
    repeat(t, in, tx, y + 6, span, "\xe2\x95\x90", tb_mix(TB_C_DIM, TB_C_ACCENT, 0.5f));
    if (span > 0) tb_text(t, in, tx + (int)(tape * (float)(span - 1)), y + 6, "\xe2\x96\xbc", lamp ? TB_C_REC : TB_C_ACCENT, 0);
    char line[64];
    snprintf(line, sizeof line, "%.40s  /  60:00", clock);
    tb_text(t, in, x + (w - tb_utf8_cells(line)) / 2, y + 10, line, tb_grad(0.85f), TB_A_BOLD);
    /* the opening at the bottom where the heads touch the tape: ╱ ○  ▪  ○ ╲ */
    tb_text(t, in, x + 8, y + 11, "\xe2\x95\xb1", TB_C_DIM, 0);
    tb_text(t, in, x + w - 9, y + 11, "\xe2\x95\xb2", TB_C_DIM, 0);
    int mid = x + w / 2;
    tb_text(t, in, mid - 6, y + 11, "\xe2\x97\x8b", TB_C_DIM, 0);
    tb_text(t, in, mid, y + 11, "\xe2\x96\xaa", TB_C_DIM, 0);
    tb_text(t, in, mid + 6, y + 11, "\xe2\x97\x8b", TB_C_DIM, 0);
}

void tb_cassette_draw(tb_term *t, tb_rect r, float angle, float tape, bool rec_lamp_on, const char *name, const char *clock)
{
    if (!name) name = "";
    if (!clock) clock = "";
    if (!(tape > 0.0f)) tape = 0.0f;
    if (tape > 1.0f) tape = 1.0f;
    if (r.w < 30 || r.h < 9) {
        compact(t, r, angle, tape, rec_lamp_on, name, clock);
        return;
    }
    if (r.w >= 44 && r.h >= 13) {
        big(t, r, angle, tape, rec_lamp_on, name, clock);
        return;
    }
    int x = r.x, y = r.y, w = r.w;
    tb_box(t, r, TB_C_ACCENT, NULL, TB_C_ACCENT, TB_C_ACCENT);
    /* the window */
    tb_text(t, r, x + 2, y + 1, "\xe2\x94\x8c", TB_C_DIM, 0);
    repeat(t, r, x + 3, y + 1, w - 6, "\xe2\x94\x80", TB_C_DIM);
    tb_text(t, r, x + w - 3, y + 1, "\xe2\x94\x90", TB_C_DIM, 0);
    for (int j = 2; j < 6; j++) {
        tb_text(t, r, x + 2, y + j, "\xe2\x94\x82", TB_C_DIM, 0);
        tb_text(t, r, x + w - 3, y + j, "\xe2\x94\x82", TB_C_DIM, 0);
    }
    tb_text(t, r, x + 2, y + 6, "\xe2\x94\x94", TB_C_DIM, 0);
    repeat(t, r, x + 3, y + 6, w - 6, "\xe2\x94\x80", TB_C_DIM);
    tb_text(t, r, x + w - 3, y + 6, "\xe2\x94\x98", TB_C_DIM, 0);
    tb_rect label = {x + 4, y + 2, w - 16, 1};
    tb_text(t, label, x + 4, y + 2, name, TB_C_TEXT, TB_A_BOLD);
    if (rec_lamp_on) tb_text(t, r, x + w - 11, y + 2, "\xe2\x97\x8f REC", TB_C_REC, TB_A_BOLD);
    /* the reels: the wound tape is the ring's thickness; it moves left to right as time passes */
    reel(t, r, x + 6, y + 3, 1.0f - tape, angle);
    reel(t, r, x + w - 12, y + 3, tape, angle + 1.0f);
    int span = w - 26;
    repeat(t, r, x + 12, y + 4, span, "\xe2\x95\x90", tb_mix(TB_C_DIM, TB_C_ACCENT, 0.5f));
    int pos = (int)(tape * (float)(span - 1));
    tb_text(t, r, x + 12 + pos, y + 4, "\xe2\x96\xbc", rec_lamp_on ? TB_C_REC : TB_C_ACCENT, 0);
    tb_text(t, r, x + 3, y + 7, "\xe2\x96\xaa", TB_C_DIM, 0);
    tb_text(t, r, x + w - 4, y + 7, "\xe2\x96\xaa", TB_C_DIM, 0);
    char line[64];
    snprintf(line, sizeof line, "%.40s  /  60:00", clock);
    tb_text(t, r, x + (w - tb_utf8_cells(line)) / 2, y + 7, line, tb_grad(0.85f), TB_A_BOLD);
}
