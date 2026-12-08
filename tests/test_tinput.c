#include <string.h>

#include "check.h"
#include "tinput.h"

static bool parse(const char *bytes, tb_event *ev)
{
    tb_input in = {{0}, 0};
    tb_input_feed(&in, (const unsigned char *)bytes, strlen(bytes));
    return tb_input_next(&in, ev, false);
}

int main(void)
{
    tb_event e;

    CHECK(parse("a", &e) && e.key == TB_K_CHAR && e.cp == 'a' && strcmp(e.utf8, "a") == 0 && e.mods == 0);
    CHECK(parse("\x1b[A", &e) && e.key == TB_K_UP);
    CHECK(parse("\x1b[B", &e) && e.key == TB_K_DOWN);
    CHECK(parse("\x1b[1;2C", &e) && e.key == TB_K_RIGHT && e.mods == TB_MOD_SHIFT);
    CHECK(parse("\x1b[1;5D", &e) && e.key == TB_K_LEFT && e.mods == TB_MOD_CTRL);
    CHECK(parse("\x1b[1;3A", &e) && e.key == TB_K_UP && e.mods == TB_MOD_ALT);
    CHECK(parse("\x1b[3~", &e) && e.key == TB_K_DELETE);
    CHECK(parse("\x1b[H", &e) && e.key == TB_K_HOME);
    CHECK(parse("\x1b[F", &e) && e.key == TB_K_END);
    CHECK(parse("\x1b[5~", &e) && e.key == TB_K_PGUP);
    CHECK(parse("\x1b[6~", &e) && e.key == TB_K_PGDN);
    CHECK(parse("\x1bOP", &e) && e.key == TB_K_F1);
    CHECK(parse("\x1b[15~", &e) && e.key == TB_K_F1 + 4);
    CHECK(parse("\x1b[24~", &e) && e.key == TB_K_F1 + 11);
    CHECK(parse("\x1b[Z", &e) && e.key == TB_K_BACKTAB);
    CHECK(parse("\x01", &e) && e.key == TB_K_CHAR && e.cp == 'a' && e.mods == TB_MOD_CTRL);
    CHECK(parse("\x03", &e) && e.key == TB_K_CHAR && e.cp == 'c' && e.mods == TB_MOD_CTRL);
    CHECK(parse("\x7f", &e) && e.key == TB_K_BACKSPACE);
    CHECK(parse("\r", &e) && e.key == TB_K_ENTER);
    CHECK(parse("\t", &e) && e.key == TB_K_TAB);
    CHECK(parse("\xc3\xa9", &e) && e.key == TB_K_CHAR && e.cp == 0xE9 && strcmp(e.utf8, "\xc3\xa9") == 0);
    CHECK(parse("\xe6\xbc\xa2", &e) && e.cp == 0x6F22);
    CHECK(parse("\x1b" "x", &e) && e.key == TB_K_CHAR && e.cp == 'x' && e.mods == TB_MOD_ALT);

    /* mouse (SGR 1006), 0-based cells */
    CHECK(parse("\x1b[<0;10;5M", &e) && e.key == TB_K_MOUSE && e.mouse == TB_M_PRESS && e.button == 0 && e.x == 9 && e.y == 4);
    CHECK(parse("\x1b[<2;1;1M", &e) && e.mouse == TB_M_PRESS && e.button == 2);
    CHECK(parse("\x1b[<32;11;5M", &e) && e.key == TB_K_MOUSE && e.mouse == TB_M_DRAG && e.x == 10);
    CHECK(parse("\x1b[<64;1;1M", &e) && e.mouse == TB_M_WHEEL_UP && e.x == 0 && e.y == 0);
    CHECK(parse("\x1b[<65;3;4M", &e) && e.mouse == TB_M_WHEEL_DOWN);
    CHECK(parse("\x1b[<0;10;5m", &e) && e.mouse == TB_M_RELEASE && e.x == 9 && e.y == 4);
    CHECK(parse("\x1b[<16;1;1M", &e) && (e.mods & TB_MOD_CTRL));
    CHECK(parse("\x1b[I", &e) && e.key == TB_K_FOCUS_IN);
    CHECK(parse("\x1b[O", &e) && e.key == TB_K_FOCUS_OUT);

    /* a sequence split over three feeds */
    {
        tb_input in = {{0}, 0};
        CHECK(!tb_input_next(&in, &e, false));
        tb_input_feed(&in, (const unsigned char *)"\x1b[", 2);
        CHECK(!tb_input_next(&in, &e, false));
        tb_input_feed(&in, (const unsigned char *)"<0;1", 4);
        CHECK(!tb_input_next(&in, &e, false));
        tb_input_feed(&in, (const unsigned char *)"0;5M", 4);
        CHECK(tb_input_next(&in, &e, false) && e.key == TB_K_MOUSE && e.x == 9 && e.y == 4);
        CHECK(!tb_input_next(&in, &e, false) && in.len == 0);
        /* a split UTF-8 character */
        tb_input_feed(&in, (const unsigned char *)"\xc3", 1);
        CHECK(!tb_input_next(&in, &e, false));
        tb_input_feed(&in, (const unsigned char *)"\xa9", 1);
        CHECK(tb_input_next(&in, &e, false) && e.cp == 0xE9);
    }

    /* a lone ESC waits for the flush; a flushed half sequence is dropped */
    {
        tb_input in = {{0}, 0};
        tb_input_feed(&in, (const unsigned char *)"\x1b", 1);
        CHECK(!tb_input_next(&in, &e, false));
        CHECK(in.len == 1);
        CHECK(tb_input_next(&in, &e, true) && e.key == TB_K_ESC);
        CHECK(in.len == 0);
        tb_input_feed(&in, (const unsigned char *)"\x1b[1;", 4);
        CHECK(!tb_input_next(&in, &e, true) && in.len == 0);
    }

    /* several events in one read, in order */
    {
        tb_input in = {{0}, 0};
        tb_input_feed(&in, (const unsigned char *)"q\x1b[Aw", 5);
        CHECK(tb_input_next(&in, &e, false) && e.cp == 'q');
        CHECK(tb_input_next(&in, &e, false) && e.key == TB_K_UP);
        CHECK(tb_input_next(&in, &e, false) && e.cp == 'w');
        CHECK(!tb_input_next(&in, &e, false));
    }

    /* garbage: dropped, no overflow, the stream goes on */
    {
        tb_input in = {{0}, 0};
        tb_input_feed(&in, (const unsigned char *)"\x1b[999999999999Xz", 16);
        CHECK(tb_input_next(&in, &e, false) && e.key == TB_K_CHAR && e.cp == 'z');
        CHECK(!tb_input_next(&in, &e, false));
        tb_input_feed(&in, (const unsigned char *)"\x1b[;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;", 76);
        while (tb_input_next(&in, &e, false)) {}
        tb_input_feed(&in, (const unsigned char *)"k", 1);
        CHECK(tb_input_next(&in, &e, true) && e.cp == 'k');
        tb_input_feed(&in, (const unsigned char *)"\xff\xfe\x80y", 4);
        CHECK(tb_input_next(&in, &e, false) && e.cp == 'y');
    }

    /* more bytes than the buffer holds: the excess is dropped, nothing overflows, parsing continues */
    {
        tb_input in = {{0}, 0};
        unsigned char big[300];
        memset(big, 'a', sizeof big);
        tb_input_feed(&in, big, sizeof big);
        CHECK(in.len == sizeof in.buf);
        int n = 0;
        while (tb_input_next(&in, &e, false)) n++;
        CHECK(n == 256);
        tb_input_feed(&in, (const unsigned char *)"\x1b[A", 3);
        CHECK(tb_input_next(&in, &e, false) && e.key == TB_K_UP);
    }

    return check_result("test_tinput");
}
