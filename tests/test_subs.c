/* subs: wrapping, timing, cutting, and the SRT / VTT files against the goldens in tests/data/share */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "subs.h"

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *b = malloc(1 << 16);
    size_t n = b ? fread(b, 1, (1 << 16) - 1, f) : 0;
    if (b) b[n] = '\0';
    fclose(f);
    return b;
}

static char *render(const tb_cues *c, bool vtt)
{
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) return NULL;
    bool ok = vtt ? tb_sub_write_vtt(f, c) : tb_sub_write_srt(f, c);
    fclose(f);
    CHECK(ok);
    return buf;
}

static bool clean(const char *s)
{
    for (; *s; s++)
        if (*s == '\r' || ((unsigned char)*s < 0x20 && *s != '\n')) return false;
    return true;
}

int main(void)
{
    char s[32];
    char *w = tb_sub_wrap("Alex: xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx", 42); /* 50 x */
    CHECK(strcmp(w, "Alex:\nxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\nxxxxxxxx") == 0);
    free(w);
    char *u = tb_sub_wrap("日本語 日本語", 3);
    CHECK(strcmp(u, "日本語\n日本語") == 0); /* code points, not bytes */
    free(u);
    u = tb_sub_wrap("  a   b  ", 42);
    CHECK(strcmp(u, "a b") == 0);
    free(u);
    u = tb_sub_wrap("", 42);
    CHECK(u && u[0] == '\0');
    free(u);

    tb_sub_time(3723.5, ',', s, sizeof s);
    CHECK(strcmp(s, "01:02:03,500") == 0);
    tb_sub_time(0.0004, '.', s, sizeof s);
    CHECK(strcmp(s, "00:00:00.000") == 0);
    tb_sub_time(-3.0, '.', s, sizeof s);
    CHECK(strcmp(s, "00:00:00.000") == 0);
    tb_sub_time_ass(3723.456, s, sizeof s);
    CHECK(strcmp(s, "1:02:03.46") == 0);
    tb_sub_time_ass(0.0, s, sizeof s);
    CHECK(strcmp(s, "0:00:00.00") == 0);

    tb_transcript t, c;
    char err[512];
    CHECK(tb_transcript_read_json(&t, TB_TEST_DATA "/share/talk.transcript.json", err, sizeof err));
    CHECK(t.nlines == 7);

    CHECK(tb_transcript_cut(&t, 5.0, 15.0, &c));
    CHECK(c.nlines == 4); /* Ça va (clipped), Zero, plan, odd */
    CHECK(c.lines[0].start == 0.0 && fabs(c.lines[0].end - 0.8) < 1e-9);
    CHECK(fabs(c.lines[3].start - 9.5) < 1e-9 && fabs(c.lines[3].end - 10.0) < 1e-9);
    CHECK(c.nspeakers == 3 && strcmp(c.speakers[1].name, "Sam") == 0);
    tb_transcript_free(&c);
    CHECK(tb_transcript_cut(&t, 6.0, 7.0, &c)); /* the zero-length line only: starts at 6.0, in */
    CHECK(c.nlines == 1);
    tb_transcript_free(&c);
    CHECK(tb_transcript_cut(&t, 6.5, 7.0, &c));
    CHECK(c.nlines == 0);
    tb_transcript_free(&c);
    CHECK(tb_transcript_cut(&t, 20.0, 0.0, &c)); /* no end: the line past the audio is in */
    CHECK(c.nlines == 1);
    tb_transcript_free(&c);

    /* goldens: cut [0, 19.5), cues, srt and vtt byte for byte */
    CHECK(tb_transcript_cut(&t, 0.0, 19.5, &c));
    CHECK(c.nlines == 6);
    tb_cues cues;
    CHECK(tb_cues_build(&cues, &c));
    CHECK(cues.n == 7);
    char *srt = render(&cues, false), *vtt = render(&cues, true);
    char *gs = slurp(TB_TEST_DATA "/share/talk.srt"), *gv = slurp(TB_TEST_DATA "/share/talk.vtt");
    CHECK(srt && gs && strcmp(srt, gs) == 0);
    CHECK(vtt && gv && strcmp(vtt, gv) == 0);
    /* hostile: the speaker's name and the line's text stay text, in both files */
    CHECK(vtt && strstr(vtt, "&lt;/script&gt;&lt;b&gt;bold&lt;/b&gt; &amp;") != NULL);
    CHECK(vtt && strstr(vtt, "&lt;script&gt;alert(1)&lt;/script&gt;: a") != NULL);
    CHECK(vtt && strncmp(vtt, "WEBVTT\n\n", 8) == 0);
    CHECK(srt && clean(srt) && vtt && clean(vtt));
    CHECK(srt && strstr(srt, "After the end") == NULL);
    {
        /* ASS: the golden, written by hand from the rules in subs.h */
        char *ass = NULL;
        size_t alen = 0;
        FILE *af = open_memstream(&ass, &alen);
        CHECK(af && tb_sub_write_ass(af, &cues, &c, "talk", 19.5));
        if (af) fclose(af);
        char *ga = slurp(TB_TEST_DATA "/share/talk.ass");
        CHECK(ass && ga && strcmp(ass, ga) == 0);
        const char *odd = ass ? strstr(ass, "0:00:14.50") : NULL;
        const char *eol = odd ? strchr(odd, '\n') : NULL;
        CHECK(odd && eol);
        if (odd && eol) {
            char row[512];
            snprintf(row, sizeof row, "%.*s", (int)(eol - odd), odd);
            CHECK(strstr(row, "\xef\xbd\x9b\xef\xbc\xbc" "an8\xef\xbd\x9d") != NULL); /* U+FF5B U+FF3C an8 U+FF5D */
            CHECK(strstr(row, "{\\an8}") == NULL);
        }
        CHECK(ass && clean(ass));
        free(ass);
        free(ga);
    }
    free(srt);
    free(vtt);
    free(gs);
    free(gv);
    tb_cues_free(&cues);
    tb_transcript_free(&c);

    tb_transcript h;
    int sp;
    /* SRT cannot escape: "-->" and markup are swapped for look-alikes, VTT escapes them */
    tb_transcript_init(&h);
    sp = tb_transcript_speaker(&h, "a", "Al\n\nex", "mic"); /* names are not tidied: sanitize does it */
    CHECK(tb_transcript_add(&h, 1.0, 3.0, sp, "a --> b <b>x</b> {\\an8} 00:00:01,000 --> 00:00:02,000"));
    CHECK(tb_cues_build(&cues, &h));
    srt = render(&cues, false);
    vtt = render(&cues, true);
    CHECK(srt && strchr(srt, '<') == NULL && strchr(srt, '{') == NULL && strchr(srt, '}') == NULL);
    CHECK(srt && strstr(srt, "\xe2\x80\xb9" "b" "\xe2\x80\xba") != NULL && strstr(srt, "\xef\xbd\x9b" "\\an8") != NULL);
    CHECK(srt && strstr(srt, "Al ex") != NULL && strstr(srt, "\n\n\n") == NULL);
    CHECK(vtt && strstr(vtt, "a --&gt; b &lt;b&gt;") != NULL);
    {
        const char *p = srt;
        int timing = 0;
        while (p && (p = strstr(p, "-->")) != NULL) timing++, p += 3;
        CHECK(timing == 1);
    }
    free(srt);
    free(vtt);
    tb_cues_free(&cues);
    tb_transcript_free(&h);

    /* a forced cut inside a word of 50 two-byte characters: whole characters on every row */
    {
        char word[128] = "";
        for (int i = 0; i < 50; i++) strcat(word, "\xc3\xa9");
        char *r = tb_sub_wrap(word, 42);
        CHECK(r && strlen(r) == 50 * 2 + 1 && r[42 * 2] == '\n');
        free(r);
    }

    /* a zero-length line at the very end does not run past the audio; no cue is empty in time */
    tb_transcript_init(&h);
    h.seconds = 10.0;
    sp = tb_transcript_speaker(&h, "a", "Al", "mic");
    CHECK(tb_transcript_add(&h, 9.8, 9.8, sp, "Late."));
    CHECK(tb_transcript_add(&h, 2.0, 2.0001, sp, "Tiny."));
    CHECK(tb_cues_build(&cues, &h));
    CHECK(cues.n == 2 && cues.v[1].end <= 10.0 + 1e-9 && cues.v[0].end > cues.v[0].start);
    tb_cues_free(&cues);
    tb_transcript_free(&h);

    /* control characters and invalid UTF-8 inside a line never reach the file */
    tb_transcript_init(&h);
    sp = tb_transcript_speaker(&h, "a", "Al\x01ex\xff", "mic");
    CHECK(tb_transcript_add(&h, 1.0, 3.0, sp, "one\x02two three\xe2\x80\xa8 four\r\n\r\nfive"));
    CHECK(tb_cues_build(&cues, &h));
    srt = render(&cues, false);
    CHECK(srt && clean(srt) && strstr(srt, "\xef\xbf\xbd") != NULL);
    CHECK(srt && strstr(srt, "\n\n\n") == NULL);
    free(srt);
    tb_cues_free(&cues);
    tb_transcript_free(&h);

    /* a name longer than a whole cue: the rest of it stays coloured in the next cue */
    tb_transcript_init(&h);
    sp = tb_transcript_speaker(&h, "a",
                               "Averyveryverylongname Averyveryverylongname Averyveryverylongname Averyveryverylongname "
                               "Tail",
                               "mic");
    CHECK(tb_transcript_add(&h, 1.0, 9.0, sp, "Hi there."));
    CHECK(tb_cues_build(&cues, &h));
    CHECK(cues.n == 2 && cues.v[0].prefix == strlen(cues.v[0].text));
    CHECK(cues.n == 2 && strncmp(cues.v[1].text + cues.v[1].prefix - 5, "Tail:", 5) == 0 &&
          strcmp(cues.v[1].text + cues.v[1].prefix, " Hi there.") == 0);
    tb_cues_free(&cues);
    tb_transcript_free(&h);

    /* the legend: eight speakers in four rows; a long title cut with an ellipsis */
    tb_transcript_init(&h);
    for (int i = 0; i < 8; i++) {
        char id[8], nm[8];
        snprintf(id, sizeof id, "s%d", i);
        snprintf(nm, sizeof nm, "P%d", i);
        sp = tb_transcript_speaker(&h, id, nm, "mic");
        CHECK(tb_transcript_add(&h, i, i + 0.5, sp, "Hi."));
    }
    CHECK(tb_cues_build(&cues, &h));
    {
        char *ass = NULL;
        size_t alen = 0;
        FILE *af = open_memstream(&ass, &alen);
        CHECK(af && tb_sub_write_ass(af, &cues, &h, "A title that goes on and on and on, far beyond one row on the frame", 9.0));
        if (af) fclose(af);
        const char *head = ass ? strstr(ass, ",Head,,") : NULL;
        int rows = 0;
        for (const char *p = head; p && *p && *p != '\n'; p++) rows += p[0] == '\\' && p[1] == 'N';
        CHECK(rows == 4);
        CHECK(head && strstr(head, "on, far \xe2\x80\xa6{") != NULL);
        CHECK(ass && strstr(ass, "{\\c&HFFDC78&}P2:{\\r} Hi.") != NULL);
        free(ass);
    }
    tb_cues_free(&cues);
    tb_transcript_free(&h);

    tb_transcript_free(&t);
    return check_result("test_subs");
}
