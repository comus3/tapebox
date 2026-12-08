#include "uimodel.h"

#include "jread.h"

#include <limits.h>
#include <math.h>
#include <string.h>

#define METER_MIN (-54.0f)
#define FALL_DB_S 20.0
#define PEAK_HOLD_S 1.5
#define PEAK_FALL_DB_S 30.0
#define CLIP_DB (-0.1f)
#define ECHO_HOLD_S 0.6
#define KNEE_LOW 0.10f
#define KNEE_UNITY 0.75f

/* ---------------------------------------------------------------- parsing */

static bool next_is(const tb_jr *j, char c)
{
    const char *p = j->at;
    while (p < j->end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p < j->end && *p == c;
}

static float num_f(tb_jr *j, float keep)
{
    double v;
    if (!tb_jr_number(j, &v)) return keep;
    return isfinite(v) ? (float)v : keep;
}

static double num_d(tb_jr *j, double keep)
{
    double v;
    if (!tb_jr_number(j, &v)) return keep;
    return isfinite(v) ? v : keep;
}

/* a number as an int: out of range values are cut to the range (the cast alone is undefined for them) */
static int num_i(tb_jr *j, int keep)
{
    double v = num_d(j, keep);
    if (v >= (double)INT_MAX) return INT_MAX;
    if (v <= (double)INT_MIN) return INT_MIN;
    return (int)v;
}

/* a wrong type under a key is skipped like an unknown key: the odd value is ignored, the line still counts */
static void take_bool(tb_jr *j, bool *out)
{
    if (!next_is(j, 't') && !next_is(j, 'f')) {
        (void)tb_jr_skip(j);
        return;
    }
    (void)tb_jr_bool(j, out);
}

static void take_str(tb_jr *j, char *out, size_t n)
{
    if (!next_is(j, '"')) {
        (void)tb_jr_skip(j);
        return;
    }
    (void)tb_jr_copy(j, out, n);
}

static void take_pair(tb_jr *j, float out[2])
{
    if (!next_is(j, '[')) {
        (void)tb_jr_skip(j);
        return;
    }
    (void)tb_jr_enter(j, '[');
    for (int i = 0; tb_jr_item(j); i++) {
        if (i < 2)
            out[i] = num_f(j, out[i]);
        else
            (void)tb_jr_skip(j);
    }
}

static void read_channel(tb_jr *j, tb_ui_state *st, int ch)
{
    char key[24];
    tb_ui_chan *c = &st->ch[ch];
    if (!next_is(j, '{')) {
        (void)tb_jr_skip(j);
        return;
    }
    (void)tb_jr_enter(j, '{');
    while (tb_jr_key(j, key, sizeof key)) {
        if (tb_streq(key, "volume"))
            c->volume = num_f(j, c->volume);
        else if (tb_streq(key, "mute"))
            take_bool(j, &c->mute);
        else if (tb_streq(key, "feeding"))
            c->feeding = num_i(j, c->feeding);
        else if (ch == TB_CH_MIC && tb_streq(key, "source"))
            take_str(j, st->mic_source, sizeof st->mic_source);
        else if (ch == TB_CH_MIC && tb_streq(key, "label"))
            take_str(j, st->mic_label, sizeof st->mic_label);
        else if (ch == TB_CH_MIC && tb_streq(key, "present"))
            take_bool(j, &st->mic_present);
        else if (ch == TB_CH_CALL && tb_streq(key, "auto"))
            take_bool(j, &st->call_auto);
        else
            (void)tb_jr_skip(j);
    }
}

static void read_sources(tb_jr *j, tb_ui_state *st)
{
    char key[24];
    st->nsources = 0;
    if (!next_is(j, '[')) {
        (void)tb_jr_skip(j);
        return;
    }
    (void)tb_jr_enter(j, '[');
    while (tb_jr_item(j)) {
        if (st->nsources >= TB_UI_SOURCES || !next_is(j, '{')) {
            (void)tb_jr_skip(j);
            continue;
        }
        tb_ui_source *s = &st->sources[st->nsources];
        memset(s, 0, sizeof *s);
        (void)tb_jr_enter(j, '{');
        while (tb_jr_key(j, key, sizeof key)) {
            if (tb_streq(key, "name"))
                take_str(j, s->name, sizeof s->name);
            else if (tb_streq(key, "label"))
                take_str(j, s->label, sizeof s->label);
            else if (tb_streq(key, "default"))
                take_bool(j, &s->is_default);
            else
                (void)tb_jr_skip(j);
        }
        st->nsources++;
    }
}

static void read_apps(tb_jr *j, tb_ui_state *st)
{
    char key[24];
    st->napps = 0;
    if (!next_is(j, '[')) {
        (void)tb_jr_skip(j);
        return;
    }
    (void)tb_jr_enter(j, '[');
    while (tb_jr_item(j)) {
        if (st->napps >= TB_UI_APPS || !next_is(j, '{')) {
            (void)tb_jr_skip(j);
            continue;
        }
        tb_ui_app *a = &st->apps[st->napps];
        memset(a, 0, sizeof *a);
        (void)tb_jr_enter(j, '{');
        while (tb_jr_key(j, key, sizeof key)) {
            if (tb_streq(key, "id"))
                take_str(j, a->id, sizeof a->id);
            else if (tb_streq(key, "label"))
                take_str(j, a->label, sizeof a->label);
            else if (tb_streq(key, "channel"))
                take_str(j, a->channel, sizeof a->channel);
            else if (tb_streq(key, "on_mic"))
                take_bool(j, &a->on_mic);
            else if (tb_streq(key, "pinned"))
                take_bool(j, &a->pinned);
            else if (tb_streq(key, "streams"))
                a->feeding = num_d(j, 0) > 0;
            else
                (void)tb_jr_skip(j);
        }
        st->napps++;
    }
}

static void read_formats(tb_jr *j, tb_ui_state *st)
{
    st->nformats = 0;
    if (!next_is(j, '[')) {
        (void)tb_jr_skip(j);
        return;
    }
    (void)tb_jr_enter(j, '[');
    while (tb_jr_item(j)) {
        if (st->nformats >= (int)TB_LEN(st->formats) || !next_is(j, '"')) {
            (void)tb_jr_skip(j);
            continue;
        }
        (void)tb_jr_copy(j, st->formats[st->nformats++], sizeof st->formats[0]);
    }
}

static void read_state_value(tb_jr *j, tb_ui_state *st)
{
    char name[16] = "";
    take_str(j, name, sizeof name);
    /* a word this program does not know keeps what it showed */
    if (tb_streq(name, "recording"))
        st->state = TB_RECORDING;
    else if (tb_streq(name, "paused"))
        st->state = TB_PAUSED;
    else if (tb_streq(name, "idle"))
        st->state = TB_IDLE;
}

static void read_state(tb_jr *j, tb_ui_state *st)
{
    char key[24];
    (void)tb_jr_enter(j, '{');
    while (tb_jr_key(j, key, sizeof key)) {
        if (tb_streq(key, "state"))
            read_state_value(j, st);
        else if (tb_streq(key, "file"))
            take_str(j, st->file, sizeof st->file);
        else if (tb_streq(key, "last"))
            take_str(j, st->last, sizeof st->last);
        else if (tb_streq(key, "error"))
            take_str(j, st->error, sizeof st->error);
        else if (tb_streq(key, "folder"))
            take_str(j, st->folder, sizeof st->folder);
        else if (tb_streq(key, "format"))
            take_str(j, st->format, sizeof st->format);
        else if (tb_streq(key, "language"))
            take_str(j, st->language, sizeof st->language);
        else if (tb_streq(key, "seconds"))
            st->seconds = num_d(j, st->seconds);
        else if (tb_streq(key, "rate"))
            st->rate = num_i(j, st->rate);
        else if (tb_streq(key, "pid")) {
            int pid = num_i(j, 0);
            st->pid = pid > 0 ? pid : 0;
        }
        else if (tb_streq(key, "dropped")) {
            double d = num_d(j, 0);
            st->dropped = d > 0 && d < 1.8e19 ? (uint64_t)d : 0;
        } else if (tb_streq(key, "listening"))
            take_bool(j, &st->listening);
        else if (tb_streq(key, "stems"))
            take_bool(j, &st->stems);
        else if (tb_streq(key, "limiter"))
            take_bool(j, &st->limiter);
        else if (tb_streq(key, "transcribe"))
            take_bool(j, &st->transcribe);
        else if (tb_streq(key, "master"))
            st->master = num_f(j, st->master);
        else if (tb_streq(key, "mic"))
            read_channel(j, st, TB_CH_MIC);
        else if (tb_streq(key, "call"))
            read_channel(j, st, TB_CH_CALL);
        else if (tb_streq(key, "other"))
            read_channel(j, st, TB_CH_OTHER);
        else if (tb_streq(key, "formats"))
            read_formats(j, st);
        else if (tb_streq(key, "sources"))
            read_sources(j, st);
        else if (tb_streq(key, "apps"))
            read_apps(j, st);
        else
            (void)tb_jr_skip(j);
    }
}

static void read_levels(tb_jr *j, tb_ui_levels *lv)
{
    char key[24];
    (void)tb_jr_enter(j, '{');
    while (tb_jr_key(j, key, sizeof key)) {
        if (tb_streq(key, "t"))
            lv->t = num_d(j, lv->t);
        else if (tb_streq(key, "mic"))
            take_pair(j, lv->in[TB_CH_MIC]);
        else if (tb_streq(key, "call"))
            take_pair(j, lv->in[TB_CH_CALL]);
        else if (tb_streq(key, "other"))
            take_pair(j, lv->in[TB_CH_OTHER]);
        else if (tb_streq(key, "out"))
            take_pair(j, lv->out);
        else if (tb_streq(key, "gr"))
            lv->gr = num_f(j, lv->gr);
        else
            (void)tb_jr_skip(j);
    }
}

/* First pass: is it whole JSON, and what is it? Nothing is stored yet, so a cut line changes nothing. */
static char classify(const char *line, size_t len)
{
    tb_jr j;
    char key[24], ev[16] = "";
    bool has_state = false;
    tb_jr_open(&j, line, len);
    if (!next_is(&j, '{') || !tb_jr_enter(&j, '{')) return 0;
    while (tb_jr_key(&j, key, sizeof key)) {
        if (tb_streq(key, "state")) {
            has_state = true;
            (void)tb_jr_skip(&j);
        } else if (tb_streq(key, "ev") && next_is(&j, '"')) {
            (void)tb_jr_copy(&j, ev, sizeof ev);
        } else {
            (void)tb_jr_skip(&j);
        }
    }
    if (!tb_jr_done(&j)) return 0;
    if (tb_streq(ev, "lv")) return 'l';
    return has_state ? 's' : 0;
}

char tb_ui_parse(const char *line, size_t len, tb_ui_state *st, tb_ui_levels *lv)
{
    if (!line) return 0;
    char kind = classify(line, len);
    if (kind == 0) return 0;
    tb_jr j;
    tb_jr_open(&j, line, len);
    if (kind == 'l') {
        if (lv) read_levels(&j, lv);
    } else if (st) {
        read_state(&j, st);
    }
    return kind;
}

/* ---------------------------------------------------------------- faders and meters */

float tb_fader_to_db(float pos)
{
    if (!(pos > 0.0f)) return TB_VOL_MIN;
    if (pos > 1.0f) pos = 1.0f;
    if (pos <= 0.005f) return TB_VOL_MIN;
    if (pos < KNEE_LOW) return TB_VOL_MIN + (pos / KNEE_LOW) * (-40.0f - TB_VOL_MIN);
    if (pos < KNEE_UNITY) return -40.0f + (pos - KNEE_LOW) / (KNEE_UNITY - KNEE_LOW) * 40.0f;
    return (pos - KNEE_UNITY) / (1.0f - KNEE_UNITY) * TB_VOL_MAX;
}

float tb_db_to_fader(float db)
{
    if (!(db > TB_VOL_MIN)) return 0.0f;
    if (db > TB_VOL_MAX) db = TB_VOL_MAX;
    if (db < -40.0f) return (db - TB_VOL_MIN) / (-40.0f - TB_VOL_MIN) * KNEE_LOW;
    if (db < 0.0f) return KNEE_LOW + (db + 40.0f) / 40.0f * (KNEE_UNITY - KNEE_LOW);
    return KNEE_UNITY + db / TB_VOL_MAX * (1.0f - KNEE_UNITY);
}

float tb_snap_db(float db)
{
    if (fabsf(db) < 0.35f) return 0.0f;
    if (db > TB_VOL_MAX) db = TB_VOL_MAX;
    if (db < TB_VOL_MIN) db = TB_VOL_MIN;
    return roundf(db * 10.0f) / 10.0f;
}

float tb_meter_fill(float db)
{
    float f = (db - METER_MIN) / -METER_MIN;
    return f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
}

void tb_ballistic_feed(tb_ballistic *b, float db, double now)
{
    if (!isfinite(db) || db < TB_DB_FLOOR) db = TB_DB_FLOOR;
    double dt = b->seen && now > b->at ? now - b->at : 0.0;
    if (!b->seen) {
        b->level = b->peak = db;
        b->peak_at = now;
        b->seen = true;
    }
    b->at = now;
    float fallen = b->level - (float)(FALL_DB_S * dt);
    b->level = db > fallen ? db : fallen; /* fast attack: a louder value is taken at once */
    if (b->level < TB_DB_FLOOR) b->level = TB_DB_FLOOR;
    if (db >= b->peak) {
        b->peak = db;
        b->peak_at = now;
    } else if (now - b->peak_at > PEAK_HOLD_S) {
        float p = b->peak - (float)(PEAK_FALL_DB_S * dt);
        b->peak = p > b->level ? p : b->level;
    }
    if (db >= CLIP_DB) b->clip = true;
}

/* ---------------------------------------------------------------- history and hold */

void tb_hist_push(tb_hist *h, float v)
{
    const int cap = (int)TB_LEN(h->v);
    h->v[h->head] = v;
    h->head = (h->head + 1) % cap;
    if (h->n < cap) h->n++;
}

float tb_hist_at(const tb_hist *h, int i)
{
    const int cap = (int)TB_LEN(h->v);
    if (i < 0 || i >= h->n) return 0.0f;
    return h->v[(h->head - h->n + i + cap) % cap];
}

void tb_hold_touch(tb_hold *h, const char *key, double now)
{
    (void)tb_copy(h->key, sizeof h->key, key);
    h->until = now + ECHO_HOLD_S;
}

bool tb_hold_active(const tb_hold *h, const char *key, double now)
{
    return h->key[0] != '\0' && tb_streq(h->key, key) && now < h->until;
}
