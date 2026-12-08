#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <string.h>

#include "check.h"
#include "util.h"

/* a process's identity: a child named with parentheses in it, alive, a zombie, then gone */
static void test_proc(void)
{
    char comm[64], state;
    unsigned long long start = 0, again = 0;
    CHECK(tb_proc_stat(getpid(), comm, sizeof comm, &state, &start) && start > 0);
    CHECK(tb_proc_same(getpid(), start) && !tb_proc_same(getpid(), start + 1));
    CHECK(!tb_proc_same(0, start) && !tb_proc_same(-1, start));
    int ready[2];
    CHECK(pipe(ready) == 0);
    pid_t child = fork();
    if (child == 0) {
        prctl(PR_SET_NAME, "a) (b c", 0, 0, 0);
        if (write(ready[1], "x", 1) != 1) _exit(1);
        pause();
        _exit(0);
    }
    CHECK(child > 0);
    if (child <= 0) return;
    char x;
    close(ready[1]);
    CHECK(read(ready[0], &x, 1) == 1);
    close(ready[0]);
    CHECK(tb_proc_stat(child, comm, sizeof comm, &state, &start) && strcmp(comm, "a) (b c") == 0 && state != 'Z');
    CHECK(tb_proc_stat(child, comm, 3, &state, &again) && strcmp(comm, "a)") == 0 && again == start);
    CHECK(tb_proc_same(child, start) && !tb_proc_same(child, start - 1));
    kill(child, SIGKILL);
    siginfo_t info;
    CHECK(waitid(P_PID, (id_t)child, &info, WEXITED | WNOWAIT) == 0); /* dead, not reaped: a zombie */
    CHECK(tb_proc_stat(child, comm, sizeof comm, &state, &again) && state == 'Z');
    CHECK(!tb_proc_same(child, start));
    CHECK(waitpid(child, NULL, 0) == child);
    CHECK(!tb_proc_same(child, start) && !tb_proc_stat(child, comm, sizeof comm, &state, &again));
}

int main(void)
{
    test_proc();
    /* decibels */
    CHECK(fabsf(tb_db_to_gain(0.0f) - 1.0f) < 1e-6f);
    CHECK(fabsf(tb_db_to_gain(-6.0f) - 0.5012f) < 1e-3f);
    CHECK(fabsf(tb_db_to_gain(12.0f) - 3.981f) < 1e-3f);
    CHECK(tb_db_to_gain(TB_DB_OFF) == 0.0f);
    CHECK(tb_db_to_gain(-200.0f) == 0.0f);
    CHECK(tb_db_to_gain(NAN) == 0.0f);
    CHECK(fabsf(tb_gain_to_db(1.0f)) < 1e-5f);
    CHECK(fabsf(tb_gain_to_db(0.2f) + 13.979f) < 1e-2f);
    CHECK(tb_gain_to_db(0.0f) == TB_DB_FLOOR);
    CHECK(tb_gain_to_db(-1.0f) == TB_DB_FLOOR);

    /* copies */
    char small[5];
    CHECK(tb_copy(small, sizeof small, "abcd") && strcmp(small, "abcd") == 0);
    CHECK(!tb_copy(small, sizeof small, "abcde") && strcmp(small, "abcd") == 0);
    CHECK(!tb_copy(small, sizeof small, NULL) && small[0] == '\0');
    CHECK(tb_streq("a", "a") && !tb_streq("a", "b") && !tb_streq(NULL, "a") && !tb_streq("a", NULL));
    CHECK(tb_strcaseeq("FLAC", "flac") && !tb_strcaseeq("flac", "wav"));

    /* globs */
    CHECK(tb_glob("voicefx_*", "voicefx_monitor"));
    CHECK(tb_glob("*", "") && tb_glob("*", "anything"));
    CHECK(tb_glob("a?c", "abc") && !tb_glob("a?c", "ac"));
    CHECK(tb_glob("*fx*", "a voicefx node") && !tb_glob("*box", "boxes"));
    CHECK(tb_glob("exact", "exact") && !tb_glob("exact", "exactly") && !tb_glob("Exact", "exact"));
    CHECK(tb_glob("a*b*c", "aXXbYYc") && !tb_glob("a*b*c", "aXXbYY"));
    CHECK(!tb_glob(NULL, "x") && !tb_glob("x", NULL));

    /* comma lists */
    CHECK(tb_list_has("electron,chrome", "chrome") && tb_list_has(" electron , chrome ", "electron"));
    CHECK(!tb_list_has("electron,chrome", "chro") && !tb_list_has("", "x") && !tb_list_has("a,b", ""));
    CHECK(tb_list_has("Google Chrome,electron", "Google Chrome"));
    CHECK(tb_list_glob("voicefx_*, loop", "voicefx_monitor") && tb_list_glob("voicefx_*, loop", "loop"));
    CHECK(!tb_list_glob("voicefx_*", "tapebox") && !tb_list_glob("", "x") && !tb_list_glob("*", ""));
    char list[32] = "";
    CHECK(tb_list_set(list, sizeof list, "electron", true) && strcmp(list, "electron") == 0);
    CHECK(tb_list_set(list, sizeof list, "chrome", true) && strcmp(list, "electron,chrome") == 0);
    CHECK(tb_list_set(list, sizeof list, "chrome", true) && strcmp(list, "electron,chrome") == 0);
    CHECK(tb_list_set(list, sizeof list, "electron", false) && strcmp(list, "chrome") == 0);
    CHECK(tb_list_set(list, sizeof list, "absent", false) && strcmp(list, "chrome") == 0);
    CHECK(!tb_list_set(list, sizeof list, "a,b", true) && !tb_list_set(list, sizeof list, "", true));
    CHECK(!tb_list_set(list, sizeof list, "a name that is far too long to fit in here", true) && strcmp(list, "chrome") == 0);
    CHECK(tb_list_set(list, sizeof list, "chrome", false) && list[0] == '\0');

    /* the bounded buffer */
    char store[16];
    tb_buf b;
    tb_buf_init(&b, store, sizeof store);
    tb_buf_add(&b, "abc");
    tb_buf_addf(&b, "%d-%s", 12, "x");
    CHECK(!b.overflow && strcmp(store, "abc12-x") == 0 && b.len == 7);
    tb_buf_add(&b, "0123456789");
    CHECK(b.overflow && strcmp(store, "abc12-x") == 0);
    tb_buf_add(&b, "y");
    CHECK(strcmp(store, "abc12-x") == 0); /* once over, nothing more goes in */
    tb_buf_init(&b, store, sizeof store);
    tb_buf_addf(&b, "%s", "0123456789abcdefgh");
    CHECK(b.overflow && store[0] == '\0');

    /* JSON out and back */
    char json[256], out[64];
    tb_buf_init(&b, json, sizeof json);
    tb_buf_add(&b, "{\"msg\":");
    tb_buf_json(&b, "say \"hi\"\\ now\nline 2\ttab \x01");
    tb_buf_add(&b, ",\"ok\":true,\"inner\":{\"msg\":\"wrong one\",\"ok\":false},\"last\":\"z\"}");
    CHECK(!b.overflow);
    CHECK(strstr(json, "\\\"hi\\\"\\\\ now\\nline 2\\ttab \\u0001") != NULL);
    CHECK(tb_json_str(json, "msg", out, sizeof out) && strcmp(out, "say \"hi\"\\ now\nline 2\ttab \x01") == 0);
    CHECK(tb_json_str(json, "last", out, sizeof out) && strcmp(out, "z") == 0);
    CHECK(!tb_json_str(json, "absent", out, sizeof out) && out[0] == '\0');
    CHECK(!tb_json_str(json, "ok", out, sizeof out)); /* not a string */
    bool flag = false;
    double num = 0;
    CHECK(tb_json_num("{\"a\":{\"n\":1},\"n\":-2.50,\"s\":\"3\"}", "n", &num) && num < -2.49 && num > -2.51);
    CHECK(!tb_json_num("{\"s\":\"3\",\"x\":1e999}", "s", &num) && !tb_json_num("{\"x\":1e999}", "x", &num) && !tb_json_num("{}", "n", &num));
    CHECK(tb_json_bool(json, "ok", &flag) && flag); /* the top-level one, not inner's */
    CHECK(!tb_json_bool(json, "msg", &flag) && !tb_json_bool(json, "absent", &flag));
    char tiny[4];
    CHECK(!tb_json_str(json, "msg", tiny, sizeof tiny)); /* does not fit: refused, not cut silently */
    CHECK(!tb_json_str("{\"msg\":\"never closed", "msg", out, sizeof out));
    CHECK(tb_json_str("{\"name\":\"voicefx_mic\"}", "name", out, sizeof out) && strcmp(out, "voicefx_mic") == 0);
    CHECK(tb_json_str("{ \"name\" : \"spaced\" }", "name", out, sizeof out) && strcmp(out, "spaced") == 0);

    /* clocks */
    char clock[16];
    tb_clock(0.0, clock, sizeof clock);
    CHECK(strcmp(clock, "0:00") == 0);
    tb_clock(83.9, clock, sizeof clock);
    CHECK(strcmp(clock, "1:23") == 0);
    tb_clock(3723.0, clock, sizeof clock);
    CHECK(strcmp(clock, "1:02:03") == 0);
    tb_clock(-5.0, clock, sizeof clock);
    CHECK(strcmp(clock, "0:00") == 0);
    tb_clock(NAN, clock, sizeof clock);
    CHECK(strcmp(clock, "0:00") == 0);

    double secs;
    CHECK(tb_clock_parse("75", &secs) && secs == 75.0);
    CHECK(tb_clock_parse("1:15", &secs) && secs == 75.0);
    CHECK(tb_clock_parse("0:01:15", &secs) && secs == 75.0);
    CHECK(tb_clock_parse("1:15.5", &secs) && secs == 75.5);
    const char *const bad[] = {"", "1:75", "-3", "1:2:3:4", "abc", "1:", ":5", "1:5.5:3", "+3", "1e2", "inf", "0x10", "1:60", " 5"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(!tb_clock_parse(bad[i], &secs));
    return check_result("test_util");
}
