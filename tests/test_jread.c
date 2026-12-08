#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "jread.h"

static void open(tb_jr *j, const char *text)
{
    tb_jr_open(j, text, strlen(text));
}

static void test_walk(void)
{
    tb_jr j;
    char key[16], text[32];
    double n = 0.0;
    open(&j, " {\"a\": 1.5, \"b\" : \"x\\ny\", \"c\": [1, {\"d\": null}, [true, false]], \"e\": -2e3 } ");
    CHECK(tb_jr_enter(&j, '{'));
    CHECK(tb_jr_key(&j, key, sizeof key) && strcmp(key, "a") == 0);
    CHECK(tb_jr_number(&j, &n) && n == 1.5);
    CHECK(tb_jr_key(&j, key, sizeof key) && strcmp(key, "b") == 0);
    CHECK(tb_jr_copy(&j, text, sizeof text) && strcmp(text, "x\ny") == 0);
    CHECK(tb_jr_key(&j, key, sizeof key) && strcmp(key, "c") == 0);
    CHECK(tb_jr_enter(&j, '['));
    CHECK(tb_jr_item(&j) && tb_jr_number(&j, &n) && n == 1.0);
    CHECK(tb_jr_item(&j) && tb_jr_skip(&j)); /* the object */
    CHECK(tb_jr_item(&j) && tb_jr_skip(&j)); /* the inner array */
    CHECK(!tb_jr_item(&j));
    CHECK(tb_jr_key(&j, key, sizeof key) && strcmp(key, "e") == 0);
    CHECK(tb_jr_number(&j, &n) && n == -2000.0);
    CHECK(!tb_jr_key(&j, key, sizeof key));
    CHECK(tb_jr_done(&j) && !j.bad);

    open(&j, "{}");
    CHECK(tb_jr_enter(&j, '{') && !tb_jr_key(&j, key, sizeof key) && tb_jr_done(&j));
    open(&j, "[]");
    CHECK(tb_jr_enter(&j, '[') && !tb_jr_item(&j) && tb_jr_done(&j));
    open(&j, "[1] x");
    CHECK(tb_jr_skip(&j) && !tb_jr_done(&j));
}

static void test_strings(void)
{
    tb_jr j;
    char text[32];
    char *all = NULL;
    /* escapes, a character written as \u, a pair of them (an emoji-range character), plain UTF-8 */
    open(&j, "\"a\\\"b\\\\c\\/d\\t\\u00e9\\ud83c\\udfb5 \xc3\xa9\"");
    CHECK(tb_jr_text(&j, &all) && all && strcmp(all, "a\"b\\c/d\t\xc3\xa9\xf0\x9f\x8e\xb5 \xc3\xa9") == 0);
    free(all);
    /* a buffer too small: cut between characters, never inside one */
    open(&j, "\"ab\xc3\xa9\xc3\xa9\"");
    CHECK(tb_jr_copy(&j, text, 5) && strcmp(text, "ab\xc3\xa9") == 0);
    open(&j, "\"ab\xc3\xa9\xc3\xa9\"");
    CHECK(tb_jr_copy(&j, text, 4) && strcmp(text, "ab") == 0);
    open(&j, "\"\"");
    CHECK(tb_jr_copy(&j, text, sizeof text) && text[0] == '\0' && tb_jr_done(&j));
    /* a zero written as \u0000 must not end the text early */
    open(&j, "\"a\\u0000b\"");
    CHECK(tb_jr_text(&j, &all) && all && strlen(all) == 5);
    free(all);
}

static void test_bad(void)
{
    static const char *const wrong[] = {
        "\"no end",   "\"bad \\q escape\"", "\"\\u12\"",       "\"\\ud83c alone\"", "\"\\udfb5\"",
        "\"\x80\"",   "\"\xc3\"",          "\"line\nbreak\"", "{\"a\" 1}",        "[1, 2",
        "{\"a\": }",  "tru",               "",                "{\"a\": [1, {\"b\": \"x}]}",
    };
    for (size_t i = 0; i < sizeof wrong / sizeof wrong[0]; i++) {
        tb_jr j;
        open(&j, wrong[i]);
        CHECK(!tb_jr_skip(&j) || !tb_jr_done(&j));
    }
    /* once bad, always bad */
    tb_jr j;
    char key[8];
    double n;
    open(&j, "{\"a\": x}");
    CHECK(tb_jr_enter(&j, '{') && tb_jr_key(&j, key, sizeof key));
    CHECK(!tb_jr_number(&j, &n) && j.bad);
    CHECK(!tb_jr_key(&j, key, sizeof key) && !tb_jr_skip(&j) && !tb_jr_done(&j));
    /* a key longer than the buffer is cut, the walk goes on */
    open(&j, "{\"a-very-long-key\": 1, \"b\": 2}");
    CHECK(tb_jr_enter(&j, '{') && tb_jr_key(&j, key, 4) && strcmp(key, "a-v") == 0 && tb_jr_skip(&j));
    CHECK(tb_jr_key(&j, key, sizeof key) && strcmp(key, "b") == 0);
    /* nesting deeper than anything sane is refused, not followed down the stack */
    static char deep[400];
    memset(deep, '[', sizeof deep - 1);
    open(&j, deep);
    CHECK(!tb_jr_skip(&j));
    tb_jr_open(&j, NULL, 0);
    CHECK(!tb_jr_skip(&j));
}

int main(void)
{
    test_walk();
    test_strings();
    test_bad();
    return check_result("test_jread");
}
