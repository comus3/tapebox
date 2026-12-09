#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "uicolor.h"
#include "uiview.h"
#include "uicolor.h"

static const tb_rgb GREY = {90, 85, 110};

/* the fixture: a recording in progress, 5 recordings, a transcript of 3 speakers, levels */
static tb_ui_state st;
static tb_ballistic bal[TB_STRIPS];
static tb_hist mixh, mixrec, spark[TB_STRIPS];
static tb_recs recs;
static tb_transcript tr;
static float peaks[1024];
static tb_view view;

static void fixture(void)
{
    memset(&st, 0, sizeof st);
    st.state = TB_IDLE;
    snprintf(st.format, sizeof st.format, "flac");
    snprintf(st.folder, sizeof st.folder, "/home/user/Music/Tapebox");
    snprintf(st.language, sizeof st.language, "fr");
    st.rate = 48000;
    st.limiter = true;
    st.stems = true;
    st.mic_present = true;
    snprintf(st.mic_label, sizeof st.mic_label, "Headset");
    snprintf(st.formats[0], 8, "flac");
    snprintf(st.formats[1], 8, "wav");
    st.nformats = 2;
    snprintf(st.sources[0].name, sizeof st.sources[0].name, "alsa_input.x");
    snprintf(st.sources[0].label, sizeof st.sources[0].label, "Headset");
    st.nsources = 1;
    st.napps = 2;
    snprintf(st.apps[0].label, sizeof st.apps[0].label, "Vesktop");
    snprintf(st.apps[0].channel, sizeof st.apps[0].channel, "call");
    snprintf(st.apps[1].label, sizeof st.apps[1].label, "Spotify");
    snprintf(st.apps[1].channel, sizeof st.apps[1].channel, "other");
    st.ch[1].volume = -3.0f;
    for (int i = 0; i < TB_STRIPS; i++) {
        memset(&bal[i], 0, sizeof bal[i]);
        tb_ballistic_feed(&bal[i], -20.0f + (float)i * 4.0f, 1.0);
        tb_ballistic_feed(&bal[i], -12.0f + (float)i * 3.0f, 1.05);
        memset(&spark[i], 0, sizeof spark[i]);
    }
    memset(&mixh, 0, sizeof mixh);
    memset(&mixrec, 0, sizeof mixrec);
    for (int i = 0; i < 600; i++) {
        tb_hist_push(&mixh, 0.5f + 0.5f * sinf((float)i / 9.0f));
        tb_hist_push(&mixrec, i % 80 < 60 ? 1.0f : 0.0f);
        for (int k = 0; k < TB_STRIPS; k++) tb_hist_push(&spark[k], 0.5f + 0.4f * sinf((float)(i + k * 7) / 5.0f));
    }
    for (int i = 0; i < 1024; i++) peaks[i] = fabsf(sinf((float)i / 17.0f));
    static const char *names[5] = {"call-anna", "standup", "voice memo", "interview take 2", "m\xc3\xa9moire \"x\""};
    CHECK(tb_recs_init(&recs));
    recs.n = 5;
    for (int i = 0; i < 5; i++) {
        tb_rec *r = &recs.items[i];
        memset(r, 0, sizeof *r);
        snprintf(r->name, sizeof r->name, "%s", names[i]);
        snprintf(r->ext, sizeof r->ext, "flac");
        snprintf(r->path, sizeof r->path, "/x/%s.flac", names[i]);
        r->seconds = i == 2 ? -1.0 : 760.0 + i * 100;
        r->size = 14000000LL * (i + 1);
        r->stems = i == 0;
        if (i == 1) snprintf(r->transcript, sizeof r->transcript, "/x/standup.transcript.json");
    }
    tb_transcript_init(&tr);
    snprintf(tr.recording, sizeof tr.recording, "standup.flac");
    snprintf(tr.language, sizeof tr.language, "fr");
    int me = tb_transcript_speaker(&tr, "mic", "Me", "mic");
    int an = tb_transcript_speaker(&tr, "call-1", "Anna", "call");
    int bo = tb_transcript_speaker(&tr, "call-2", "Bob", "call");
    tb_transcript_add(&tr, 12, 14, me, "So about the release, can we ship Friday? I really want to know before the weekend.");
    tb_transcript_add(&tr, 15, 20, an, "Yes, Friday works if QA signs off on Thursday.");
    tb_transcript_add(&tr, 21, 23, bo, "I'll run the full suite tonight.");
    memset(&view, 0, sizeof view);
    view.st = &st;
    view.bal = bal;
    view.mix = &mixh;
    view.mix_rec = &mixrec;
    view.spark = spark;
    view.name = "call-anna";
    view.recs = &recs;
    view.peaks = peaks;
    view.npeaks = 1024;
    view.tr = &tr;
    view.tr_sel = 1;
    view.scribe_pct = -1;
    view.connected = true;
    view.strip = 1;
    view.focus = TB_FOCUS_STRIP;
    view.now = 10.0;
    view.free_bytes = 212000000000LL;
    view.message = "recording to call-anna.flac";
    view.until = 100.0;
}

static void draw(tb_term *t, int w, int h, tb_layout *l, tb_hits *hits)
{
    CHECK(tb_term_resize(t, w, h));
    tb_term_clear(t);
    tb_layout_compute(l, w, h, 0);
    tb_view_draw(t, l, &view, hits);
}

/* the characters of a row, concatenated */
static void row_text(const tb_term *t, int y, char *out, size_t n)
{
    size_t o = 0;
    for (int x = 0; x < t->back.w; x++) {
        const char *c = t->back.cells[(size_t)y * (size_t)t->back.w + (size_t)x].ch;
        size_t len = strlen(c);
        if (o + len + 1 >= n) break;
        memcpy(out + o, c, len);
        o += len;
    }
    out[o] = 0;
}

static bool screen_has(const tb_term *t, const char *needle)
{
    char row[2048];
    for (int y = 0; y < t->back.h; y++) {
        row_text(t, y, row, sizeof row);
        if (strstr(row, needle)) return true;
    }
    return false;
}

static bool inside(tb_rect r, int w, int h)
{
    return r.x >= 0 && r.y >= 0 && r.w > 0 && r.h > 0 && r.x + r.w <= w && r.y + r.h <= h;
}

static bool tbv_in_test(tb_rect outer, tb_rect r)
{
    return r.x >= outer.x && r.y >= outer.y && r.x + r.w <= outer.x + outer.w && r.y + r.h <= outer.y + outer.h;
}

static bool overlap(tb_rect a, tb_rect b)
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

static void test_layout(void)
{
    tb_layout l;
    /* Task 8b changed the classes (uilayout.h): 160x48 was WIDE and is LARGE now; 80x30 was NARROW with tabs and is
     * the tall-narrow one column (tabs only on short ones); too small is TINY */
    tb_layout_compute(&l, 160, 48, 0);
    CHECK(l.size == TB_LARGE);
    for (int sz = 0; sz < 4; sz++) {
        static const int dims[4][2] = {{160, 48}, {120, 40}, {80, 30}, {100, 18}};
        int w = dims[sz][0], h = dims[sz][1];
        for (int tab = 0; tab < 4; tab++) {
            tb_layout_compute(&l, w, h, tab);
            for (int a = 0; a < TB_P_COUNT; a++) {
                if (!l.shown[a]) continue;
                CHECK(inside(l.p[a], w, h));
                for (int b = a + 1; b < TB_P_COUNT; b++)
                    if (l.shown[b]) CHECK(!overlap(l.p[a], l.p[b]));
            }
        }
    }
    tb_layout_compute(&l, 160, 48, 0);
    CHECK(l.shown[TB_P_DECK] && l.shown[TB_P_MIX] && l.shown[TB_P_MIXER] && l.shown[TB_P_RECS] && l.shown[TB_P_TRANSCRIPT]);
    tb_layout_compute(&l, 120, 40, 0);
    CHECK(l.size == TB_MEDIUM && l.shown[TB_P_TRANSCRIPT] && l.p[TB_P_TRANSCRIPT].x == l.p[TB_P_RECS].x);
    tb_layout_compute(&l, 80, 20, 2);
    CHECK(l.size == TB_NARROW && l.tab == 2 && l.tabs);
    CHECK(l.shown[TB_P_RECS] && !l.shown[TB_P_DECK] && !l.shown[TB_P_MIXER] && !l.shown[TB_P_TRANSCRIPT] && l.shown[TB_P_HEADER] && l.shown[TB_P_FOOTER]);
    tb_layout_compute(&l, 80, 20, 1);
    CHECK(l.shown[TB_P_MIXER] && !l.shown[TB_P_RECS]);
    tb_layout_compute(&l, 80, 30, 2);
    CHECK(l.size == TB_NARROW && !l.tabs && l.shown[TB_P_RECS] && l.shown[TB_P_DECK] && l.shown[TB_P_MIXER]);
    tb_layout_compute(&l, 50, 15, 0);
    CHECK(l.size == TB_TINY && !l.shown[TB_P_DECK]);
    tb_layout_compute(&l, 100, 17, 0);
    CHECK(l.size == TB_TINY);
    tb_layout_compute(&l, 0, 0, 9); /* nothing must crash */
    CHECK(l.size == TB_TINY && !l.shown[TB_P_HEADER]);
}

static void test_every_size(void)
{
    tb_term t;
    tb_hits hits;
    tb_layout l;
    CHECK(tb_term_init(&t, 4, 4));
    for (int pass = 0; pass < 3; pass++) {
        st.state = pass == 0 ? TB_IDLE : pass == 1 ? TB_RECORDING : TB_PAUSED;
        st.ch[2].mute = pass == 2;
        view.popup = pass == 1 ? TB_POP_APPS : pass == 2 ? TB_POP_HELP : TB_POP_NONE;
        view.edit = pass == 1 ? TB_E_NAME : TB_E_NONE;
        view.edit_text = "call";
        view.edit_cursor = 2;
        view.scribe_pct = pass == 2 ? 40 : -1;
        view.live_row = pass != 0;
        view.live_sel = pass == 1;
        view.live_secs = 42.0;
        view.playing = pass != 0;
        view.pos = 33;
        view.len = 760;
        for (int h = 1; h <= 100; h += 5)
            for (int w = 1; w <= 300; w += 7) {
                draw(&t, w, h, &l, &hits);
                tb_term_frame(&t);
                CHECK(hits.n <= 256);
            }
    }
    /* the exact thresholds, and an empty world */
    view.live_row = view.live_sel = false;
    view.popup = TB_POP_NONE;
    view.edit = TB_E_NONE;
    view.recs = NULL;
    view.tr = NULL;
    view.peaks = NULL;
    view.npeaks = 0;
    view.mix = NULL;
    view.spark = NULL;
    view.bal = NULL;
    static const int dims[][2] = {{60, 18}, {59, 18}, {60, 17}, {89, 30}, {90, 30}, {149, 40}, {150, 40}, {300, 100}};
    for (size_t i = 0; i < sizeof dims / sizeof dims[0]; i++) {
        draw(&t, dims[i][0], dims[i][1], &l, &hits);
        tb_term_frame(&t);
    }
    view.recs = &recs;
    view.tr = &tr;
    view.peaks = peaks;
    view.npeaks = 1024;
    view.mix = &mixh;
    view.spark = spark;
    view.bal = bal;
    st.state = TB_IDLE;
    st.ch[2].mute = false;
    tb_term_free(&t);
}

static void test_content(void)
{
    tb_term t;
    tb_hits hits;
    tb_layout l;
    CHECK(tb_term_init(&t, 160, 48));
    view.popup = TB_POP_NONE;
    view.edit = TB_E_NONE;
    view.playing = false;
    st.state = TB_IDLE;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "TAPEBOX"));
    CHECK(screen_has(&t, "MIC") && screen_has(&t, "CALL") && screen_has(&t, "OTHER") && screen_has(&t, "RECORDING"));
    CHECK(screen_has(&t, "call-anna"));
    CHECK(screen_has(&t, "idle"));
    CHECK(screen_has(&t, "Microphone: Headset")); /* the choice reads as a line to click, with a ▾ */
    CHECK(screen_has(&t, "Vesktop") && screen_has(&t, "Spotify"));
    CHECK(screen_has(&t, "212.0 GB free") && screen_has(&t, "48 kHz"));
    CHECK(screen_has(&t, "TRANSCRIPT") && screen_has(&t, "Anna") && screen_has(&t, "Friday works"));
    CHECK(screen_has(&t, "\xe2\x97\xaf") || screen_has(&t, "\xe2\x97\x8e") || screen_has(&t, "\xe2\x97\x89")); /* a reel's ring */
    CHECK(screen_has(&t, "recording to call-anna.flac"));

    /* a microphone that is in use is not asleep */
    st.apps[0].on_mic = true;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "Headset"));
    st.apps[0].on_mic = false;

    /* recording: REC and the clock in the header */
    st.state = TB_RECORDING;
    st.seconds = 42.0;
    snprintf(st.file, sizeof st.file, "/home/user/Music/Tapebox/call-anna.flac");
    draw(&t, 160, 48, &l, &hits);
    char row[1024];
    row_text(&t, 0, row, sizeof row);
    CHECK(strstr(row, "REC") && strstr(row, "0:42"));
    CHECK(!screen_has(&t, "opens when you record"));
    st.state = TB_IDLE;
    st.seconds = 0;
    st.file[0] = 0;

    /* the too-small card still shows the recording */
    st.state = TB_RECORDING;
    st.seconds = 42.0;
    draw(&t, 50, 15, &l, &hits);
    CHECK(screen_has(&t, "bigger") && screen_has(&t, "REC") && screen_has(&t, "0:42"));
    st.state = TB_IDLE;
    st.seconds = 0;

    /* a muted channel's meter is grey; unmuted it is not */
    draw(&t, 160, 48, &l, &hits);
    int grey_blocks = 0;
    for (int i = 0; i < t.back.w * t.back.h; i++) {
        const tb_cell *c = &t.back.cells[i];
        if (strncmp(c->ch, "\xe2\x96", 2) == 0 && c->fg.r == GREY.r && c->fg.g == GREY.g && c->fg.b == GREY.b) grey_blocks++;
    }
    CHECK(grey_blocks == 0);
    st.ch[2].mute = true;
    draw(&t, 160, 48, &l, &hits);
    for (int i = 0; i < t.back.w * t.back.h; i++) {
        const tb_cell *c = &t.back.cells[i];
        if (strncmp(c->ch, "\xe2\x96", 2) == 0 && c->fg.r == GREY.r && c->fg.g == GREY.g && c->fg.b == GREY.b) grey_blocks++;
    }
    CHECK(grey_blocks > 0);
    CHECK(screen_has(&t, "muted"));
    st.ch[2].mute = false;

    /* the hit regions */
    draw(&t, 160, 48, &l, &hits);
    int faders = 0, rows = 0, mutes = 0;
    tb_hit rowhit = {{0, 0, 0, 0}, TB_H_NONE, -1};
    for (int i = 0; i < hits.n; i++) {
        if (hits.h[i].kind == TB_H_FADER) faders++;
        if (hits.h[i].kind == TB_H_MUTE) mutes++;
        if (hits.h[i].kind == TB_H_REC_ROW) {
            rows++;
            if (hits.h[i].index == 2) rowhit = hits.h[i];
        }
    }
    CHECK(faders == TB_STRIPS && mutes == 3 && rows == 5);
    tb_hit found;
    CHECK(tb_hits_find(&hits, rowhit.r.x + 3, rowhit.r.y, &found) && found.kind == TB_H_REC_ROW && found.index == 2);
    CHECK(!tb_hits_find(&hits, 0, 0, &found));
    /* a popup lies on top of everything, and the screen under it takes no clicks */
    view.popup = TB_POP_FORMATS;
    draw(&t, 160, 48, &l, &hits);
    CHECK(tb_hits_find(&hits, rowhit.r.x + 3, rowhit.r.y, &found) && found.kind == TB_H_NONE);
    int items = 0;
    for (int i = 0; i < hits.n; i++) items += hits.h[i].kind == TB_H_POPUP_ITEM;
    CHECK(items == 2);
    view.popup = TB_POP_NONE;

    /* the transcript offers its speakers and lines */
    int sp = 0, ln = 0;
    for (int i = 0; i < hits.n; i++) {
        sp += hits.h[i].kind == TB_H_SPEAKER;
        ln += hits.h[i].kind == TB_H_TLINE;
    }
    draw(&t, 160, 48, &l, &hits);
    for (int i = 0; i < hits.n; i++) {
        sp += hits.h[i].kind == TB_H_SPEAKER;
        ln += hits.h[i].kind == TB_H_TLINE;
    }
    CHECK(sp >= 3 && ln >= 3);

    /* a short narrow layout carries the tabs (80x30 has room for one column of everything since Task 8b) */
    draw(&t, 80, 20, &l, &hits);
    int tabs = 0;
    for (int i = 0; i < hits.n; i++) tabs += hits.h[i].kind == TB_H_TAB;
    CHECK(tabs == 4 && screen_has(&t, "Recordings"));

    /* selection kept on screen: 1000 recordings, the last one selected */
    tb_recs big;
    CHECK(tb_recs_init(&big));
    big.n = 1000;
    for (int i = 0; i < 1000; i++) {
        memset(&big.items[i], 0, sizeof big.items[i]);
        snprintf(big.items[i].name, sizeof big.items[i].name, "take %d", i);
        big.items[i].seconds = 1;
    }
    view.recs = &big;
    view.sel = 999;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "take 999") && view.scroll > 900);
    view.recs = &recs;
    view.sel = 0;
    view.scroll = 0;
    tb_recs_free(&big);
    tb_term_free(&t);
}

/* strips stay in their own columns: change what strip 1 shows, and only its columns may change */
static void test_strips(void)
{
    static const int dims[][2] = {{90, 30}, {100, 30}, {110, 30}, {149, 40}, {160, 48}, {80, 30}};
    tb_term a, b;
    tb_hits ha, hb;
    tb_layout l;
    CHECK(tb_term_init(&a, 4, 4) && tb_term_init(&b, 4, 4));
    for (size_t k = 0; k < sizeof dims / sizeof dims[0]; k++) {
        int w = dims[k][0], h = dims[k][1];
        for (int variant = 0; variant < 2; variant++) {
            st.ch[1].mute = false;
            bal[0].clip = bal[1].clip = true; /* the clip marks are on */
            st.state = TB_RECORDING;
            st.seconds = 5;
            view.tr_sel = -1;
            CHECK(tb_term_resize(&a, w, h) && tb_term_resize(&b, w, h));
            tb_term_clear(&a);
            tb_layout_compute(&l, w, h, variant ? 1 : 0);
            if (!l.shown[TB_P_MIXER] || l.mixer_rows) continue; /* the rows mixer: test_strip_rows */
            tb_view_draw(&a, &l, &view, &ha);
            /* strip 1 changes everything it shows */
            float old_vol = st.ch[1].volume;
            tb_ballistic old_bal = bal[1];
            tb_ui_app old_app = st.apps[0];
            st.ch[1].volume = 9.5f;
            st.ch[1].mute = true;
            memset(&bal[1], 0, sizeof bal[1]);
            tb_ballistic_feed(&bal[1], -50.0f, 2.0);
            snprintf(st.apps[0].label, sizeof st.apps[0].label, "A very long application name indeed");
            tb_term_clear(&b);
            tb_view_draw(&b, &l, &view, &hb);
            st.ch[1].volume = old_vol;
            st.ch[1].mute = false;
            bal[1] = old_bal;
            st.apps[0] = old_app;
            tb_rect in = {l.p[TB_P_MIXER].x + 1, l.p[TB_P_MIXER].y + 1, l.p[TB_P_MIXER].w - 2, l.p[TB_P_MIXER].h - 2};
            int sw = (in.w - 2) / TB_STRIPS;
            int c0 = in.x + 1 + sw, c1 = c0 + sw; /* strip 1: [c0, c1) */
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) {
                    const tb_cell *ca = &a.back.cells[(size_t)y * (size_t)w + (size_t)x], *cb = &b.back.cells[(size_t)y * (size_t)w + (size_t)x];
                    bool same = strcmp(ca->ch, cb->ch) == 0 && memcmp(&ca->fg, &cb->fg, sizeof ca->fg) == 0;
                    bool in_strip = x >= c0 && x < c1 && y >= in.y && y < in.y + in.h;
                    if (!in_strip) CHECK(same);
                }
            /* every control of the mixer lies inside its strip and over drawn cells */
            for (int i = 0; i < ha.n; i++) {
                const tb_hit *hh = &ha.h[i];
                if (hh->kind != TB_H_MUTE && hh->kind != TB_H_FADER && !(hh->kind == TB_H_BUTTON && (hh->index == 5 || hh->index >= 10))) continue;
                int strip = hh->kind == TB_H_BUTTON ? (hh->index == 5 ? TB_STRIP_OUT : hh->index - 10) : hh->index;
                int s0 = in.x + 1 + strip * sw;
                CHECK(hh->r.x >= s0 && hh->r.x + hh->r.w <= s0 + sw - 1);
                for (int x = hh->r.x; x < hh->r.x + hh->r.w; x++) CHECK(strcmp(a.back.cells[(size_t)hh->r.y * (size_t)w + (size_t)x].ch, " ") != 0);
            }
        }
    }
    bal[0].clip = bal[1].clip = false;
    st.state = TB_IDLE;
    st.seconds = 0;
    view.tr_sel = 1;
    tb_term_free(&a);
    tb_term_free(&b);
}

static void test_hits_and_follow(void)
{
    tb_term t;
    tb_hits hits;
    tb_layout l;
    CHECK(tb_term_init(&t, 4, 4));
    /* all regions are inside the screen and inside the panel that made them (checked at the sizes above) */
    draw(&t, 160, 48, &l, &hits);
    for (int i = 0; i < hits.n; i++) CHECK(inside(hits.h[i].r, 160, 48));
    draw(&t, 90, 18, &l, &hits);
    for (int i = 0; i < hits.n; i++) CHECK(inside(hits.h[i].r, 90, 18));
    /* a popup's regions survive a screen full of panel regions */
    view.popup = TB_POP_APPS;
    draw(&t, 300, 100, &l, &hits);
    bool blocker = false;
    int items = 0;
    for (int i = 0; i < hits.n; i++) {
        blocker = blocker || hits.h[i].kind == TB_H_NONE;
        items += hits.h[i].kind == TB_H_POPUP_ITEM;
    }
    CHECK(blocker && items == st.napps + 1 && hits.n <= 256);
    view.popup = TB_POP_NONE;
    /* the transcript follows its selection, wrapped lines included */
    tb_transcript big;
    tb_transcript_init(&big);
    int sp = tb_transcript_speaker(&big, "mic", "Me", "mic");
    for (int i = 0; i < 200; i++) {
        char text[200];
        snprintf(text, sizeof text, " line %d with some words that will need to wrap over several rows in the narrow panel here", i);
        tb_transcript_add(&big, i, i + 1, sp, text);
    }
    view.tr = &big;
    view.tr_scroll = 0;
    view.tr_sel = 150;
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "line 150 "));
    CHECK(view.tr_scroll > 100 && view.tr_scroll <= 150);
    view.tr_sel = 3;
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "line 3 ") && view.tr_scroll <= 3);
    view.tr = &tr;
    view.tr_scroll = 0;
    view.tr_sel = 1;
    tb_transcript_free(&big);
    tb_term_free(&t);
}

static void test_cassette(void)
{
    CHECK(tb_cassette_advance(1.5f, 1.0f, TB_IDLE, 0.1, 5.0) == 1.5f);
    float a = tb_cassette_advance(0.0f, 1.0f, TB_RECORDING, 0.1, 5.0);
    float b = tb_cassette_advance(0.0f, 0.1f, TB_RECORDING, 0.1, 5.0);
    CHECK(a > b && b > 0.0f);
    float p = tb_cassette_advance(0.0f, 1.0f, TB_PAUSED, 0.1, 5.0);
    CHECK(p < 0.5f || p > 1023.5f); /* a small rock, maybe wrapped below 0 */
    CHECK(tb_cassette_advance(2.0f, 0.3f, TB_PAUSED, 0.1, 7.25) == tb_cassette_advance(2.0f, 0.3f, TB_PAUSED, 0.1, 7.25)); /* pure */
    CHECK(tb_cassette_advance(2.0f, 0.3f, TB_PAUSED, 0.1, 0.0) != tb_cassette_advance(2.0f, 0.3f, TB_PAUSED, 0.1, 0.3)); /* it rocks with the clock */
    CHECK(tb_cassette_advance(0.0f, 1.0f, TB_RECORDING, -1.0, 5.0) == 0.0f);
    float w = 0.0f;
    for (int i = 0; i < 100000; i++) w = tb_cassette_advance(w, 1.0f, TB_RECORDING, 0.1, 5.0);
    CHECK(w >= 0.0f && w < 1100.0f); /* the angle wraps instead of growing */

    tb_term t;
    CHECK(tb_term_init(&t, 60, 20));
    tb_term_clear(&t);
    tb_cassette_draw(&t, (tb_rect){0, 0, 40, 9}, 0.0f, 0.5f, true, "call-anna", "3:12");
    CHECK(screen_has(&t, "call-anna") && screen_has(&t, "3:12") && screen_has(&t, "REC") && screen_has(&t, "\xe2\x96\xbc"));
    CHECK(screen_has(&t, "\xe2\x97\x9c")); /* a spoke */
    tb_term_clear(&t);
    tb_cassette_draw(&t, (tb_rect){0, 0, 40, 3}, 1.0f, 0.1f, false, "x", "0:01"); /* the flat one */
    CHECK(screen_has(&t, "0:01"));
    tb_cassette_draw(&t, (tb_rect){-5, -5, 3, 2}, 1.0f, 2.0f, true, NULL, NULL); /* nothing may fault */
    tb_term_free(&t);
}


/* ---- fix round: what the user saw ---- */

static const tb_cell *cell_at(const tb_term *t, int x, int y)
{
    return &t->back.cells[(size_t)y * (size_t)t->back.w + (size_t)x];
}

static bool find_hit(const tb_hits *h, enum tb_hit_kind kind, int index, tb_hit *out)
{
    for (int i = 0; i < h->n; i++)
        if (h->h[i].kind == kind && h->h[i].index == index) {
            *out = h->h[i];
            return true;
        }
    return false;
}

/* the screen position of the first place `needle` starts (rows searched top to bottom) */
static bool where(const tb_term *t, const char *needle, int *x, int *y)
{
    char row[2048];
    for (int yy = 0; yy < t->back.h; yy++) {
        row_text(t, yy, row, sizeof row);
        char *at = strstr(row, needle);
        if (!at) continue;
        int cells = 0;
        for (const char *c = row; c < at; c++) cells += ((unsigned char)*c & 0xC0) != 0x80;
        *x = cells;
        *y = yy;
        return true;
    }
    return false;
}

static void test_fix_round(void)
{
    tb_term t;
    tb_hits hits;
    tb_layout l;
    tb_hit h;
    CHECK(tb_term_init(&t, 160, 48));
    view.popup = TB_POP_NONE;
    view.edit = TB_E_NONE;
    view.focus = TB_FOCUS_DECK;
    st.state = TB_IDLE;

    /* U1: one record button, a pause button that only works while recording, a line that says what happens */
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "[\xe2\x97\x8f Record]") && screen_has(&t, "[\xe2\x8f\xb8 Pause]") && !screen_has(&t, "[\xe2\x96\xa0 Stop]"));
    CHECK(screen_has(&t, "ready \xe2\x80\x94 r to record"));
    CHECK(find_hit(&hits, TB_H_BUTTON, 0, &h) && h.r.w == tb_utf8_cells("[\xe2\x97\x8f Record]") && strcmp(cell_at(&t, h.r.x, h.r.y)->ch, "[") == 0);
    CHECK(!find_hit(&hits, TB_H_BUTTON, 1, &h)); /* nothing to pause: no click target, greyed */
    int px, py;
    CHECK(where(&t, "[\xe2\x8f\xb8 Pause]", &px, &py) && memcmp(&cell_at(&t, px, py)->fg, &(tb_rgb){70, 60, 100}, sizeof(tb_rgb)) == 0);

    st.state = TB_RECORDING;
    st.seconds = 83.0;
    snprintf(st.file, sizeof st.file, "/home/user/Music/Tapebox/call-anna.flac");
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "[\xe2\x96\xa0 Stop]") && !screen_has(&t, "[\xe2\x97\x8f Record]"));
    CHECK(screen_has(&t, "recording 1:23 into call-anna.flac"));
    CHECK(where(&t, "[\xe2\x96\xa0 Stop]", &px, &py) && cell_at(&t, px + 1, py)->fg.r == 255 && cell_at(&t, px + 1, py)->fg.g == 74); /* red */
    CHECK(find_hit(&hits, TB_H_BUTTON, 0, &h) && find_hit(&hits, TB_H_BUTTON, 1, &h)); /* both click */
    st.state = TB_PAUSED;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "[\xe2\x96\xb6 Resume]") && screen_has(&t, "paused at 1:23") && screen_has(&t, "[\xe2\x96\xa0 Stop]"));

    /* U3: a deaf microphone while recording is said in the deck */
    st.state = TB_RECORDING;
    view.mic_silent = false;
    draw(&t, 160, 48, &l, &hits);
    CHECK(!screen_has(&t, "The microphone hears nothing"));
    view.mic_silent = true;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "The microphone hears nothing:") && screen_has(&t, "press M to pick another")); /* two lines in the narrow deck */
    draw(&t, 80, 30, &l, &hits); /* the narrow layout: the deck is as wide as the screen */
    CHECK(screen_has(&t, "The microphone hears nothing: press M to pick another")); /* one line where it fits */
    view.mic_silent = false;
    st.state = TB_IDLE;

    /* U2: the microphone is a line on the MIC strip that can be clicked */
    draw(&t, 160, 48, &l, &hits);
    CHECK(find_hit(&hits, TB_H_BUTTON, 7, &h));
    CHECK(where(&t, "Microphone: Headset \xe2\x96\xbe", &px, &py) && h.r.y == py && h.r.x == px);
    int mx, my;
    CHECK(where(&t, "MIC", &mx, &my) && px == mx); /* in the MIC strip's column */

    /* U3: an empty transcript says so; a full one has its summary; the progress shows its percent */
    tb_transcript none;
    tb_transcript_init(&none);
    snprintf(none.recording, sizeof none.recording, "voice memo.flac");
    snprintf(none.language_name, sizeof none.language_name, "French");
    view.tr = &none;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "Nobody speaks in this recording.") && !screen_has(&t, "no transcript yet"));
    view.tr = NULL;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "no transcript yet") && !screen_has(&t, "Nobody speaks"));
    view.tr = &tr;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "3 speakers") && screen_has(&t, "3 lines"));
    view.scribe_pct = 42;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "writing down  42%"));
    view.scribe_pct = -1;
    tb_transcript_free(&none);

    /* V3: the title says what auto-transcribe does, or nothing */
    view.auto_tr = false;
    draw(&t, 160, 48, &l, &hits);
    CHECK(!screen_has(&t, "auto"));
    view.auto_tr = true;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "auto-transcribe on \xc2\xb7 fr") && !screen_has(&t, "auto \xc2\xb7  "));
    snprintf(st.language, sizeof st.language, "auto");
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "auto-transcribe on") && !screen_has(&t, "on \xc2\xb7"));
    snprintf(st.language, sizeof st.language, "fr");
    view.auto_tr = false;

    /* V2: a folder under $HOME is ~/... */
    view.home = "/home/user";
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "~/Music/Tapebox") && !screen_has(&t, "/home/user"));
    view.home = NULL;

    /* V1: the right column leaves a blank column before the frame, at every layout */
    static const int sizes[][2] = {{160, 48}, {200, 60}, {120, 40}, {100, 30}};
    for (size_t k = 0; k < sizeof sizes / sizeof sizes[0]; k++) {
        int w = sizes[k][0], hh = sizes[k][1];
        draw(&t, w, hh, &l, &hits);
        for (int y = 1; y < hh - 3; y++) CHECK(strcmp(cell_at(&t, w - 2, y)->ch, " ") == 0 && strcmp(cell_at(&t, w - 1, y)->ch, "\xe2\x94\x82") == 0);
    }

    /* V4: a wide strip has two meter bars (left and right) of three columns with a gap between */
    static tb_ballistic two[TB_STRIPS][2];
    for (int i = 0; i < TB_STRIPS; i++)
        for (int side = 0; side < 2; side++) {
            memset(&two[i][side], 0, sizeof two[i][side]);
            tb_ballistic_feed(&two[i][side], -10.0f, 1.0);
        }
    view.bal2 = (const tb_ballistic (*)[2])two;
    st.apps[0].on_mic = true; /* the microphone is awake: its bars move */
    draw(&t, 160, 48, &l, &hits);
    CHECK(where(&t, "MIC", &mx, &my));
    bool col[8] = {false};
    for (int y = my + 1; y < my + 10; y++)
        for (int c = 0; c < 8; c++) col[c] = col[c] || (strcmp(cell_at(&t, mx + c, y)->ch, " ") != 0 && c != 7);
    CHECK(col[0] && col[1] && col[2] && !col[3] && col[4] && col[5] && col[6]);
    view.bal2 = NULL;
    st.apps[0].on_mic = false;
    tb_term_free(&t);
}

/* ---- Task 8b: every shape of window ---- */

static bool hit_in_panel(const tb_layout *l, tb_rect r)
{
    for (int p = 0; p < TB_P_COUNT; p++) {
        if (!l->shown[p]) continue;
        tb_rect q = l->p[p];
        if (r.x >= q.x && r.y >= q.y && r.x + r.w <= q.x + q.w && r.y + r.h <= q.y + q.h) return true;
    }
    return false;
}

/* "MIC" in capitals is only ever the label of a meter (a strip, the header's, the card's): never "Microphone" */
static bool mic_meter_shown(const tb_term *t)
{
    return screen_has(t, "MIC");
}

static void test_adaptive(void)
{
    tb_term t;
    tb_hits hits;
    tb_layout l;
    CHECK(tb_term_init(&t, 4, 4));
    view.popup = TB_POP_NONE;
    view.edit = TB_E_NONE;
    st.state = TB_RECORDING;
    st.seconds = 42.0;
    snprintf(st.file, sizeof st.file, "/home/user/Music/Tapebox/call-anna.flac");
    int bad_ess = 0, bad_hit = 0, draws = 0;
    /* a step of 7 and 5, and every class threshold on both sides */
    static const int BW[] = {19, 20, 21, 58, 59, 60, 61, 88, 89, 90, 91, 148, 149, 150, 151, 199, 200, 201, 218, 219, 220, 221};
    static const int BH[] = {4, 5, 6, 16, 17, 18, 19, 20, 21, 22, 23, 24, 28, 29, 30, 31, 43, 44, 45, 46, 58, 59, 60, 61};
    int ws[100], hs[80], nw = 0, nh = 0;
    for (int w = 1; w <= 400; w += 7) ws[nw++] = w;
    for (size_t i = 0; i < sizeof BW / sizeof BW[0]; i++) ws[nw++] = BW[i];
    for (int h = 1; h <= 150; h += 5) hs[nh++] = h;
    for (size_t i = 0; i < sizeof BH / sizeof BH[0]; i++) hs[nh++] = BH[i];
    for (int hi = 0; hi < nh; hi++)
        for (int wi = 0; wi < nw; wi++)
            for (int tab = 0; tab < 4; tab++) {
                int w = ws[wi], h = hs[hi];
                CHECK(tb_term_resize(&t, w, h));
                tb_layout_compute(&l, w, h, tab);
                if (tab > 0 && !l.tabs) continue; /* the tab only matters where there are tabs */
                tb_term_clear(&t);
                view.now = 10.0 + w * 0.01 + h * 0.1;
                tb_view_draw(&t, &l, &view, &hits);
                tb_term_frame(&t);
                draws++;
                /* every click region lies in the screen and inside a panel that was drawn */
                for (int i = 0; i < hits.n; i++)
                    if (!inside(hits.h[i].r, w, h) || !hit_in_panel(&l, hits.h[i].r)) bad_hit++;
                /* the essentials: the state with the clock (not a panel title), the microphone's meter */
                if (w >= 20 && h >= 5 && !(screen_has(&t, "\xe2\x97\x8f REC 0:42") && mic_meter_shown(&t))) {
                    if (bad_ess++ == 0) fprintf(stderr, "  essentials missing at %dx%d tab %d\n", w, h, tab);
                }
            }
    CHECK(bad_ess == 0 && bad_hit == 0 && draws > 2500);
    st.state = TB_IDLE;
    st.seconds = 0;
    st.file[0] = 0;
    view.now = 10.0;
    tb_term_free(&t);
}

/* the mixer as rows on short and narrow screens: every control is there, inside the mixer, over drawn cells */
static void test_strip_rows(void)
{
    static const int dims[][2] = {{80, 30}, {60, 40}, {120, 26}, {90, 22}, {300, 29}};
    tb_term t;
    tb_hits hits;
    tb_layout l;
    CHECK(tb_term_init(&t, 4, 4));
    bal[2].clip = true;
    for (size_t k = 0; k < sizeof dims / sizeof dims[0]; k++) {
        int w = dims[k][0], h = dims[k][1];
        draw(&t, w, h, &l, &hits);
        CHECK(l.mixer_rows && l.shown[TB_P_MIXER]);
        CHECK(screen_has(&t, "MIC") && screen_has(&t, "CALL") && screen_has(&t, "OTHER") && screen_has(&t, "OUT"));
        int faders = 0, mutes = 0, limiter = 0, mic = 0, clip = 0;
        tb_rect m = l.p[TB_P_MIXER];
        for (int i = 0; i < hits.n; i++) {
            const tb_hit *hh = &hits.h[i];
            bool ctl = hh->kind == TB_H_FADER || hh->kind == TB_H_MUTE || hh->kind == TB_H_BUTTON;
            if (!ctl || !tbv_in_test(m, hh->r)) continue;
            faders += hh->kind == TB_H_FADER;
            mutes += hh->kind == TB_H_MUTE;
            limiter += hh->kind == TB_H_BUTTON && hh->index == 5;
            mic += hh->kind == TB_H_BUTTON && hh->index == 7;
            clip += hh->kind == TB_H_BUTTON && hh->index == 12;
            for (int x = hh->r.x; x < hh->r.x + hh->r.w && hh->kind != TB_H_BUTTON; x++)
                CHECK(strcmp(t.back.cells[(size_t)hh->r.y * (size_t)w + (size_t)x].ch, " ") != 0);
        }
        CHECK(faders == TB_STRIPS && mutes == 3 && limiter == 1 && clip == 1);
        if (l.p[TB_P_MIXER].h - 2 > TB_STRIPS) CHECK(mic == 1);
        if (faders != TB_STRIPS || mutes != 3) fprintf(stderr, "  rows mixer at %dx%d: %d faders %d mutes\n", w, h, faders, mutes);
    }
    bal[2].clip = false;
    tb_term_free(&t);
}

static void test_logo_res_and_big(void)
{
    tb_term t, u;
    tb_hits hits;
    tb_layout l;
    CHECK(tb_term_init(&t, 4, 4) && tb_term_init(&u, 4, 4));
    /* large: the 3D logo with the block wordmark; the header keeps a still name */
    draw(&t, 160, 48, &l, &hits);
    CHECK(l.shown[TB_P_LOGO] && screen_has(&t, "\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88"));
    /* medium without room for the logo: the spinner in the header */
    draw(&t, 120, 40, &l, &hits);
    CHECK(!l.shown[TB_P_LOGO] && screen_has(&t, "TAPEBOX"));
    char row[1024];
    row_text(&t, 0, row, sizeof row);
    CHECK(strstr(row, "\xe2\x97\x90") || strstr(row, "\xe2\x97\x93") || strstr(row, "\xe2\x97\x91") || strstr(row, "\xe2\x97\x92"));
    /* tiny: the glyph */
    draw(&t, 50, 15, &l, &hits);
    CHECK(screen_has(&t, "\xe2\x97\x89\xe2\x96\xb8\xe2\x97\x89") && screen_has(&t, "MIC"));
    /* the view is pure: the same clock, the same screen */
    draw(&t, 160, 48, &l, &hits);
    CHECK(tb_term_resize(&u, 160, 48));
    tb_term_clear(&u);
    tb_view_draw(&u, &l, &view, &hits);
    bool same = true;
    for (int i = 0; i < 160 * 48; i++) same = same && strcmp(t.back.cells[i].ch, u.back.cells[i].ch) == 0 && memcmp(&t.back.cells[i].fg, &u.back.cells[i].fg, sizeof(tb_rgb)) == 0;
    CHECK(same);

    /* the resource panel */
    static tb_res res;
    tb_res_init(&res);
    tb_res_proc_feed(&res.proc[TB_RES_ENGINE], 4242, true, 100, 14200000, 1.0, 100);
    tb_res_proc_feed(&res.proc[TB_RES_ENGINE], 4242, true, 102, 14200000, 2.0, 100);
    tb_res_proc_feed(&res.proc[TB_RES_UI], 77, true, 10, 9000000, 1.0, 100);
    view.res = NULL;
    draw(&t, 160, 48, &l, &hits);
    CHECK(l.shown[TB_P_RES] && screen_has(&t, "RESOURCES") && !screen_has(&t, "engine"));
    view.res = &res;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "engine") && screen_has(&t, "2.0%") && screen_has(&t, "14.2 MB") && screen_has(&t, "window"));
    CHECK(screen_has(&t, "scribe") && screen_has(&t, "212.0 GB free") && screen_has(&t, "of flac"));
    st.state = TB_RECORDING;
    for (int i = 0; i <= 4; i++) tb_res_disk_feed(&res, true, false, 125000LL * i, 1.0 + i);
    tb_res_proc_feed(&res.proc[TB_RES_SCRIBE], 99, true, 0, 512000000, 1.0, 100);
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "writing 125 KB/s") && screen_has(&t, "left") && screen_has(&t, "512.0 MB"));
    st.state = TB_IDLE;

    /* huge: three columns, the mix with its time axis and lanes, the detailed cassette, tall meters */
    draw(&t, 230, 65, &l, &hits);
    CHECK(l.size == TB_HUGE && screen_has(&t, "now") && screen_has(&t, "-2s") && screen_has(&t, "\xe2\x9c\xb6"));
    CHECK(screen_has(&t, "RESOURCES") && screen_has(&t, "TRANSCRIPT") && screen_has(&t, "RECORDING"));
    /* the big mix keeps a blank column inside its frame; the resources panel has no rows of nothing */
    int mx, my;
    CHECK(where(&t, "OTHER", &mx, &my));
    tb_rect mixr = l.p[TB_P_MIX];
    int lane_x = -1;
    for (int y = mixr.y; y < mixr.y + mixr.h; y++) {
        if (strcmp(cell_at(&t, mixr.x + 2, y)->ch, "M") == 0 && strcmp(cell_at(&t, mixr.x + 3, y)->ch, "I") == 0) lane_x = mixr.x + 2;
    }
    CHECK(lane_x == mixr.x + 2);
    tb_rect rr = l.p[TB_P_RES];
    int blank = 0;
    for (int y = rr.y + 1; y < rr.y + rr.h - 1; y++) {
        bool empty = true;
        for (int x = rr.x + 1; x < rr.x + rr.w - 1; x++) empty = empty && strcmp(cell_at(&t, x, y)->ch, " ") == 0;
        blank += empty;
    }
    CHECK(blank <= 1);
    CHECK(screen_has(&t, "rate"));

    /* the disk line: an estimate at the start, frozen while paused */
    static tb_res fresh;
    tb_res_init(&fresh);
    tb_res_disk_feed(&fresh, true, false, 0, 1.0);
    tb_res_disk_feed(&fresh, true, false, 44, 2.0);
    view.res = &fresh;
    st.state = TB_RECORDING;
    view.free_bytes = 9000000000LL; /* 5 h of flac with its channel files */
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "writing \xc2\xb7 9.0 GB free \xc2\xb7 ~5 h 0 min left") && !screen_has(&t, "writing 0"));

    view.free_bytes = 212000000000LL;
    st.state = TB_PAUSED;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "paused \xc2\xb7") && !screen_has(&t, "writing"));
    st.state = TB_IDLE;
    view.res = NULL;

    /* idle with nothing heard: the mix says what it is for */
    static tb_hist quiet;
    memset(&quiet, 0, sizeof quiet);
    view.mix = &quiet;
    draw(&t, 160, 48, &l, &hits);
    CHECK(screen_has(&t, "press r to record \xe2\x80\x94 the mix draws here"));
    view.mix = &mixh;
    draw(&t, 160, 48, &l, &hits);
    CHECK(!screen_has(&t, "the mix draws here"));

    /* large: about 10 recordings visible before the logo */
    tb_recs big;
    CHECK(tb_recs_init(&big));
    big.n = 40;
    for (int i = 0; i < 40; i++) {
        memset(&big.items[i], 0, sizeof big.items[i]);
        snprintf(big.items[i].name, sizeof big.items[i].name, "take %d", i);
        big.items[i].seconds = 1;
    }
    view.recs = &big;
    for (int k = 0; k < 2; k++) {
        draw(&t, k ? 150 : 160, k ? 45 : 50, &l, &hits);
        int rows = 0;
        for (int i = 0; i < hits.n; i++) rows += hits.h[i].kind == TB_H_REC_ROW;
        CHECK(rows >= 9);
        if (rows < 9) fprintf(stderr, "  %d recordings visible, recs panel %dx%d\n", rows, l.p[TB_P_RECS].w, l.p[TB_P_RECS].h);
    }
    view.recs = &recs;
    view.sel = 0;
    view.scroll = 0;
    tb_recs_free(&big);

    /* the tiny card uses its rows: logo, state, meter, keys, what to do */
    draw(&t, 50, 16, &l, &hits);
    CHECK(screen_has(&t, "r record \xc2\xb7 ? help \xc2\xb7 q quit") && screen_has(&t, "make me bigger") && screen_has(&t, "TAPEBOX"));

    /* the header drops whole parts that do not fit, never half of one */
    draw(&t, 80, 20, &l, &hits);
    char hdr[2048];
    row_text(&t, 0, hdr, sizeof hdr);
    CHECK(strstr(hdr, "212.0 GB free") || !strstr(hdr, "\xc2\xb7 2"));
    CHECK(strstr(hdr, "/home/user/Music/Tapebox") || !strstr(hdr, "/home"));
    CHECK(strstr(hdr, "MIC"));
    tb_term_free(&t);
    tb_term_free(&u);
}

/* ---- focus: the focused panel is the only one with the focus border, and the footer names it ---- */

static bool same_rgb(tb_rgb a, tb_rgb b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

/* how many border cells of `r` have the focus colour, and how many cells the border has */
static int border_focus_cells(const tb_term *t, tb_rect r, int *total)
{
    int n = 0, all = 0;
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w; x++) {
            if (x != r.x && x != r.x + r.w - 1 && y != r.y && y != r.y + r.h - 1) continue;
            const tb_cell *c = cell_at(t, x, y);
            if (y == r.y && x >= r.x + 2 && strcmp(c->ch, "\xe2\x94\x80") != 0 && strcmp(c->ch, "\xe2\x94\x81") != 0) continue; /* title and note on the top rule */
            all++;
            if (same_rgb(c->fg, TB_C_FOCUS)) n++;
        }
    *total = all;
    return n;
}

static void test_focus(void)
{
    static const struct { enum tb_focus f; int strip; enum tb_panel panel; const char *name; const char *title; } T[] = {
        {TB_FOCUS_DECK, 0, TB_P_DECK, "Deck:", "\xe2\x96\xb8 DECK"},
        {TB_FOCUS_STRIP, 0, TB_P_MIXER, "Mixer MIC:", "\xe2\x96\xb8 MIXER"},
        {TB_FOCUS_STRIP, 3, TB_P_MIXER, "Mixer RECORDING:", "\xe2\x96\xb8 MIXER"},
        {TB_FOCUS_LIST, 0, TB_P_RECS, "Recordings:", "\xe2\x96\xb8 RECORDINGS"},
        {TB_FOCUS_TRANSCRIPT, 0, TB_P_TRANSCRIPT, "Transcript:", "\xe2\x96\xb8 TRANSCRIPT"},
    };
    static const int dims[][2] = {{160, 48}, {110, 36}, {100, 30}, {80, 24}, {70, 20}};
    tb_term t;
    tb_hits hits;
    tb_layout l;
    CHECK(tb_term_init(&t, 4, 4));
    view.popup = TB_POP_NONE;
    view.edit = TB_E_NONE;
    view.message = NULL;
    for (size_t d = 0; d < sizeof dims / sizeof dims[0]; d++)
        for (size_t k = 0; k < sizeof T / sizeof T[0]; k++) {
            int w = dims[d][0], h = dims[d][1];
            view.focus = T[k].f;
            view.strip = T[k].strip;
            CHECK(tb_term_resize(&t, w, h));
            tb_term_clear(&t);
            tb_layout_compute(&l, w, h, T[k].f == TB_FOCUS_DECK ? 0 : T[k].f == TB_FOCUS_STRIP ? 1 : T[k].f == TB_FOCUS_LIST ? 2 : 3);
            if (l.p[TB_P_HEADER].w == w && l.p[TB_P_HEADER].h == h) continue; /* the tiny card has no panels */
            tb_view_draw(&t, &l, &view, &hits);
            bool focused_shown = false;
            for (int p = 0; p < TB_P_COUNT; p++) {
                if (!l.shown[p] || p == TB_P_HEADER || p == TB_P_FOOTER || p == TB_P_LOGO) continue;
                int total, n = border_focus_cells(&t, l.p[p], &total);
                if (p == (int)T[k].panel) {
                    focused_shown = true;
                    CHECK(n == total && total > 0); /* every border cell, corners included */
                    CHECK(strcmp(cell_at(&t, l.p[p].x, l.p[p].y)->ch, "\xe2\x94\x8f") == 0); /* heavy corner */
                } else CHECK(n == 0);
            }
            if (focused_shown) CHECK(screen_has(&t, T[k].title));
            else CHECK(!screen_has(&t, "\xe2\x96\xb8 ")); /* tabbed: the focus is on another tab's panel, so none is marked here */
            char foot[2048];
            row_text(&t, h - 1, foot, sizeof foot);
            const char *at = strstr(foot, T[k].name);
            CHECK(at != NULL && at - foot <= 4); /* the hint line starts with the target's name */
            if (!at) fprintf(stderr, "  focus %s at %dx%d: footer \"%s\"\n", T[k].name, w, h, foot);
        }
    /* a focused strip is marked with reverse video, not only bold; the others are not */
    view.focus = TB_FOCUS_STRIP;
    for (int s = 0; s < TB_STRIPS; s++) {
        view.strip = s;
        draw(&t, 160, 48, &l, &hits);
        tb_rect in = (tb_rect){l.p[TB_P_MIXER].x + 1, l.p[TB_P_MIXER].y + 1, l.p[TB_P_MIXER].w - 2, l.p[TB_P_MIXER].h - 2};
        int sw = (in.w - 2) / TB_STRIPS, x0 = in.x + 1 + s * sw;
        CHECK(cell_at(&t, x0, in.y)->attr & TB_A_REVERSE);
        for (int o = 0; o < TB_STRIPS; o++)
            if (o != s) CHECK(!(cell_at(&t, in.x + 1 + o * sw, in.y)->attr & TB_A_REVERSE));
    }
    /* the selected row of a list is a reverse bar only while that list has focus */
    view.sel = 2;
    view.focus = TB_FOCUS_LIST;
    draw(&t, 160, 48, &l, &hits);
    int rx, ry;
    CHECK(where(&t, "voice memo", &rx, &ry) && (cell_at(&t, rx, ry)->attr & TB_A_REVERSE));
    view.focus = TB_FOCUS_DECK;
    draw(&t, 160, 48, &l, &hits);
    CHECK(where(&t, "voice memo", &rx, &ry) && !(cell_at(&t, rx, ry)->attr & TB_A_REVERSE) && !(cell_at(&t, rx, ry)->attr & TB_A_BOLD));
    view.tr_sel = 1;
    view.focus = TB_FOCUS_TRANSCRIPT;
    draw(&t, 160, 48, &l, &hits);
    CHECK(where(&t, "Yes, Friday", &rx, &ry) && (cell_at(&t, rx, ry)->attr & TB_A_REVERSE));
    view.focus = TB_FOCUS_LIST;
    draw(&t, 160, 48, &l, &hits);
    CHECK(where(&t, "Yes, Friday", &rx, &ry) && !(cell_at(&t, rx, ry)->attr & TB_A_REVERSE));
    view.sel = 0;
    view.focus = TB_FOCUS_STRIP;
    view.strip = 1;
    view.message = "recording to call-anna.flac";
    tb_term_free(&t);
}

/* the row (0-based) a text is on, -1 when it is not drawn */
static int row_of(const tb_term *t, const char *needle)
{
    char row[2048];
    for (int y = 0; y < t->back.h; y++) {
        row_text(t, y, row, sizeof row);
        if (strstr(row, needle)) return y;
    }
    return -1;
}

static void test_share_popups(void)
{
    static const int dims[2][2] = {{80, 24}, {160, 48}};
    for (int d = 0; d < 2; d++) {
        tb_term t;
        tb_hits hits;
        tb_layout l;
        CHECK(tb_term_init(&t, 4, 4));
        view.popup = TB_POP_SHARE;
        view.popup_sel = 0;
        view.share_page = "";
        draw(&t, dims[d][0], dims[d][1], &l, &hits);
        int note = row_of(&t, "The files hold the audio and the transcript with speaker names.");
        int html = row_of(&t, "Web page (.html): player and transcript");
        int video = row_of(&t, "Video (.mp4) for chats");
        int subs = row_of(&t, "Subtitles (.srt, .vtt)");
        int all = row_of(&t, "All of them");
        CHECK(screen_has(&t, "share"));
        CHECK(note >= 0 && html == note + 1 && video == html + 1 && subs == video + 1 && all == subs + 1);
        int items = 0;
        for (int i = 0; i < hits.n; i++) items += hits.h[i].kind == TB_H_POPUP_ITEM;
        CHECK(items == 4); /* the note is not an item */
        /* everything inside the box: the row has the box's border on both sides */
        char row[2048];
        row_text(&t, html, row, sizeof row);
        CHECK(strstr(row, "\xe2\x94\x82") != NULL || strstr(row, "|") != NULL);

        view.popup = TB_POP_SHARED;
        view.share_page = "/x/talk.html";
        draw(&t, dims[d][0], dims[d][1], &l, &hits);
        int page = row_of(&t, "Open the page  talk.html");
        int folder = row_of(&t, "Open the folder");
        int path = row_of(&t, "Copy the path");
        CHECK(page >= 0 && folder == page + 1 && path == folder + 1);
        view.share_page = "";
        draw(&t, dims[d][0], dims[d][1], &l, &hits);
        folder = row_of(&t, "Open the folder");
        CHECK(!screen_has(&t, "Open the page") && folder >= 0 && row_of(&t, "Copy the path") == folder + 1);
        items = 0;
        for (int i = 0; i < hits.n; i++) items += hits.h[i].kind == TB_H_POPUP_ITEM;
        CHECK(items == 2);

        view.popup = TB_POP_HELP;
        draw(&t, dims[d][0], dims[d][1], &l, &hits);
        view.popup_sel = 100; /* scrolled to the end: the line is among the last */
        draw(&t, dims[d][0], dims[d][1], &l, &hits);
        view.popup = TB_POP_NONE;
        view.popup_sel = 0;
        tb_term_free(&t);
    }
    {
        tb_term t;
        tb_hits hits;
        tb_layout l;
        CHECK(tb_term_init(&t, 4, 4));
        view.popup = TB_POP_HELP;
        draw(&t, 160, 48, &l, &hits);
        CHECK(screen_has(&t, "S   share"));
        view.popup = TB_POP_NONE;
        tb_term_free(&t);
    }
}

/* the regions of the transcript box: speakers and lines */
static int transcript_hits(const tb_hits *hits)
{
    int n = 0;
    for (int i = 0; i < hits->n; i++)
        if (hits->h[i].kind == TB_H_SPEAKER || hits->h[i].kind == TB_H_TLINE) n++;
    return n;
}

/* how many rows of the screen have `needle` */
static int rows_with(const tb_term *t, const char *needle)
{
    char row[2048];
    int n = 0;
    for (int y = 0; y < t->back.h; y++) {
        row_text(t, y, row, sizeof row);
        if (strstr(row, needle)) n++;
    }
    return n;
}

/* the finished transcript as the live one: a row per line with its time, the name only where the voice changes
 * (no paragraph made of several lines: going from live to final must not look like text disappearing) */
/* the recording being made: its own row above the files (not in recs), selectable by a click, marked when it is the
 * one shown; the files keep their order below it */
static void test_live_row(void)
{
    tb_term t;
    CHECK(tb_term_init(&t, 120, 40));
    tb_layout l;
    tb_hits hits;
    memset(&hits, 0, sizeof hits);
    enum tb_focus was = view.focus;
    view.focus = TB_FOCUS_LIST;
    st.state = TB_RECORDING;
    st.seconds = 42.0;
    view.live_secs = 42.0;
    view.sel = 1;
    view.live_row = true;
    view.live_sel = true;
    draw(&t, 120, 40, &l, &hits);
    int lx, ly;
    CHECK(where(&t, "* Recording now  0:42", &lx, &ly));
    int first_y = -1;
    for (int i = 0; i < hits.n; i++)
        if (hits.h[i].kind == TB_H_REC_ROW && hits.h[i].index == 0) first_y = hits.h[i].r.y;
    CHECK(first_y == ly + 1); /* the newest file is right under it */
    tb_hit h;
    CHECK(tb_hits_find(&hits, lx + 2, ly, &h) && h.kind == TB_H_REC_ROW && h.index == -1);
    CHECK(strcmp(cell_at(&t, lx - 2, ly)->ch, "\xe2\x96\xb8") == 0); /* marked: it is the one shown */
    CHECK(strcmp(cell_at(&t, lx - 2, first_y + 1)->ch, "\xe2\x96\xb8") != 0); /* and the old row under the cursor is not */
    CHECK(screen_has(&t, "recording in progress")); /* the waveform area has nothing of an old file while the live row is shown */
    /* the old row is the selected one again: the live row is no longer marked and the file is */
    view.live_sel = false;
    draw(&t, 120, 40, &l, &hits);
    CHECK(where(&t, "* Recording now", &lx, &ly) && !screen_has(&t, "recording in progress"));
    CHECK(strcmp(cell_at(&t, lx - 2, ly)->ch, "\xe2\x96\xb8") != 0);
    CHECK(strcmp(cell_at(&t, lx - 2, first_y + 1)->ch, "\xe2\x96\xb8") == 0);
    /* with no file at all the row is the whole list */
    tb_recs none = {recs.items, 0};
    const tb_recs *keep = view.recs;
    view.recs = &none;
    view.live_sel = true;
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "* Recording now") && !screen_has(&t, "no recordings yet"));
    view.recs = keep;
    /* a short list: the live row scrolls with the rest, the selected file stays in view */
    draw(&t, 120, 22, &l, &hits);
    view.live_sel = false;
    view.sel = 4;
    draw(&t, 120, 22, &l, &hits);
    CHECK(screen_has(&t, "m\xc3\xa9moire"));
    /* the popup that asks before a transcript is replaced */
    view.popup = TB_POP_CONFIRM_TRANSCRIBE;
    view.confirm_name = "standup";
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "Write \"standup\" down again?") && screen_has(&t, "The current transcript and the names you gave are replaced."));
    view.popup = TB_POP_NONE;
    view.confirm_name = NULL;
    view.live_row = view.live_sel = false;
    view.sel = 0;
    st.state = TB_IDLE;
    st.seconds = 0.0;
    view.focus = was;
    tb_term_free(&t);
}

static void test_lines_not_paragraphs(void)
{
    tb_term t;
    CHECK(tb_term_init(&t, 160, 48));
    tb_layout l;
    tb_hits hits;
    memset(&hits, 0, sizeof hits);
    tb_transcript one;
    tb_transcript_init(&one);
    int me = tb_transcript_speaker(&one, "mic", "Zed", "mic");
    int an = tb_transcript_speaker(&one, "call-1", "Quin", "call");
    tb_transcript_add(&one, 1, 2, me, "first alpha");
    tb_transcript_add(&one, 2.5, 3, me, "second bravo");
    tb_transcript_add(&one, 3.2, 4, me, "third charlie");
    tb_transcript_add(&one, 5, 6, an, "fourth delta");
    tb_transcript_add(&one, 7, 8, me, "fifth echo");
    const tb_transcript *was = view.tr;
    view.tr = &one;
    view.tr_sel = -1;
    view.tr_scroll = 0;
    for (int live = 0; live < 2; live++) {
        view.tr_live = live == 1;
        draw(&t, 160, 48, &l, &hits);
        static const char *const words[] = {"first alpha", "second bravo", "third charlie", "fourth delta", "fifth echo"};
        int ys[5];
        for (int i = 0; i < 5; i++) {
            int x;
            CHECK(where(&t, words[i], &x, &ys[i]));
            if (i > 0) CHECK(ys[i] == ys[i - 1] + 1); /* each on a row of its own */
        }
        CHECK(screen_has(&t, "0:02") && screen_has(&t, "0:03") && screen_has(&t, "0:07")); /* each with its time */
        CHECK(rows_with(&t, "Zed") == 2 && rows_with(&t, "Quin") == 1); /* the name where the voice changes only */
        char row[2048];
        row_text(&t, ys[1], row, sizeof row);
        CHECK(!strstr(row, "Zed"));
        row_text(&t, ys[4], row, sizeof row);
        CHECK(strstr(row, "Zed") != NULL);
        if (!live) {
            int lines = 0, speakers = 0;
            for (int i = 0; i < hits.n; i++) {
                lines += hits.h[i].kind == TB_H_TLINE;
                speakers += hits.h[i].kind == TB_H_SPEAKER;
            }
            CHECK(lines == 5 && speakers == 3); /* every line plays on its own; a name is clicked where it shows */
        }
    }
    view.tr_live = false;
    view.tr = was;
    view.tr_sel = 1;
    tb_transcript_free(&one);
    tb_term_free(&t);
}

static void test_live(void)
{
    tb_term t;
    CHECK(tb_term_init(&t, 120, 40));
    tb_layout l;
    tb_hits hits;
    memset(&hits, 0, sizeof hits);
    view.tr_live = true;
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "\xe2\x97\x8f live") && !screen_has(&t, "s behind"));
    CHECK(transcript_hits(&hits) == 0); /* the lines of a recording still being made: nothing to click */
    int px, py;
    CHECK(where(&t, "Friday works", &px, &py));
    const tb_cell *c = cell_at(&t, px, py);
    CHECK(memcmp(&c->fg, &TB_C_DIM, sizeof(tb_rgb)) == 0); /* dim: still to be replaced */
    tb_transcript big;
    tb_transcript_init(&big);
    int sp = tb_transcript_speaker(&big, "mic", "Me", "mic");
    for (int i = 1; i <= 60; i++) {
        char text[64];
        snprintf(text, sizeof text, " line %d spoken", i);
        tb_transcript_add(&big, i, i + 1, sp, text);
    }
    view.tr = &big;
    view.tr_sel = 3; /* ignored while live */
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "line 60 spoken"));
    tb_transcript none;
    tb_transcript_init(&none);
    view.tr = &none;
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "nothing written down yet") && !screen_has(&t, "Nobody speaks"));
    /* a follower listens and has written nothing yet (no live file): the badge and "listening", never "press t" */
    view.tr = NULL;
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "\xe2\x97\x8f live") && screen_has(&t, "listening\xe2\x80\xa6 nothing written down yet"));
    CHECK(!screen_has(&t, "press t") && transcript_hits(&hits) == 0);
    view.live_behind = 9;
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "9 s behind"));
    view.live_behind = 0;
    view.tr_live = false;
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "press t") && !screen_has(&t, "\xe2\x97\x8f live"));
    view.tr_live = true;
    view.tr = &none;
    view.live_behind = 42;
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "42 s behind"));
    view.live_behind = 4;
    draw(&t, 120, 40, &l, &hits);
    CHECK(!screen_has(&t, "s behind"));
    view.scribe_pct = 42;
    view.scribe_finishing = true;
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "finishing\xe2\x80\xa6  42%"));
    view.scribe_finishing = false;
    draw(&t, 120, 40, &l, &hits);
    CHECK(screen_has(&t, "writing down  42%"));
    view.tr_live = false;
    view.live_behind = 0;
    view.scribe_pct = -1;
    view.tr = &tr;
    view.tr_sel = 1;
    draw(&t, 120, 40, &l, &hits);
    CHECK(transcript_hits(&hits) > 0); /* a finished one: its lines and speakers take clicks again */
    tb_transcript_free(&big);
    tb_transcript_free(&none);
    tb_term_free(&t);
}

int main(void)
{
    fixture();
    test_share_popups();
    test_layout();
    test_cassette();
    test_strips();
    test_hits_and_follow();
    test_content();
    test_every_size();
    test_fix_round();
    test_adaptive();
    test_strip_rows();
    test_logo_res_and_big();
    test_focus();
    test_live();
    test_live_row();
    test_lines_not_paragraphs();
    tb_transcript_free(&tr);
    tb_recs_free(&recs);
    return check_result("uiview");
}
