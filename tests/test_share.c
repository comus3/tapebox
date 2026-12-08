/* share: the command line, the report and the output names */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "share.h"

/* argv strings are writable in a real program: copies in a pool that lives as long as the test */
static char pool[96][40];
static int pool_used;

static bool parse(tb_share_opts *o, char *why, size_t n, int argc, const char *const *args)
{
    static char *argv[16];
    for (int i = 0; i < argc; i++) {
        snprintf(pool[pool_used], sizeof pool[0], "%s", args[i]);
        argv[i] = pool[pool_used++];
    }
    return tb_share_parse(argc, argv, o, why, n);
}

int main(void)
{
    tb_share_opts o;
    char why[256];
    const char *const a1[] = {"a.flac"};
    CHECK(parse(&o, why, sizeof why, 1, a1));
    CHECK(strcmp(o.file, "a.flac") == 0 && o.kinds == 0 && !o.json && !o.out_dir);
    const char *const ah[] = {"--help"};
    CHECK(parse(&o, why, sizeof why, 1, ah) && o.help);
    const char *const a2[] = {"--subtitles", "--json", "--out", "/x", "a.flac"};
    CHECK(parse(&o, why, sizeof why, 5, a2));
    CHECK((o.kinds & TB_SHARE_SUBS) && o.json && strcmp(o.out_dir, "/x") == 0);
    const char *const a3[] = {"a.flac", "--from", "1:05", "--to", "2:00.5"};
    CHECK(parse(&o, why, sizeof why, 5, a3));
    CHECK(o.from == 65.0 && o.to == 120.5);
    const char *const b1[] = {"--bogus", "a.flac"};
    CHECK(!parse(&o, why, sizeof why, 2, b1) && why[0]);
    CHECK(!parse(&o, why, sizeof why, 0, b1) && why[0]);
    const char *const b2[] = {"a.flac", "b.flac"};
    CHECK(!parse(&o, why, sizeof why, 2, b2) && why[0]);
    const char *const b3[] = {"a.flac", "--out"};
    CHECK(!parse(&o, why, sizeof why, 2, b3) && why[0]);
    const char *const b4[] = {"a.flac", "--from", "x"};
    CHECK(!parse(&o, why, sizeof why, 3, b4) && strstr(why, "--from") != NULL);
    const char *const b5[] = {"a.flac", "--from", "9", "--to", "3"};
    CHECK(!parse(&o, why, sizeof why, 5, b5) && why[0]);
    const char *const a5[] = {"a", "--from", "0:05", "--to", "0:12"};
    CHECK(parse(&o, why, sizeof why, 5, a5) && o.from == 5.0 && o.to == 12.0);
    const char *const a6[] = {"a", "--from", "0:05"};
    CHECK(parse(&o, why, sizeof why, 3, a6) && o.from == 5.0 && o.to == 0.0);
    const char *const a7[] = {"a", "--to", "0:12"};
    CHECK(parse(&o, why, sizeof why, 3, a7) && o.from == 0.0 && o.to == 12.0);
    const char *const b6[] = {"a", "--to", "0"};
    CHECK(!parse(&o, why, sizeof why, 3, b6) && strstr(why, "--to must come after --from") != NULL);
    const char *const a4[] = {"--video", "a.flac"};
    CHECK(parse(&o, why, sizeof why, 2, a4) && o.kinds == TB_SHARE_VIDEO);

    /* what this ffmpeg can do: every name present, then each one missing */
    const char *filters = " .. subtitles       V->V       Render text subtitles\n .. showwavespic A->V\n"
                          " .S gradients |->V\n TS geq V->V\n T. alphamerge VV->V\n TS gblur V->V\n"
                          " TS colorchannelmixer V->V\n TS maskedmerge VVV->V\n .. dynaudnorm A->A\n"
                          " T. drawbox V->V\n TS overlay VV->V\n .. color |->V\n";
    const char *encoders = " V....D libx264 \n A....D aac \n S..... mov_text \n";
    CHECK(tb_ffmpeg_lacks(filters, encoders) == NULL);
    {
        /* an ffmpeg before 4.4: no gradients source */
        char old[1024];
        snprintf(old, sizeof old, "%s", filters);
        char *g = strstr(old, " .S gradients |->V\n");
        CHECK(g != NULL);
        if (g) memmove(g, g + strlen(" .S gradients |->V\n"), strlen(g + strlen(" .S gradients |->V\n")) + 1);
        const char *lack = tb_ffmpeg_lacks(old, encoders);
        CHECK(lack && strcmp(lack, "the gradients filter") == 0);
    }
    CHECK(tb_ffmpeg_lacks(" .. showwavespic A->V\n", encoders) &&
          strcmp(tb_ffmpeg_lacks(" .. showwavespic A->V\n", encoders), "the subtitles filter (libass)") == 0);
    CHECK(tb_ffmpeg_lacks(" .. subtitles V->V\n", encoders) &&
          strcmp(tb_ffmpeg_lacks(" .. subtitles V->V\n", encoders), "the showwavespic filter") == 0);
    CHECK(tb_ffmpeg_lacks(filters, " A....D aac \n S..... mov_text \n") &&
          strcmp(tb_ffmpeg_lacks(filters, " A....D aac \n S..... mov_text \n"), "libx264") == 0);
    CHECK(tb_ffmpeg_lacks(filters, " V....D libx264 \n S..... mov_text \n") &&
          strcmp(tb_ffmpeg_lacks(filters, " V....D libx264 \n S..... mov_text \n"), "the aac encoder") == 0);
    CHECK(tb_ffmpeg_lacks(filters, " V....D libx264 \n A....D aac \n") &&
          strcmp(tb_ffmpeg_lacks(filters, " V....D libx264 \n A....D aac \n"), "the mov_text encoder") == 0);
    /* a longer name that starts with the one looked for is not it */
    CHECK(tb_ffmpeg_lacks(filters, " V....D libx264rgb \n A....D aac \n S..... mov_text \n") != NULL);
    CHECK(tb_ffmpeg_lacks("", "") != NULL);

    char note[320];
    tb_share_size_note("a.mp4", 10485760, note, sizeof note);
    CHECK(note[0] == '\0');
    tb_share_size_note("a.mp4", 14900000, note, sizeof note);
    CHECK(strncmp(note, "a.mp4 is 14.2 MB, over the 10 MB", 32) == 0);
    CHECK(strstr(note, "--from MM:SS --to MM:SS") != NULL);

    tb_share_report r;
    memset(&r, 0, sizeof r);
    CHECK(tb_share_exit_code(&r) == 0);
    strcpy(r.recording, "/r/a b.flac");
    strcpy(r.made[0].kind, "srt");
    strcpy(r.made[0].path, "/r/a b.srt");
    r.made[0].bytes = 3;
    r.nmade = 1;
    strcpy(r.skipped[0].kind, "vtt");
    strcpy(r.skipped[0].why, "x \"y\"");
    r.nskipped = 1;
    CHECK(tb_share_exit_code(&r) == 2);
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    tb_share_report_json(&r, f);
    fclose(f);
    CHECK(strcmp(buf, "{\"ok\":true,\"recording\":\"/r/a b.flac\",\"transcript\":false,\"made\":[{\"kind\":\"srt\","
                      "\"path\":\"/r/a b.srt\",\"bytes\":3}],\"skipped\":[{\"kind\":\"vtt\",\"why\":\"x \\\"y\\\"\"}],"
                      "\"notes\":[]}\n") == 0);
    free(buf);
    strcpy(r.error, "boom");
    CHECK(tb_share_exit_code(&r) == 1);
    f = open_memstream(&buf, &len);
    tb_share_report_json(&r, f);
    fclose(f);
    CHECK(strncmp(buf, "{\"ok\":false,\"error\":\"boom\",\"made\":[", 34) == 0);
    free(buf);

    char out[256];
    CHECK(tb_share_out_name("/r", "talk", 0, 0, "html", out, sizeof out) && strcmp(out, "/r/talk.html") == 0);
    CHECK(tb_share_out_name("/r", "talk", 5, 12, "srt", out, sizeof out) && strcmp(out, "/r/talk (0m05s-0m12s).srt") == 0);
    CHECK(!tb_share_out_name("/r", "talk", 0, 0, "srt", out, 8));
    /* two parts under a second apart must not share a name */
    char out2[256];
    CHECK(tb_share_out_name("/r", "a", 0.5, 0.9, "html", out, sizeof out) && strcmp(out, "/r/a (0m00.5s-0m00.9s).html") == 0);
    CHECK(tb_share_out_name("/r", "a", 0.1, 0.4, "html", out2, sizeof out2) && strcmp(out, out2) != 0);
    CHECK(tb_share_out_name("/r", "a", 75.25, 0, "html", out, sizeof out) && strcmp(out, "/r/a (1m15.2s-end).html") == 0);
    CHECK(tb_share_out_name("/r", "a", 5.0, 12.0, "html", out, sizeof out) && strcmp(out, "/r/a (0m05s-0m12s).html") == 0);
    return check_result("test_share");
}
