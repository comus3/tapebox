#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "transcript.h"

static char dir[] = "/tmp/tapebox-test-transcript-XXXXXX";

static char *slurp(const char *path)
{
    static char text[16384];
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = '\0';
    return text;
}

static void test_lines(void)
{
    tb_transcript t;
    tb_transcript_init(&t);
    int me = tb_transcript_speaker(&t, "mic-1", "Me", "mic"), call = tb_transcript_speaker(&t, "call-1", "Call", "call");
    CHECK(me == 0 && call == 1);
    CHECK(tb_transcript_speaker(&t, "mic-1", "Somebody", "mix") == 0 && strcmp(t.speakers[0].name, "Me") == 0);
    /* tidied on the way in: spaces, control characters, bytes that are no UTF-8 */
    CHECK(tb_transcript_add(&t, 5.0, 7.0, call, "  Bonjour \t tout   le monde.\n"));
    CHECK(strcmp(t.lines[0].text, "Bonjour tout le monde.") == 0);
    CHECK(tb_transcript_add(&t, 1.0, 2.0, me, "caf\xc3\xa9 \xff\xc3 ok"));
    CHECK(strcmp(t.lines[1].text, "caf\xc3\xa9 ok") == 0);
    /* nothing said: not a line */
    CHECK(!tb_transcript_add(&t, 1.0, 2.0, me, " ... "));
    CHECK(!tb_transcript_add(&t, 1.0, 2.0, me, ""));
    CHECK(!tb_transcript_add(&t, 1.0, 2.0, 7, "no such speaker"));
    CHECK(tb_transcript_add(&t, 3.0, 2.0, me, "ends before it starts") && t.lines[2].end == 3.0);
    CHECK(t.nlines == 3);
    /* by start; lines that start together stay as they came */
    CHECK(tb_transcript_add(&t, 1.0, 1.5, call, "second at one"));
    tb_transcript_sort(&t);
    CHECK(t.lines[0].start == 1.0 && t.lines[0].speaker == me && t.lines[1].speaker == call);
    CHECK(t.lines[2].start == 3.0 && t.lines[3].start == 5.0);
    tb_transcript_free(&t);
    CHECK(t.nlines == 0 && t.lines == NULL);
}

static void test_clean(void)
{
    tb_transcript t;
    tb_transcript_init(&t);
    int a = tb_transcript_speaker(&t, "mix-1", "Speaker 1", "mix"), b = tb_transcript_speaker(&t, "mix-2", "Speaker 2", "mix");
    tb_transcript_add(&t, 0.0, 1.0, a, "On commence.");
    tb_transcript_add(&t, 2.0, 3.0, a, "Sous-titres r\xc3\xa9""alis\xc3\xa9s par la communaut\xc3\xa9 d'Amara.org");
    tb_transcript_add(&t, 4.0, 5.0, b, "Thanks for watching!");
    tb_transcript_add(&t, 6.0, 7.0, b, "Oui.");
    tb_transcript_add(&t, 8.0, 9.0, b, "Oui.");
    tb_transcript_add(&t, 10.0, 11.0, a, "D'accord.");
    tb_transcript_add(&t, 12.0, 13.0, b, "oui");  /* the third time in a row for this speaker: a loop */
    tb_transcript_add(&t, 14.0, 15.0, b, "Oui !"); /* and the fourth */
    tb_transcript_add(&t, 16.0, 17.0, b, "Non.");
    tb_transcript_add(&t, 18.0, 19.0, b, "Oui.");  /* a new run: kept */
    /* a long line that happens to hold such words is somebody talking about them */
    tb_transcript_add(&t, 20.0, 30.0, a,
                      "He ended every single one of his videos by saying thanks for watching and then asking people to subscribe.");
    tb_transcript_clean(&t);
    CHECK(t.nlines == 7 && t.dropped == 4);
    CHECK(strcmp(t.lines[0].text, "On commence.") == 0 && strcmp(t.lines[1].text, "Oui.") == 0);
    CHECK(strcmp(t.lines[3].text, "D'accord.") == 0 && strcmp(t.lines[4].text, "Non.") == 0);
    CHECK(t.lines[6].start == 20.0);
    tb_transcript_free(&t);
}

static void test_echo(void)
{
    CHECK(tb_words_echo("le budget est vot\xc3\xa9", "Alors, le budget est vot\xc3\xa9 depuis hier.") == 1.0);
    CHECK(tb_words_echo("Le budget, EST vot\xc3\xa9 !", "le budget est vot\xc3\xa9") == 1.0);
    CHECK(tb_words_echo("on se voit demain matin", "le budget est vot\xc3\xa9") == 0.0);
    CHECK(tb_words_echo("the budget is not voted yet", "the budget is voted") > 0.6);
    CHECK(tb_words_echo("voted is budget the", "the budget is voted") < 0.3); /* the order counts */
    CHECK(tb_words_echo("", "anything") == 0.0 && tb_words_echo("anything", "") == 0.0);
    CHECK(tb_words_echo("l'homme et la puce", "l homme et la puce") < 1.0); /* l'homme is one word */

    tb_transcript t;
    tb_transcript_init(&t);
    int me = tb_transcript_speaker(&t, "mic-1", "Me", "mic"), call = tb_transcript_speaker(&t, "call-1", "Call", "call");
    tb_transcript_add(&t, 0.0, 3.0, me, "Tu as regard\xc3\xa9 le devis ?");
    tb_transcript_add(&t, 4.0, 9.0, call, "Oui, le devis est bon, on peut signer la semaine prochaine.");
    tb_transcript_add(&t, 4.3, 9.2, me, "le devis est bon on peut signer la semaine prochaine"); /* the loudspeakers */
    tb_transcript_add(&t, 10.0, 12.0, me, "Parfait, on signe.");
    tb_transcript_add(&t, 40.0, 45.0, me, "Oui, le devis est bon, on peut signer la semaine prochaine."); /* said later, by me */
    tb_transcript_add(&t, 50.0, 51.0, call, "Oui oui.");
    tb_transcript_add(&t, 50.1, 51.0, me, "Oui oui."); /* too short to tell: kept */
    tb_transcript_sort(&t);
    tb_transcript_drop_echo(&t, "call", "mic");
    CHECK(t.echoes == 1 && t.nlines == 6);
    CHECK(strcmp(t.lines[1].text, "Oui, le devis est bon, on peut signer la semaine prochaine.") == 0 && t.lines[1].speaker == call);
    CHECK(t.lines[2].start == 10.0 && t.lines[3].start == 40.0);
    tb_transcript_free(&t);
}

static void test_tally(void)
{
    tb_transcript t;
    tb_transcript_init(&t);
    int a = tb_transcript_speaker(&t, "mic-1", "Me", "mic");
    tb_transcript_speaker(&t, "mic-2", "Nobody", "mic");
    int c = tb_transcript_speaker(&t, "call-1", "Call", "call");
    tb_transcript_add(&t, 0.0, 2.0, a, "one");
    tb_transcript_add(&t, 3.0, 4.5, c, "two");
    tb_transcript_add(&t, 5.0, 6.0, a, "three");
    tb_transcript_tally(&t);
    CHECK(t.nspeakers == 2 && strcmp(t.speakers[1].id, "call-1") == 0);
    CHECK(t.speakers[0].seconds == 3.0 && t.speakers[1].seconds == 1.5);
    CHECK(t.lines[1].speaker == 1 && t.lines[2].speaker == 0);
    CHECK(tb_transcript_rename(&t, "call-1", "  J\xc3\xa9r\xc3\xa9my \n") && strcmp(t.speakers[1].name, "J\xc3\xa9r\xc3\xa9my") == 0);
    CHECK(tb_transcript_rename(&t, "call-1", "   ") && strcmp(t.speakers[1].name, "call-1") == 0);
    CHECK(!tb_transcript_rename(&t, "call-9", "x"));
    /* the table has an end */
    for (int i = 0; i < TB_SPEAKER_MAX + 2; i++) {
        char id[16];
        snprintf(id, sizeof id, "v-%d", i);
        int at = tb_transcript_speaker(&t, id, NULL, "mix");
        CHECK(at < TB_SPEAKER_MAX);
        if (i >= TB_SPEAKER_MAX - 2) CHECK(at == -1);
    }
    tb_transcript_free(&t);
}

static void test_files(void)
{
    char json[128], text[128], err[256] = "";
    snprintf(json, sizeof json, "%s/talk.transcript.json", dir);
    snprintf(text, sizeof text, "%s/talk.transcript.txt", dir);
    tb_transcript t, back;
    tb_transcript_init(&t);
    snprintf(t.recording, sizeof t.recording, "Meeting \"budget\" 2026.flac");
    snprintf(t.language, sizeof t.language, "fr");
    snprintf(t.language_name, sizeof t.language_name, "French");
    snprintf(t.model, sizeof t.model, "large-v3-turbo");
    snprintf(t.made, sizeof t.made, "2026-12-08 01:23");
    t.seconds = 3725.0;
    t.dropped = 2;
    t.echoes = 1;
    int me = tb_transcript_speaker(&t, "mic-1", "Me", "mic"), call = tb_transcript_speaker(&t, "call-1", "J\xc3\xa9r\xc3\xa9my \\ \"JD\"", "call");
    tb_transcript_add(&t, 0.5, 4.0, me, "Bon, on fait le point.");
    tb_transcript_add(&t, 4.5, 8.0, me, "Tu as vu le devis ?");
    tb_transcript_add(&t, 9.0, 12.0, call, "Oui : \"c'est bon\" \\o/ \xf0\x9f\x8e\xb5.");
    tb_transcript_add(&t, 20.0, 22.0, call, "Apr\xc3\xa8s un silence.");
    tb_transcript_add(&t, 3700.0, 3702.0, me, "Fin.");
    tb_transcript_tally(&t);
    CHECK(tb_transcript_write_json(&t, json, err, sizeof err));
    CHECK(tb_transcript_write_text(&t, text, err, sizeof err));
    char part[160];
    snprintf(part, sizeof part, "%s.part", json);
    CHECK(access(part, F_OK) != 0); /* nothing left beside the file */

    const char *said = slurp(text);
    CHECK(said && strcmp(said, "Meeting \"budget\" 2026\n"
                               "Length 1:02:05, French, with Me and J\xc3\xa9r\xc3\xa9my \\ \"JD\"\n"
                               "\n"
                               "[0:00] Me: Bon, on fait le point. Tu as vu le devis ?\n"
                               "\n"
                               "[0:09] J\xc3\xa9r\xc3\xa9my \\ \"JD\": Oui : \"c'est bon\" \\o/ \xf0\x9f\x8e\xb5.\n"
                               "\n"
                               "[0:20] J\xc3\xa9r\xc3\xa9my \\ \"JD\": Apr\xc3\xa8s un silence.\n"
                               "\n"
                               "[1:01:40] Me: Fin.\n") == 0);

    CHECK(tb_transcript_read_json(&back, json, err, sizeof err));
    CHECK(strcmp(back.recording, t.recording) == 0 && strcmp(back.language, "fr") == 0);
    CHECK(strcmp(back.language_name, "French") == 0 && strcmp(back.model, "large-v3-turbo") == 0);
    CHECK(strcmp(back.made, "2026-12-08 01:23") == 0 && back.seconds == 3725.0 && back.dropped == 2 && back.echoes == 1);
    CHECK(back.nspeakers == 2 && strcmp(back.speakers[1].name, t.speakers[1].name) == 0);
    CHECK(strcmp(back.speakers[1].source, "call") == 0 && back.speakers[0].seconds == 0.0);
    CHECK(back.nlines == 5 && strcmp(back.lines[2].text, t.lines[2].text) == 0 && back.lines[2].speaker == 1);
    CHECK(back.lines[4].start == 3700.0 && back.lines[4].end == 3702.0);
    tb_transcript_free(&back);

    /* one voice only: no names in the text; nobody at all: said so */
    tb_transcript one;
    tb_transcript_init(&one);
    snprintf(one.recording, sizeof one.recording, "memo.wav");
    one.seconds = 61.0;
    int only = tb_transcript_speaker(&one, "mix-1", "Speaker 1", "mix");
    tb_transcript_add(&one, 2.0, 5.0, only, "Penser au devis.");
    CHECK(tb_transcript_write_text(&one, text, err, sizeof err));
    said = slurp(text);
    CHECK(said && strcmp(said, "memo\nLength 1:01\n\n[0:02] Penser au devis.\n") == 0);
    tb_transcript_free(&one);
    tb_transcript_init(&one);
    snprintf(one.recording, sizeof one.recording, "silence.wav");
    CHECK(tb_transcript_write_text(&one, text, err, sizeof err));
    said = slurp(text);
    CHECK(said && strstr(said, "Nobody speaks in this recording.") != NULL);
    CHECK(tb_transcript_write_json(&one, json, err, sizeof err) && tb_transcript_read_json(&back, json, err, sizeof err));
    CHECK(back.nlines == 0 && back.nspeakers == 0);
    tb_transcript_free(&back);
    tb_transcript_free(&one);

    /* a long speech is cut into paragraphs */
    tb_transcript_init(&one);
    only = tb_transcript_speaker(&one, "mix-1", "Speaker 1", "mix");
    for (int i = 0; i < 40; i++)
        tb_transcript_add(&one, i * 3.0, i * 3.0 + 2.9, only, "Une phrase de taille moyenne pour remplir le paragraphe.");
    CHECK(tb_transcript_write_text(&one, text, err, sizeof err));
    said = slurp(text);
    int paragraphs = 0;
    for (const char *p = said; p && (p = strstr(p, "\n[")) != NULL; p++) paragraphs++;
    CHECK(paragraphs >= 3 && paragraphs <= 6);
    tb_transcript_free(&one);
    tb_transcript_free(&t);

    /* what another program made of the file: keys in another order, extra ones, a speaker only a line names */
    FILE *f = fopen(json, "w");
    CHECK(f != NULL);
    if (f) {
        fputs("{\"lines\":[{\"text\":\"late\",\"speaker\":\"b\",\"end\":9,\"start\":8,\"extra\":[1,{\"x\":2}]},"
              "{\"start\":1,\"end\":2,\"speaker\":\"a\",\"text\":\"early \\u00e9\"}],"
              "\"speakers\":[{\"name\":\"Alice\",\"id\":\"a\",\"source\":\"mix\"}],\"future\":{\"k\":[]},"
              "\"tapebox_transcript\":1}",
              f);
        fclose(f);
    }
    CHECK(tb_transcript_read_json(&back, json, err, sizeof err));
    CHECK(back.nlines == 2 && strcmp(back.lines[0].text, "early \xc3\xa9") == 0);
    CHECK(back.nspeakers == 2 && strcmp(back.speakers[back.lines[0].speaker].name, "Alice") == 0);
    CHECK(strcmp(back.speakers[back.lines[1].speaker].name, "b") == 0);
    tb_transcript_free(&back);

    static const char *const wrong[] = {"", "[]", "{\"lines\":[]}", "{\"tapebox_transcript\":1,\"lines\":[{\"text\":\"x\"}]}",
                                        "{\"tapebox_transcript\":1,\"lines\":[", "not json at all"};
    for (size_t i = 0; i < sizeof wrong / sizeof wrong[0]; i++) {
        f = fopen(json, "w");
        if (f) {
            fputs(wrong[i], f);
            fclose(f);
        }
        CHECK(!tb_transcript_read_json(&back, json, err, sizeof err) && strstr(err, "not a transcript") != NULL);
    }
    unlink(json);
    CHECK(!tb_transcript_read_json(&back, json, err, sizeof err));
    unlink(text);
    /* a folder that is not there: said, nothing written */
    CHECK(!tb_transcript_write_text(&back, "/nonexistent-tapebox/x.txt", err, sizeof err) && err[0]);
}

/* a transcript written while the recording is still made says so; a finished one has no such key */
static void test_live_flag(void)
{
    char json[128], err[256] = "";
    snprintf(json, sizeof json, "%s/live.transcript.json", dir);
    tb_transcript t, back;
    tb_transcript_init(&t);
    snprintf(t.recording, sizeof t.recording, "live.flac");
    t.live = true;
    int me = tb_transcript_speaker(&t, "mic-1", "Me", "mic");
    tb_transcript_add(&t, 0.5, 2.0, me, "Still recording.");
    CHECK(tb_transcript_write_json(&t, json, err, sizeof err));
    const char *said = slurp(json);
    CHECK(said && strstr(said, "{\"tapebox_transcript\":1,\n\"live\":true,") != NULL);
    CHECK(tb_transcript_read_json(&back, json, err, sizeof err) && back.live);
    tb_transcript_free(&back);
    t.live = false;
    CHECK(tb_transcript_write_json(&t, json, err, sizeof err));
    said = slurp(json);
    CHECK(said && strstr(said, "\"live\"") == NULL);
    CHECK(tb_transcript_read_json(&back, json, err, sizeof err) && !back.live);
    tb_transcript_free(&back);
    tb_transcript_free(&t);
    unlink(json);
}

int main(void)
{
    if (!mkdtemp(dir)) return 1;
    test_lines();
    test_clean();
    test_echo();
    test_tally();
    test_files();
    test_live_flag();
    rmdir(dir);
    return check_result("test_transcript");
}
