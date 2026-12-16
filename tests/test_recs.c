#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "recs.h"

static char dir[256];

static void put(const char *name, size_t bytes, long mtime)
{
    char path[TB_PATH];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (size_t i = 0; i < bytes; i++) fputc('x', f);
    fclose(f);
    struct timespec ts[2] = {{mtime, 0}, {mtime, 0}};
    utimensat(AT_FDCWD, path, ts, 0);
}

static void put_text(const char *name, const char *text)
{
    char path[TB_PATH];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

static const tb_rec *find(const tb_recs *r, const char *file)
{
    for (int i = 0; i < r->n; i++) {
        const char *slash = strrchr(r->items[i].path, '/');
        if (strcmp(slash + 1, file) == 0) return &r->items[i];
    }
    return NULL;
}

static bool has_to(const tb_move *m, int n, const char *tail)
{
    for (int i = 0; i < n; i++) {
        size_t a = strlen(m[i].to), b = strlen(tail);
        if (a >= b && strcmp(m[i].to + a - b, tail) == 0) return true;
    }
    return false;
}

static void test_list(tb_recs *r)
{
    put("a.flac", 10, 1000);
    put("b.mp3", 10, 3000);
    put("c.flac", 10, 2000);
    put("c (Microphone).flac", 5, 2000);
    put("c (Call).flac", 5, 2000);
    put_text("c.transcript.json", "{\"tapebox_transcript\":1,\"recording\":\"c.flac\",\"lines\":[]}");
    put_text("c.transcript.txt", "hi");
    put("notes.txt", 3, 5000);
    put(".hidden.flac", 3, 5000);
    put("d e \"q\".wav", 0, 500);
    put("sub.flac.d", 1, 1);
    CHECK(tb_recs_scan(r, dir, "") == 4);
    CHECK(r->n == 4);
    CHECK(strcmp(r->items[0].name, "b") == 0 && strcmp(r->items[1].name, "c") == 0);
    CHECK(strcmp(r->items[2].name, "a") == 0 && strcmp(r->items[3].name, "d e \"q\"") == 0);
    const tb_rec *c = find(r, "c.flac");
    CHECK(c && c->stems && c->stem_path[0][0] && c->stem_path[1][0] && !c->stem_path[2][0]);
    CHECK(c && strstr(c->stem_path[0], "c (Call).flac") && strstr(c->stem_path[1], "c (Microphone).flac"));
    CHECK(c && strstr(c->transcript, "c.transcript.json") && strcmp(c->ext, "flac") == 0 && c->size == 10);
    const tb_rec *q = find(r, "d e \"q\".wav");
    CHECK(q && q->size == 0 && q->seconds < 0 && !q->stems && !q->transcript[0]);
    CHECK(find(r, "a.flac") && !find(r, "a.flac")->transcript[0]);
    CHECK(!find(r, "notes.txt") && !find(r, ".hidden.flac") && !find(r, "c (Microphone).flac"));
    /* writing: the file and its per-channel ones are left out */
    char w[TB_PATH];
    snprintf(w, sizeof w, "%s/a.flac", dir);
    CHECK(tb_recs_scan(r, dir, w) == 3 && !find(r, "a.flac"));
    snprintf(w, sizeof w, "%s/c.flac", dir);
    CHECK(tb_recs_scan(r, dir, w) == 3 && !find(r, "c.flac") && !find(r, "c (Call).flac"));
    /* the same question for one path: the UI never reads a file still being written */
    CHECK(tb_recs_is_writing("/r/Rec 1.flac", "/r/Rec 1.flac"));
    CHECK(tb_recs_is_writing("/r/Rec 1 (Microphone).flac", "/r/Rec 1.flac"));
    CHECK(tb_recs_is_writing("/r/Rec 1 (Other sounds).flac", "/r/Rec 1.flac"));
    CHECK(!tb_recs_is_writing("/r/Rec 1 (Microphone).wav", "/r/Rec 1.flac"));
    CHECK(!tb_recs_is_writing("/r/Rec 10.flac", "/r/Rec 1.flac"));
    CHECK(!tb_recs_is_writing("/r/Rec 1 (Call).flac.flac", "/r/Rec 1.flac"));
    CHECK(!tb_recs_is_writing("/r/Rec 1.flac", ""));
    CHECK(!tb_recs_is_writing("/r/Rec 1.flac", NULL));
    CHECK(!tb_recs_is_writing("", "/r/Rec 1.flac"));
    CHECK(tb_recs_is_writing("/r/noext (Call)", "/r/noext"));
    CHECK(tb_recs_scan(r, "/nonexistent-tapebox-dir", "") == -1);
    CHECK(tb_recs_scan(r, dir, "") == 4); /* rescans start clean */
    /* a per-channel file with no recording stands alone */
    put("z (Call).flac", 1, 4000);
    CHECK(tb_recs_scan(r, dir, NULL) == 5 && find(r, "z (Call).flac") != NULL);
    char p[TB_PATH];
    snprintf(p, sizeof p, "%s/z (Call).flac", dir);
    unlink(p);
}

static void test_shared_transcript(tb_recs *r)
{
    put("s.flac", 1, 100);
    put("s.mp3", 1, 200);
    put_text("s.transcript.json", "{\"tapebox_transcript\":1,\"recording\":\"s.flac\"}");
    CHECK(tb_recs_scan(r, dir, "") == 6);
    CHECK(find(r, "s.flac")->transcript[0] != '\0' && find(r, "s.mp3")->transcript[0] == '\0');
    char p[TB_PATH];
    const char *gone[] = {"s.flac", "s.mp3", "s.transcript.json"};
    for (int i = 0; i < 3; i++) {
        snprintf(p, sizeof p, "%s/%s", dir, gone[i]);
        unlink(p);
    }
}

static void test_plans(tb_recs *r)
{
    CHECK(tb_recs_scan(r, dir, "") == 4);
    const tb_rec *c = find(r, "c.flac");
    tb_move mv[TB_MOVE_MAX];
    int nm = -1;
    char why[128];
    if (!c) return;
    /* the target differs by extension (c.flac -> "d e q".flac): free; the existing one is d e "q".wav */
    CHECK(tb_recs_rename_plan(c, "x", mv, &nm, why, sizeof why) && nm == 5);
    CHECK(strcmp(mv[0].from, c->path) == 0 && has_to(mv, nm, "/x.flac") && has_to(mv, nm, "/x (Call).flac"));
    CHECK(has_to(mv, nm, "/x (Microphone).flac") && has_to(mv, nm, "/x.transcript.json"));
    put_text("c.transcript.txt", "hi");
    CHECK(tb_recs_rename_plan(c, " .x. ", mv, &nm, why, sizeof why) && nm == 5 && has_to(mv, nm, "/x.transcript.txt"));
    /* an existing file blocks: a.flac exists */
    CHECK(!tb_recs_rename_plan(c, "a", mv, &nm, why, sizeof why) && nm == 0 && strstr(why, "a.flac"));
    CHECK(tb_recs_rename_plan(c, "c", mv, &nm, why, sizeof why) && nm == 0);
    CHECK(!tb_recs_rename_plan(c, "", mv, &nm, why, sizeof why) && why[0]);
    CHECK(!tb_recs_rename_plan(c, ".", mv, &nm, why, sizeof why));
    CHECK(!tb_recs_rename_plan(c, " .. ", mv, &nm, why, sizeof why));
    char longname[300];
    memset(longname, 'n', sizeof longname - 1);
    longname[sizeof longname - 1] = '\0';
    CHECK(!tb_recs_rename_plan(c, longname, mv, &nm, why, sizeof why));
    /* '/' becomes '-' as in the other window: never a path out of the folder */
    CHECK(tb_recs_rename_plan(c, "a/b", mv, &nm, why, sizeof why) && has_to(mv, nm, "/a-b.flac"));
    CHECK(tb_recs_rename_plan(c, "../etc", mv, &nm, why, sizeof why) && has_to(mv, nm, "/-etc.flac"));
    for (int i = 0; i < nm; i++) CHECK(strchr(mv[i].to + strlen(dir) + 1, '/') == NULL);
    CHECK(tb_recs_rename_plan(c, "caf\xc3\xa9 \"x\"", mv, &nm, why, sizeof why) && has_to(mv, nm, "/caf\xc3\xa9 \"x\".flac"));
    /* a symlink standing in the way blocks too (it is a file), even a dangling one */
    char link[TB_PATH];
    snprintf(link, sizeof link, "%s/ln.flac", dir);
    CHECK(symlink("/nonexistent-target", link) == 0);
    CHECK(!tb_recs_rename_plan(c, "ln", mv, &nm, why, sizeof why));
    unlink(link);
    /* copy targets */
    char out[TB_PATH];
    const tb_rec *a = find(r, "a.flac");
    CHECK(a && tb_recs_copy_target(a, "mp3", out, sizeof out) && strstr(out, "/a.mp3") && !strstr(out, "("));
    put("a.mp3", 1, 1);
    CHECK(tb_recs_copy_target(a, "mp3", out, sizeof out) && strstr(out, "/a (2).mp3"));
    put("a (2).mp3", 1, 1);
    CHECK(tb_recs_copy_target(a, "mp3", out, sizeof out) && strstr(out, "/a (3).mp3"));
    CHECK(!tb_recs_copy_target(a, "m/p3", out, sizeof out) && !tb_recs_copy_target(a, "mp3", out, 8));
}

static void test_scribe_live(void)
{
    char tmpl[] = "/tmp/tb-recs-live-XXXXXX";
    CHECK(mkdtemp(tmpl) != NULL);
    char stub[256];
    snprintf(stub, sizeof stub, "%s/tapebox-scribe", tmpl);
    /* a script, not a copy of sleep: where one program is all the coreutils, a copy under another name does not run */
    FILE *out = fopen(stub, "w");
    CHECK(out != NULL);
    if (out) {
        fputs("#!/bin/sh\nn=0\nwhile [ $n -lt 300 ]; do sleep 0.1; n=$((n + 1)); done\n", out);
        fclose(out);
    }
    chmod(stub, 0755);
    pid_t kid = 0;
    char *argv[] = {stub, NULL};
    CHECK(posix_spawn(&kid, stub, NULL, NULL, argv, environ) == 0);
    char json[512];
    snprintf(json, sizeof json, "{\"pid\":%ld,\"recording\":\"/x/a.flac\",\"state\":\"live\",\"percent\":0,\"seconds_done\":10,\"seconds_recorded\":52.4}", (long)kid);
    put_text("scribe.json", json);
    tb_scribe_info si;
    CHECK(tb_scribe_read(dir, &si) && strcmp(si.state, "live") == 0 && si.seconds_recorded == 52.4 && si.seconds_done == 10 && si.pid == (long)kid);
    kill(kid, SIGKILL);
    waitpid(kid, NULL, 0);
    CHECK(!tb_scribe_read(dir, &si));
    CHECK(!tb_scribe_alive((long)kid));
    snprintf(json, sizeof json, "{\"pid\":%ld,\"recording\":\"/x/a.flac\",\"state\":\"live\",\"seconds_done\":10,\"seconds_recorded\":52.4}", (long)getpid());
    put_text("scribe.json", json);
    prctl(PR_SET_NAME, "test_recs", 0, 0, 0); /* a wrong name */
    CHECK(!tb_scribe_read(dir, &si));
    prctl(PR_SET_NAME, "tapebox-scribe", 0, 0, 0);
    unlink(stub);
    rmdir(tmpl);
}

static void test_scribe(void)
{
    char rec[TB_PATH], state[16], msg[64];
    int pct = -1;
    CHECK(!tb_scribe_status(dir, rec, sizeof rec, state, sizeof state, &pct, msg, sizeof msg));
    char json[512];
    /* the test process stands in for the transcriber: it takes its name */
    prctl(PR_SET_NAME, "tapebox-scribe", 0, 0, 0);
    snprintf(json, sizeof json, "{\"pid\":%ld,\"recording\":\"/x/a \\\"b\\\".flac\",\"state\":\"working\",\"percent\":42,\"msg\":\"\"}\n", (long)getpid());
    put_text("scribe.json", json);
    CHECK(tb_scribe_status(dir, rec, sizeof rec, state, sizeof state, &pct, msg, sizeof msg));
    CHECK(strcmp(rec, "/x/a \"b\".flac") == 0 && strcmp(state, "working") == 0 && pct == 42 && msg[0] == '\0');
    long pid = -1;
    CHECK(tb_scribe_status_pid(dir, rec, sizeof rec, state, sizeof state, &pct, msg, sizeof msg, &pid) && pid == (long)getpid());
    snprintf(json, sizeof json, "{\"pid\":1,\"recording\":\"/x/a.flac\",\"state\":\"working\",\"percent\":5}");
    put_text("scribe.json", json);
    CHECK(!tb_scribe_status(dir, rec, sizeof rec, state, sizeof state, &pct, msg, sizeof msg)); /* a pid that is not the transcriber's */
    put_text("scribe.json", "{\"pid\":999999999,\"recording\":\"/x/a.flac\",\"state\":\"working\",\"percent\":5,\"msg\":\"\"}");
    CHECK(!tb_scribe_status(dir, rec, sizeof rec, state, sizeof state, &pct, msg, sizeof msg)); /* its process is gone */
    put_text("scribe.json", "{\"pid\":999999999,\"recording\":\"/x/a.flac\",\"state\":\"failed\",\"percent\":0,\"msg\":\"no model\",\"more\":[1,{}]}");
    CHECK(tb_scribe_status(dir, rec, sizeof rec, state, sizeof state, &pct, msg, sizeof msg) && strcmp(state, "failed") == 0 && strcmp(msg, "no model") == 0);
    put_text("scribe.json", "{\"pid\":1,\"state\":");
    CHECK(!tb_scribe_status(dir, rec, sizeof rec, state, sizeof state, &pct, msg, sizeof msg));
    put_text("scribe.json", "{\"recording\":\"/x/a.flac\",\"state\":\"working\",\"percent\":5}");
    CHECK(!tb_scribe_status(dir, rec, sizeof rec, state, sizeof state, &pct, msg, sizeof msg)); /* working, no pid */
    put_text("scribe.json", "{\"pid\":0,\"state\":\"working\"}");
    CHECK(!tb_scribe_status(dir, rec, sizeof rec, state, sizeof state, &pct, msg, sizeof msg));
    put_text("scribe.json", "{\"pid\":1e300,\"state\":\"working\"}");
    CHECK(!tb_scribe_status(dir, rec, sizeof rec, state, sizeof state, &pct, msg, sizeof msg)); /* no cast of a huge pid */
    put_text("scribe.json", "{\"pid\":-5,\"state\":\"working\"}");
    CHECK(!tb_scribe_status(dir, rec, sizeof rec, state, sizeof state, &pct, msg, sizeof msg));
    put_text("scribe.json", "{\"pid\":1,\"state\":\"done\",\"percent\":900}");
    CHECK(tb_scribe_status(dir, rec, sizeof rec, state, sizeof state, &pct, msg, sizeof msg) && pct == 100);
}

static void test_many(tb_recs *r)
{
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'/*", dir);
    CHECK(system(cmd) == 0);
    for (int i = 0; i < 1500; i++) {
        char name[32];
        snprintf(name, sizeof name, "f%04d.flac", i);
        put(name, 0, 10000 + i);
    }
    CHECK(tb_recs_scan(r, dir, "") == TB_REC_MAX);
    CHECK(strcmp(r->items[0].name, "f1499") == 0 && strcmp(r->items[TB_REC_MAX - 1].name, "f0476") == 0);
    for (int i = 1; i < r->n; i++) CHECK(r->items[i - 1].mtime > r->items[i].mtime);
}

static void clean_dir(void)
{
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'/*", dir);
    CHECK(system(cmd) == 0);
}

static void test_groups(tb_recs *r)
{
    clean_dir();
    for (int i = 0; i < 300; i++) {
        char name[64];
        snprintf(name, sizeof name, "g%03d.flac", i);
        put(name, 1, 20000 + i);
        snprintf(name, sizeof name, "g%03d (Microphone).flac", i);
        put(name, 1, 20000 + i);
        snprintf(name, sizeof name, "g%03d (Call).flac", i);
        put(name, 1, 20000 + i);
        snprintf(name, sizeof name, "g%03d (Other sounds).flac", i);
        put(name, 1, 20000 + i);
    }
    CHECK(tb_recs_scan(r, dir, "") == 300);
    for (int i = 0; i < r->n; i++)
        CHECK(r->items[i].stems && r->items[i].stem_path[0][0] && r->items[i].stem_path[1][0] && r->items[i].stem_path[2][0] &&
              strstr(r->items[i].stem_path[0], "(Call)") && strstr(r->items[i].stem_path[2], "(Other sounds)"));
    /* over the cap: the oldest groups go whole, no orphan stem shows as a recording */
    clean_dir();
    for (int i = 0; i < 1100; i++) {
        char name[64];
        snprintf(name, sizeof name, "h%04d.flac", i);
        put(name, 1, 30000 + i);
        snprintf(name, sizeof name, "h%04d (Call).flac", i);
        put(name, 1, 30000 + i);
        snprintf(name, sizeof name, "h%04d (Microphone).flac", i);
        put(name, 1, 30000 + i - 2000); /* the stems are older than any recording */
    }
    CHECK(tb_recs_scan(r, dir, "") == TB_REC_MAX);
    CHECK(strcmp(r->items[0].name, "h1099") == 0 && strcmp(r->items[TB_REC_MAX - 1].name, "h0076") == 0);
    for (int i = 0; i < r->n; i++) CHECK(r->items[i].stems && !strchr(r->items[i].name, '('));
    /* a per-channel file whose recording does not exist stands alone, and competes for a place */
    clean_dir();
    put("o (Call).flac", 1, 100);
    put("o (Microphone).flac", 1, 100);
    CHECK(tb_recs_scan(r, dir, "") == 2 && !r->items[0].stems);
}

static void test_ties_and_names(tb_recs *r)
{
    clean_dir();
    /* the same mtime everywhere: the cap keeps the first names, and the order is by name */
    for (int i = 0; i < 1030; i++) {
        char name[32];
        snprintf(name, sizeof name, "t%04d.flac", i);
        put(name, 0, 777);
    }
    CHECK(tb_recs_scan(r, dir, "") == TB_REC_MAX);
    for (int i = 0; i < r->n; i++) {
        char want[16];
        snprintf(want, sizeof want, "t%04d", i);
        CHECK(strcmp(r->items[i].name, want) == 0);
    }
    clean_dir();
    put("x.flac", 1, 5);
    CHECK(tb_recs_scan(r, dir, "") == 1);
    tb_move mv[TB_MOVE_MAX];
    int nm;
    char why[64];
    /* strip(), strip("."), strip(): ". . x" is ". x" */
    CHECK(tb_recs_rename_plan(&r->items[0], ". . y .", mv, &nm, why, sizeof why) && nm == 1 && has_to(mv, nm, "/. . y.flac") == false);
    CHECK(tb_recs_rename_plan(&r->items[0], ". . y", mv, &nm, why, sizeof why) && nm == 1 && has_to(mv, nm, "/. y.flac"));
    CHECK(tb_recs_rename_plan(&r->items[0], "  . z . ", mv, &nm, why, sizeof why) && has_to(mv, nm, "/z.flac"));
}

int main(void)
{
    snprintf(dir, sizeof dir, "/tmp/tb-recs-XXXXXX");
    if (!mkdtemp(dir)) return 1;
    tb_recs r;
    CHECK(tb_recs_init(&r));
    test_list(&r);
    test_shared_transcript(&r);
    test_plans(&r);
    test_scribe();
    test_scribe_live();
    test_many(&r);
    test_groups(&r);
    test_ties_and_names(&r);
    tb_recs_free(&r);
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) return 1;
    return check_result("test_recs");
}
