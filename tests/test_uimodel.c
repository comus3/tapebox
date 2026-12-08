#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "uimodel.h"

static bool near(float a, float b, float eps)
{
    return fabsf(a - b) < eps;
}

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *text = malloc(1 << 16);
    *len = text ? fread(text, 1, (1 << 16) - 1, f) : 0;
    fclose(f);
    return text;
}

static void test_state(tb_ui_state *st, tb_ui_levels *lv)
{
    size_t len = 0;
    char *text = slurp(TB_TEST_DATA "/status.json", &len);
    CHECK(text != NULL && len > 100);
    if (!text) return;
    while (len > 0 && text[len - 1] == '\n') len--;
    CHECK(tb_ui_parse(text, len, st, lv) == 's');
    CHECK(st->pid == 4242); /* the engine's process, for the resource panel */
    CHECK(st->state == TB_IDLE && st->rate == 48000 && st->listening && st->limiter && !st->stems);
    CHECK(strcmp(st->format, "flac") == 0 && st->nformats == 3 && strcmp(st->formats[2], "opus") == 0);
    CHECK(strstr(st->last, "\"") != NULL && strstr(st->last, "\xc3\xbc") != NULL);
    CHECK(strcmp(st->folder, "/home/user/Calls") == 0 && strcmp(st->language, "en") == 0);
    CHECK(near(st->master, -1.5f, 0.01f));
    CHECK(near(st->ch[0].volume, 0.0f, 0.01f) && st->ch[0].feeding == 1 && !st->ch[0].mute);
    CHECK(near(st->ch[1].volume, -6.5f, 0.01f) && st->ch[1].mute && st->call_auto);
    CHECK(near(st->ch[2].volume, -20.0f, 0.01f) && st->ch[2].feeding == 2);
    CHECK(strcmp(st->mic_source, "auto") == 0 && strcmp(st->mic_label, "USB Microphone") == 0 && st->mic_present);
    CHECK(st->nsources == 2 && strcmp(st->sources[0].label, "USB Microphone") == 0 && st->sources[0].is_default);
    CHECK(strcmp(st->sources[1].name, "alsa_input.pci-builtin") == 0 && !st->sources[1].is_default);
    CHECK(st->napps == 2 && strcmp(st->apps[0].id, "firefox") == 0 && strcmp(st->apps[0].channel, "other") == 0);
    CHECK(st->apps[0].feeding && !st->apps[0].pinned && !st->apps[0].on_mic);
    CHECK(strcmp(st->apps[1].label, "Discord") == 0 && st->apps[1].pinned && st->apps[1].on_mic && !st->apps[1].feeding);

    /* an event and a recording answer */
    const char ev[] = "{\"ev\":\"state\",\"state\":\"recording\",\"file\":\"/x/a.flac\",\"seconds\":12.50,\"future\":{\"a\":[1,2]}}";
    CHECK(tb_ui_parse(ev, strlen(ev), st, lv) == 's');
    CHECK(st->state == TB_RECORDING && strcmp(st->file, "/x/a.flac") == 0 && near((float)st->seconds, 12.5f, 0.01f));
    CHECK(st->napps == 2 && st->rate == 48000); /* what the line does not name stays */
    const char pa[] = "{\"re\":\"pause\",\"ok\":true,\"state\":\"paused\"}";
    CHECK(tb_ui_parse(pa, strlen(pa), st, lv) == 's' && st->state == TB_PAUSED);
    free(text);
}

static void test_levels_and_garbage(tb_ui_state *st, tb_ui_levels *lv)
{
    const char l[] = "{\"ev\":\"lv\",\"t\":3.25,\"mic\":[-12.5,-14.0],\"call\":[-120.0,-30.5],\"other\":[-6.0,-6.0],\"out\":[-3.0,-4.5],\"gr\":2.5}";
    CHECK(tb_ui_parse(l, strlen(l), st, lv) == 'l');
    CHECK(near((float)lv->t, 3.25f, 0.001f) && near(lv->in[0][0], -12.5f, 0.01f) && near(lv->in[0][1], -14.0f, 0.01f));
    CHECK(near(lv->in[1][1], -30.5f, 0.01f) && near(lv->in[2][0], -6.0f, 0.01f));
    CHECK(near(lv->out[0], -3.0f, 0.01f) && near(lv->out[1], -4.5f, 0.01f) && near(lv->gr, 2.5f, 0.01f));
    const char real[] = "{\"ev\":\"lv\",\"t\":0.00,\"mic\":[-120.0,-120.0],\"call\":[-120.0,-120.0],\"other\":[-120.0,-120.0],\"out\":[-120.0,-120.0],\"gr\":0.0}";
    CHECK(tb_ui_parse(real, strlen(real), st, lv) == 'l' && near(lv->out[1], -120.0f, 0.01f));

    /* truncated or odd: nothing changes */
    tb_ui_state before = *st;
    tb_ui_levels lbefore = *lv;
    const char cut[] = "{\"ev\":\"state\",\"state\":\"recording\",\"file\":\"/x/b.fl";
    CHECK(tb_ui_parse(cut, strlen(cut), st, lv) == 0);
    CHECK(tb_ui_parse(l, strlen(l) - 3, st, lv) == 0);
    CHECK(tb_ui_parse("", 0, st, lv) == 0 && tb_ui_parse("not json", 8, st, lv) == 0 && tb_ui_parse("[1,2]", 5, st, lv) == 0);
    CHECK(tb_ui_parse(NULL, 0, st, lv) == 0);
    CHECK(tb_ui_parse("{\"ev\":\"other\",\"x\":1}", 20, st, lv) == 0);
    CHECK(memcmp(&before, st, sizeof before) == 0 && memcmp(&lbefore, lv, sizeof lbefore) == 0);
    /* numbers out of range are cut, an unknown state word keeps the old state */
    const char rec[] = "{\"state\":\"recording\"}";
    CHECK(tb_ui_parse(rec, strlen(rec), st, lv) == 's' && st->state == TB_RECORDING);
    const char wild[] = "{\"state\":\"banana\",\"rate\":1e300,\"mic\":{\"feeding\":-1e300},\"call\":{\"feeding\":1e30},\"dropped\":1e300,\"seconds\":1e999}";
    CHECK(tb_ui_parse(wild, strlen(wild), st, lv) == 's' && st->state == TB_RECORDING);
    const char badpid[] = "{\"state\":\"recording\",\"pid\":-5}";
    CHECK(tb_ui_parse(badpid, strlen(badpid), st, lv) == 's' && st->pid == 0); /* not a process: none */
    CHECK(st->rate == INT_MAX && st->ch[0].feeding == INT_MIN && st->ch[1].feeding == INT_MAX && st->dropped == 0);
    const char neg[] = "{\"state\":\"idle\",\"rate\":-1e300}";
    CHECK(tb_ui_parse(neg, strlen(neg), st, lv) == 's' && st->state == TB_IDLE && st->rate == INT_MIN);
    /* wrong types under known keys are ignored */
    const char odd[] = "{\"state\":\"idle\",\"rate\":\"fast\",\"mic\":7,\"apps\":{},\"stems\":3}";
    CHECK(tb_ui_parse(odd, strlen(odd), st, lv) == 's');
}

static void test_hostile(tb_ui_state *st, tb_ui_levels *lv)
{
    /* 200 apps */
    size_t cap = 200 * 120 + 200;
    char *big = malloc(cap);
    CHECK(big != NULL);
    if (!big) return;
    size_t n = (size_t)snprintf(big, cap, "{\"state\":\"idle\",\"apps\":[");
    for (int i = 0; i < 200; i++)
        n += (size_t)snprintf(big + n, cap - n, "%s{\"id\":\"app%d\",\"label\":\"L%d\",\"channel\":\"call\",\"streams\":1}", i ? "," : "", i, i);
    n += (size_t)snprintf(big + n, cap - n, "]}");
    CHECK(tb_ui_parse(big, n, st, lv) == 's');
    CHECK(st->napps == TB_UI_APPS && strcmp(st->apps[63].id, "app63") == 0);
    free(big);

    /* a 5000-character label and path, a long source name, a long mic label */
    size_t cap2 = 60000;
    char *huge = malloc(cap2);
    CHECK(huge != NULL);
    if (!huge) return;
    char *fill = malloc(5001);
    memset(fill, 'x', 5000);
    fill[5000] = '\0';
    n = (size_t)snprintf(huge, cap2,
                         "{\"state\":\"recording\",\"file\":\"%s\",\"error\":\"%s\",\"format\":\"%s\",\"mic\":{\"source\":\"%s\",\"label\":\"%s\"},"
                         "\"sources\":[{\"name\":\"%s\",\"label\":\"%s\"}],\"apps\":[{\"id\":\"%s\",\"label\":\"%s\",\"channel\":\"%s\"}]}",
                         fill, fill, fill, fill, fill, fill, fill, fill, fill, fill);
    CHECK(tb_ui_parse(huge, n, st, lv) == 's');
    CHECK(strlen(st->file) == sizeof st->file - 1 && strlen(st->error) == sizeof st->error - 1);
    CHECK(strlen(st->format) == sizeof st->format - 1);
    CHECK(strlen(st->mic_source) == sizeof st->mic_source - 1 && strlen(st->mic_label) == sizeof st->mic_label - 1);
    CHECK(strlen(st->sources[0].name) == sizeof st->sources[0].name - 1 && strlen(st->sources[0].label) == sizeof st->sources[0].label - 1);
    CHECK(strlen(st->apps[0].label) == sizeof st->apps[0].label - 1 && strlen(st->apps[0].id) == sizeof st->apps[0].id - 1);
    CHECK(strlen(st->apps[0].channel) == sizeof st->apps[0].channel - 1);
    /* 40 sources, 9 formats */
    n = (size_t)snprintf(huge, cap2, "{\"state\":\"idle\",\"formats\":[\"a\",\"b\",\"c\",\"d\",\"e\",\"f\",\"g\",\"h\",\"i\"],\"sources\":[");
    for (int i = 0; i < 40; i++) n += (size_t)snprintf(huge + n, cap2 - n, "%s{\"name\":\"s%d\"}", i ? "," : "", i);
    n += (size_t)snprintf(huge + n, cap2 - n, "]}");
    CHECK(tb_ui_parse(huge, n, st, lv) == 's' && st->nsources == TB_UI_SOURCES && st->nformats == 4);
    free(fill);
    free(huge);
}

static void test_fader(void)
{
    CHECK(tb_fader_to_db(0.75f) == 0.0f && tb_fader_to_db(1.0f) == 12.0f && near(tb_fader_to_db(0.1f), -40.0f, 0.001f));
    CHECK(tb_fader_to_db(0.0f) <= -60.0f && tb_fader_to_db(0.005f) <= -60.0f && tb_fader_to_db(-1.0f) <= -60.0f);
    CHECK(near(tb_fader_to_db(0.05f), -50.0f, 0.001f)); /* 0..0.1 runs off..-40 dB, as model.py has it */
    CHECK(tb_fader_to_db(7.0f) == 12.0f);
    for (int i = 0; i <= 90; i++) {
        float p = 0.1f + (float)i * 0.01f;
        CHECK(near(tb_db_to_fader(tb_fader_to_db(p)), p, 0.0005f));
    }
    CHECK(tb_db_to_fader(-60.0f) == 0.0f && tb_db_to_fader(-200.0f) == 0.0f && near(tb_db_to_fader(99.0f), 1.0f, 1e-6f));
    CHECK(tb_snap_db(0.3f) == 0.0f && tb_snap_db(-0.34f) == 0.0f && near(tb_snap_db(-3.14f), -3.1f, 1e-4f));
    CHECK(tb_snap_db(50.0f) == 12.0f && tb_snap_db(-99.0f) == -60.0f);
    CHECK(tb_meter_fill(-54.0f) == 0.0f && tb_meter_fill(0.0f) == 1.0f && near(tb_meter_fill(-27.0f), 0.5f, 1e-5f));
    CHECK(tb_meter_fill(-120.0f) == 0.0f && tb_meter_fill(6.0f) == 1.0f);
}

static void test_ballistics(void)
{
    tb_ballistic b;
    memset(&b, 0, sizeof b);
    tb_ballistic_feed(&b, -120.0f, 10.0);
    CHECK(b.level == -120.0f && !b.clip);
    tb_ballistic_feed(&b, -6.0f, 10.04);
    CHECK(b.level == -6.0f && b.peak == -6.0f);
    for (int i = 1; i <= 25; i++) tb_ballistic_feed(&b, -120.0f, 10.04 + 0.04 * i); /* 1.0 s of silence */
    CHECK(near(b.level, -26.0f, 0.2f)); /* 20 dB/s */
    CHECK(b.peak == -6.0f);             /* the mark holds */
    for (int i = 26; i <= 37; i++) tb_ballistic_feed(&b, -120.0f, 10.04 + 0.04 * i); /* up to 1.48 s */
    CHECK(b.peak == -6.0f);
    for (int i = 38; i <= 62; i++) tb_ballistic_feed(&b, -120.0f, 10.04 + 0.04 * i); /* to 2.48 s */
    CHECK(b.peak < -6.0f - 20.0f && b.peak >= b.level);
    for (int i = 63; i <= 400; i++) tb_ballistic_feed(&b, -120.0f, 10.04 + 0.04 * i);
    CHECK(b.level == -120.0f && b.peak == -120.0f);
    /* clip sticks */
    tb_ballistic_feed(&b, -0.05f, 40.0);
    CHECK(b.clip);
    tb_ballistic_feed(&b, -90.0f, 41.0);
    tb_ballistic_feed(&b, -90.0f, 45.0);
    CHECK(b.clip);
    tb_ballistic c;
    memset(&c, 0, sizeof c);
    tb_ballistic_feed(&c, -0.2f, 1.0);
    CHECK(!c.clip);
    tb_ballistic_feed(&c, -0.1f, 1.04);
    CHECK(c.clip);
    /* garbage in, no garbage out; time going backwards does not raise the level */
    tb_ballistic_feed(&c, NAN, 0.5);
    CHECK(isfinite(c.level) && isfinite(c.peak));
}

static void test_hist_hold(void)
{
    tb_hist h;
    memset(&h, 0, sizeof h);
    CHECK(tb_hist_at(&h, 0) == 0.0f);
    for (int i = 0; i < 512; i++) tb_hist_push(&h, (float)i);
    CHECK(h.n == 512 && tb_hist_at(&h, 0) == 0.0f && tb_hist_at(&h, 511) == 511.0f);
    tb_hist_push(&h, 512.0f);
    tb_hist_push(&h, 513.0f);
    CHECK(h.n == 512 && tb_hist_at(&h, 0) == 2.0f && tb_hist_at(&h, 511) == 513.0f);
    CHECK(tb_hist_at(&h, -1) == 0.0f && tb_hist_at(&h, 512) == 0.0f);
    for (int i = 0; i < 2000; i++) tb_hist_push(&h, (float)i);
    CHECK(tb_hist_at(&h, 511) == 1999.0f && tb_hist_at(&h, 0) == 1488.0f);

    tb_hold hold;
    memset(&hold, 0, sizeof hold);
    CHECK(!tb_hold_active(&hold, "master", 0.0) && !tb_hold_active(&hold, "", 0.0));
    tb_hold_touch(&hold, "master", 100.0);
    CHECK(tb_hold_active(&hold, "master", 100.59) && !tb_hold_active(&hold, "master", 100.61));
    CHECK(!tb_hold_active(&hold, "mic", 100.1));
    tb_hold_touch(&hold, "a-key-that-is-much-longer-than-thirty-two-bytes-for-sure", 5.0);
    CHECK(strlen(hold.key) == 31);
}

int main(void)
{
    tb_ui_state *st = calloc(1, sizeof *st);
    tb_ui_levels lv;
    memset(&lv, 0, sizeof lv);
    if (!st) return 1;
    test_state(st, &lv);
    test_levels_and_garbage(st, &lv);
    test_hostile(st, &lv);
    free(st);
    test_fader();
    test_ballistics();
    test_hist_hold();
    return check_result("test_uimodel");
}
