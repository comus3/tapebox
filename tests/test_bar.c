#include <stdio.h>
#include <string.h>

#include "bar.h"
#include "check.h"
#include "util.h"

static void line_of(const tb_bar_state *s, double now, char *out, size_t n)
{
    tb_buf b;
    tb_buf_init(&b, out, n);
    tb_bar_line(s, now, &b);
}

static bool has(const char *line, const char *part)
{
    return strstr(line, part) != NULL;
}

int main(void)
{
    char line[1024];
    tb_bar_state s;
    tb_bar_init(&s);

    /* nothing heard yet: idle, the dot only */
    line_of(&s, 5, line, sizeof line);
    CHECK(strcmp(line, "{\"text\":\"●\",\"alt\":\"idle\",\"class\":\"idle\",\"tooltip\":\"Tapebox: not recording (middle click: record)\"}\n") == 0);
    CHECK(!tb_bar_ticking(&s));

    /* the clock is seeded by the answer to the watch, then counted here */
    tb_bar_update(&s, "{\"re\":\"watch\",\"ok\":true,\"state\":\"recording\",\"seconds\":70.00}", 100);
    CHECK(tb_bar_ticking(&s));
    line_of(&s, 110, line, sizeof line);
    CHECK(has(line, "\"text\":\"● 1:20\"") && has(line, "\"class\":\"recording\"") && has(line, "\"alt\":\"recording\""));
    line_of(&s, 172.4, line, sizeof line);
    CHECK(has(line, "\"text\":\"● 2:22\""));
    CHECK(line[strlen(line) - 1] == '\n' && strchr(line, '\n') == line + strlen(line) - 1);

    /* an event's own seconds (always 0) never resets a running clock */
    tb_bar_update(&s, "{\"ev\":\"state\",\"state\":\"recording\",\"seconds\":0.00}", 120);
    line_of(&s, 130, line, sizeof line);
    CHECK(has(line, "\"text\":\"● 1:40\""));

    /* pause freezes it (at 70 + 30 = 100 s), and the frozen value does not move */
    tb_bar_update(&s, "{\"ev\":\"state\",\"state\":\"paused\",\"seconds\":0.00}", 130);
    CHECK(!tb_bar_ticking(&s));
    line_of(&s, 500, line, sizeof line);
    CHECK(has(line, "\"text\":\"⏸ 1:40\"") && has(line, "\"class\":\"paused\"") && has(line, "\"alt\":\"paused\""));

    /* resume continues from there */
    tb_bar_update(&s, "{\"ev\":\"state\",\"state\":\"recording\",\"seconds\":0.00}", 600);
    line_of(&s, 605, line, sizeof line);
    CHECK(has(line, "\"text\":\"● 1:45\""));

    /* idle, then a new recording starts again at 0 */
    tb_bar_update(&s, "{\"ev\":\"state\",\"state\":\"idle\",\"seconds\":0.00}", 700);
    line_of(&s, 701, line, sizeof line);
    CHECK(has(line, "\"class\":\"idle\"") && has(line, "\"text\":\"●\""));
    tb_bar_update(&s, "{\"ev\":\"state\",\"state\":\"recording\",\"seconds\":0.00}", 800);
    line_of(&s, 803, line, sizeof line);
    CHECK(has(line, "\"text\":\"● 0:03\""));

    /* a paused answer (a bar started during a pause) */
    tb_bar_init(&s);
    tb_bar_update(&s, "{\"re\":\"watch\",\"state\":\"paused\",\"seconds\":65.00}", 10);
    line_of(&s, 99, line, sizeof line);
    CHECK(has(line, "\"text\":\"⏸ 1:05\""));

    /* lines without a state are ignored */
    tb_bar_update(&s, "{\"ev\":\"lv\",\"t\":3}", 11);
    tb_bar_update(&s, "garbage", 11);
    tb_bar_update(&s, "{\"state\":\"nonsense\"}", 11);
    line_of(&s, 99, line, sizeof line);
    CHECK(has(line, "\"class\":\"paused\""));

    /* an error shows for 10 s, escaped, then the state's class is back */
    tb_bar_init(&s);
    tb_bar_update(&s, "{\"ev\":\"state\",\"state\":\"idle\",\"seconds\":0.00,\"error\":\"disk \\\"full\\\" at C:\\\\rec\"}", 100);
    line_of(&s, 105, line, sizeof line);
    CHECK(has(line, "\"class\":\"error\"") && has(line, "\"alt\":\"idle\""));
    CHECK(has(line, "disk \\\"full\\\" at C:\\\\rec"));
    line_of(&s, 111, line, sizeof line);
    CHECK(has(line, "\"class\":\"idle\"") && !has(line, "disk"));
    /* the same error repeated in later events does not start another 10 s */
    tb_bar_update(&s, "{\"ev\":\"state\",\"state\":\"idle\",\"seconds\":0.00,\"error\":\"disk \\\"full\\\" at C:\\\\rec\"}", 120);
    line_of(&s, 121, line, sizeof line);
    CHECK(has(line, "\"class\":\"idle\""));
    /* a stale error in the answer at connect is not flashed */
    tb_bar_init(&s);
    tb_bar_update(&s, "{\"re\":\"watch\",\"state\":\"idle\",\"seconds\":0.00,\"error\":\"old\"}", 100);
    line_of(&s, 101, line, sizeof line);
    CHECK(has(line, "\"class\":\"idle\""));

    /* a huge error is cut, never overflows, still one valid line */
    char big[4000] = "{\"ev\":\"state\",\"state\":\"idle\",\"error\":\"";
    memset(big + strlen(big), 'x', 3000);
    strcpy(big + strlen(big), "\"}");
    tb_bar_init(&s);
    tb_bar_update(&s, big, 50);
    line_of(&s, 51, line, sizeof line);
    CHECK(has(line, "\"class\":\"error\"") && line[strlen(line) - 1] == '\n');

    /* the engine is gone: back to idle */
    tb_bar_init(&s);
    tb_bar_update(&s, "{\"re\":\"watch\",\"state\":\"recording\",\"seconds\":5.00}", 1);
    tb_bar_gone(&s);
    CHECK(!tb_bar_ticking(&s));
    line_of(&s, 2, line, sizeof line);
    CHECK(has(line, "\"class\":\"idle\"") && has(line, "\"alt\":\"idle\"") && has(line, "\"text\":\"●\""));
    /* an error right before the engine left still shows for the rest of its 10 s */
    tb_bar_init(&s);
    tb_bar_update(&s, "{\"ev\":\"state\",\"state\":\"idle\",\"error\":\"disk full\"}", 100);
    tb_bar_gone(&s);
    line_of(&s, 104, line, sizeof line);
    CHECK(has(line, "\"class\":\"error\"") && has(line, "\"alt\":\"idle\"") && has(line, "disk full"));
    line_of(&s, 111, line, sizeof line);
    CHECK(has(line, "\"class\":\"idle\""));

    /* the worst line: 255 control characters in the error, escaped six bytes each, still one valid line */
    char ctl[2000] = "{\"ev\":\"state\",\"state\":\"idle\",\"error\":\"";
    for (int i = 0; i < 255; i++) strcat(ctl, "\\u0001");
    strcat(ctl, "\"}");
    tb_bar_init(&s);
    tb_bar_update(&s, ctl, 10);
    static char wide[4096];
    line_of(&s, 11, wide, sizeof wide);
    CHECK(has(wide, "\"class\":\"error\"") && strlen(wide) > 1500 && wide[strlen(wide) - 2] == '}' && wide[strlen(wide) - 1] == '\n');
    tb_buf wb;
    tb_buf_init(&wb, wide, sizeof wide);
    tb_bar_line(&s, 11, &wb);
    CHECK(!wb.overflow);

    return check_result("test_bar");
}
