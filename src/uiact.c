/* What the user does in tapebox-ui: keys, mouse, the inline fields, the popups, and what goes to the engine
 * (the echo hold and the coalesced fader sends live here too). */
#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "share.h"
#include "uiapp.h"

#define FADER_EVERY 0.05 /* a moving fader talks to the engine 20 times a second at most */
#define HELP_MAX 27

/* ---------------------------------------------------------------- messages and the engine */

void tbui_say(tb_uiapp *a, const char *text, bool error)
{
    tb_copy(a->msg, sizeof a->msg, text);
    a->msg_err = error;
    a->msg_until = a->now + TB_SAY_FOR;
    a->need_frame = true;
}

void tbui_sayf(tb_uiapp *a, bool error, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    tbui_say(a, buf, error);
}

bool tbui_send(tb_uiapp *a, const char *fmt, ...)
{
    char buf[480];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof buf) {
        tbui_say(a, "That is too long to send.", true);
        return false;
    }
    if (a->link.fd < 0 && a->link.no_spawn) { /* it was stopped (tapebox quit): this request starts it again */
        tb_copy(a->pending, sizeof a->pending, buf);
        tb_elink_allow_spawn(&a->link, a->now);
        tbui_say(a, "Starting the engine...", false);
        return true;
    }
    if (!tb_elink_send(&a->link, a->now, buf)) {
        tbui_say(a, "The engine is not there (reconnecting).", true);
        return false;
    }
    return true;
}

/* a control the user just moved keeps its own value for a moment: the engine's older echo must not move it back */
void tbui_hold(tb_uiapp *a, const char *key)
{
    tb_hold *slot = NULL;
    for (int i = 0; i < TB_HOLDS; i++) {
        if (tb_streq(a->holds[i].key, key)) {
            slot = &a->holds[i];
            break;
        }
        if (!slot && !tb_hold_active(&a->holds[i], a->holds[i].key, a->now)) slot = &a->holds[i];
    }
    if (!slot) slot = &a->holds[0];
    tb_hold_touch(slot, key, a->now);
}

static bool held(const tb_uiapp *a, const char *key)
{
    for (int i = 0; i < TB_HOLDS; i++)
        if (tb_hold_active(&a->holds[i], key, a->now)) return true;
    return false;
}

/* `before` is what we showed; the engine's new state comes in a->st: what is held goes back */
void tbui_keep_held(tb_uiapp *a, const tb_ui_state *before)
{
    tb_ui_state *s = &a->st;
    char key[32];
    for (int i = 0; i < 3; i++) {
        snprintf(key, sizeof key, "%s.volume", tb_channel_name(i));
        if (held(a, key)) s->ch[i].volume = before->ch[i].volume;
        snprintf(key, sizeof key, "%s.mute", tb_channel_name(i));
        if (held(a, key)) s->ch[i].mute = before->ch[i].mute;
    }
    if (held(a, "master.volume")) s->master = before->master;
    if (held(a, "limiter")) s->limiter = before->limiter;
    if (held(a, "stems")) s->stems = before->stems;
    if (held(a, "format")) tb_copy(s->format, sizeof s->format, before->format);
    if (held(a, "mic.source")) tb_copy(s->mic_source, sizeof s->mic_source, before->mic_source);
    if (held(a, "call.auto")) s->call_auto = before->call_auto;
    if (held(a, "transcribe")) s->transcribe = before->transcribe;
    if (held(a, "transcribe.language")) tb_copy(s->language, sizeof s->language, before->language);
}

/* a hold that has run out: the engine may have said something else meanwhile (kept off the screen then), and it
 * will not say it again; what is still held stays as it is */
void tbui_release_holds(tb_uiapp *a)
{
    bool freed = false;
    for (int i = 0; i < TB_HOLDS; i++)
        if (a->holds[i].key[0] && !(a->now < a->holds[i].until)) {
            a->holds[i].key[0] = '\0';
            freed = true;
        }
    if (!freed || !a->eng_valid) return;
    tb_ui_state mine = a->st;
    a->eng.seconds = mine.seconds;
    a->st = a->eng;
    tbui_keep_held(a, &mine);
    a->need_frame = true;
}

/* ---------------------------------------------------------------- faders */

static void volume_key(int strip, char *out, size_t n)
{
    snprintf(out, n, "%s.volume", strip < 3 ? tb_channel_name(strip) : "master");
}

static float strip_db(const tb_uiapp *a, int strip)
{
    return strip < 3 ? a->st.ch[strip].volume : a->st.master;
}

static void fader_send(tb_uiapp *a, int i)
{
    char key[32];
    volume_key(i, key, sizeof key);
    float db = a->fader[i].db;
    a->fader[i].pending = false;
    a->fader[i].last = a->now;
    if (db <= TB_VOL_MIN + 0.01f) tbui_send(a, "set %s off", key);
    else tbui_send(a, "set %s %.1f", key, (double)db);
}

static void fader_set(tb_uiapp *a, int strip, float db)
{
    if (!(db > TB_VOL_MIN)) db = TB_VOL_MIN;
    if (db > TB_VOL_MAX) db = TB_VOL_MAX;
    if (db > TB_VOL_MIN) db = tb_snap_db(db);
    if (strip < 3) a->st.ch[strip].volume = db;
    else a->st.master = db;
    a->strip = strip;
    char key[32];
    volume_key(strip, key, sizeof key);
    tbui_hold(a, key);
    a->fader[strip].db = db;
    a->fader[strip].pending = true;
    if (a->now - a->fader[strip].last >= FADER_EVERY) fader_send(a, strip);
    a->need_frame = true;
}

/* a step in dB: off is the bottom of the line, the first step up from it lands at -40 dB, and a step down from
 * -40 dB or louder that would go under it goes to off */
static void fader_step(tb_uiapp *a, int strip, float delta)
{
    float db = strip_db(a, strip);
    if (db <= TB_VOL_MIN + 0.01f) {
        db = delta > 0.0f ? -40.0f : TB_VOL_MIN;
    } else {
        float next = db + delta;
        db = (db >= -40.0f && next < -40.0f) ? TB_VOL_MIN : next;
    }
    fader_set(a, strip, db);
}

static void fader_from_x(tb_uiapp *a, int strip, tb_rect r, int x)
{
    int span = r.w > 1 ? r.w - 1 : 1;
    float pos = (float)(x - r.x) / (float)span;
    pos = pos < 0.0f ? 0.0f : pos > 1.0f ? 1.0f : pos;
    fader_set(a, strip, tb_fader_to_db(pos));
}

void tbui_flush_faders(tb_uiapp *a)
{
    for (int i = 0; i < TB_STRIPS; i++)
        if (a->fader[i].pending && a->now - a->fader[i].last >= FADER_EVERY) fader_send(a, i);
}

double tbui_fader_deadline(const tb_uiapp *a)
{
    double t = -1.0;
    for (int i = 0; i < TB_STRIPS; i++)
        if (a->fader[i].pending && (t < 0.0 || a->fader[i].last + FADER_EVERY < t)) t = a->fader[i].last + FADER_EVERY;
    return t;
}

static void mute_toggle(tb_uiapp *a, int strip)
{
    if (strip < 0 || strip >= 3) {
        tbui_say(a, "What goes into the file has no mute.", false);
        return;
    }
    bool on = !a->st.ch[strip].mute;
    a->st.ch[strip].mute = on;
    char key[32];
    snprintf(key, sizeof key, "%s.mute", tb_channel_name(strip));
    tbui_hold(a, key);
    tbui_send(a, "set %s %s", key, on ? "on" : "off");
    a->need_frame = true;
}

static void flag_toggle(tb_uiapp *a, const char *key, bool *field)
{
    *field = !*field;
    tbui_hold(a, key);
    tbui_send(a, "set %s %s", key, *field ? "on" : "off");
    a->need_frame = true;
}

/* ---------------------------------------------------------------- the recorder */

static void record_toggle(tb_uiapp *a)
{
    if (a->st.state != TB_IDLE) {
        tbui_send(a, "stop");
    } else if (a->name[0]) {
        tbui_send(a, "start %s", a->name);
    } else {
        tbui_send(a, "start");
    }
}

static void pause_toggle(tb_uiapp *a)
{
    if (a->st.state == TB_IDLE) tbui_say(a, "Not recording.", false);
    else tbui_send(a, a->st.state == TB_PAUSED ? "resume" : "pause");
}

static bool idle_only(tb_uiapp *a)
{
    if (a->st.state == TB_IDLE) return true;
    tbui_say(a, "Not while recording.", false);
    return false;
}

static void format_cycle(tb_uiapp *a)
{
    if (!idle_only(a) || a->st.nformats == 0) return;
    int cur = 0;
    for (int i = 0; i < a->st.nformats; i++)
        if (tb_streq(a->st.formats[i], a->st.format)) cur = i;
    const char *next = a->st.formats[(cur + 1) % a->st.nformats];
    tb_copy(a->st.format, sizeof a->st.format, next);
    tbui_hold(a, "format");
    tbui_send(a, "set format %s", next);
}

/* ---------------------------------------------------------------- popups */

const tb_ui_state *tbui_view_state(tb_uiapp *a)
{
    if (a->popup != TB_POP_MIC) return &a->st;
    /* the engine lists the devices; the picker also offers "default" and "none", as the other window's list */
    memcpy(&a->vst, &a->st, sizeof a->vst);
    tb_ui_source *list = a->vst.sources;
    int n = 0;
    char def[128] = "";
    for (int i = 0; i < a->st.nsources; i++)
        if (a->st.sources[i].is_default) tb_copy(def, sizeof def, a->st.sources[i].label[0] ? a->st.sources[i].label : a->st.sources[i].name);
    memset(list, 0, sizeof a->vst.sources);
    tb_copy(list[n].name, sizeof list[n].name, "default");
    if (def[0]) snprintf(list[n].label, sizeof list[n].label, "System default (%.100s)", def);
    else tb_copy(list[n].label, sizeof list[n].label, "System default");
    n++;
    bool found = false;
    for (int i = 0; i < a->st.nsources && i < TB_MIC_MAX; i++) {
        list[n] = a->st.sources[i];
        list[n].is_default = a->st.sources[i].is_default;
        if (tb_streq(list[n].name, a->st.mic_source)) found = true;
        n++;
    }
    if (!found && !tb_streq(a->st.mic_source, "default") && !tb_streq(a->st.mic_source, "none") && a->st.mic_source[0] && n < TB_UI_SOURCES - 1) {
        tb_copy(list[n].name, sizeof list[n].name, a->st.mic_source);
        snprintf(list[n].label, sizeof list[n].label, "%.100s (not there)", a->st.mic_source);
        n++;
    }
    tb_copy(list[n].name, sizeof list[n].name, "none");
    tb_copy(list[n].label, sizeof list[n].label, "None");
    n++;
    a->vst.nsources = n;
    return &a->vst;
}

static int popup_count(tb_uiapp *a)
{
    switch (a->popup) {
    case TB_POP_MIC: return tbui_view_state(a)->nsources;
    case TB_POP_APPS: return a->st.napps + 1;
    case TB_POP_FORMATS:
    case TB_POP_CONVERT: return a->st.nformats;
    case TB_POP_LANGUAGE: return tb_lang_count();
    case TB_POP_HELP: return HELP_MAX + 1;
    case TB_POP_SHARE: return 4;
    case TB_POP_SHARED: return a->share_page[0] ? 3 : 2;
    case TB_POP_NONE:
    case TB_POP_CONFIRM_DELETE:
    case TB_POP_CONFIRM_TRANSCRIBE:
    default: return 0;
    }
}

static void popup_open(tb_uiapp *a, enum tb_popup_kind kind)
{
    a->popup = kind;
    a->popup_sel = 0;
    if (kind == TB_POP_MIC) {
        const tb_ui_state *v = tbui_view_state(a);
        for (int i = 0; i < v->nsources; i++)
            if (tb_streq(v->sources[i].name, a->st.mic_source)) a->popup_sel = i;
    } else if (kind == TB_POP_FORMATS) {
        for (int i = 0; i < a->st.nformats; i++)
            if (tb_streq(a->st.formats[i], a->st.format)) a->popup_sel = i;
    } else if (kind == TB_POP_LANGUAGE) {
        for (int i = 0; i < tb_lang_count(); i++)
            if (tb_streq(tb_lang_code(i), a->st.language)) a->popup_sel = i;
    }
    a->need_frame = true;
}

static void popup_close(tb_uiapp *a)
{
    a->popup = TB_POP_NONE;
    if (a->select_next[0]) tbui_scan_soon(a);
    a->need_frame = true;
}

static void popup_activate(tb_uiapp *a, int i)
{
    if (i < 0 || i >= popup_count(a)) return;
    switch (a->popup) {
    case TB_POP_MIC: {
        const tb_ui_state *v = tbui_view_state(a);
        char name[256];
        tb_copy(name, sizeof name, v->sources[i].name);
        char label[160];
        tb_copy(label, sizeof label, v->sources[i].label[0] ? v->sources[i].label : name);
        tb_copy(a->st.mic_source, sizeof a->st.mic_source, name);
        tbui_hold(a, "mic.source");
        if (tbui_send(a, "set mic.source %s", name)) tbui_sayf(a, false, "Microphone: %s", label);
        popup_close(a);
        break;
    }
    case TB_POP_APPS:
        if (i == 0) {
            flag_toggle(a, "call.auto", &a->st.call_auto);
        } else {
            const tb_ui_app *app = &a->st.apps[i - 1];
            if (a->st.call_auto && app->on_mic && !app->pinned) tbui_say(a, "In the call because it uses the microphone.", false);
            else tbui_send(a, "%s %s", app->pinned ? "unpin" : "pin", app->id);
        }
        break;
    case TB_POP_FORMATS:
        tb_copy(a->st.format, sizeof a->st.format, a->st.formats[i]);
        tbui_hold(a, "format");
        tbui_send(a, "set format %s", a->st.formats[i]);
        popup_close(a);
        break;
    case TB_POP_CONVERT: {
        char fmt[8];
        tb_copy(fmt, sizeof fmt, a->st.formats[i]);
        popup_close(a);
        tbui_convert(a, fmt);
        break;
    }
    case TB_POP_SHARE: {
        static const unsigned KINDS[4] = {TB_SHARE_HTML, TB_SHARE_VIDEO, TB_SHARE_SUBS, 0};
        char path[TB_PATH];
        tb_copy(path, sizeof path, a->act_path);
        popup_close(a);
        tbui_share(a, path, KINDS[i]);
        break;
    }
    case TB_POP_SHARED: {
        int what = a->share_page[0] ? i : i + 1; /* 0 the page, 1 the folder, 2 the path */
        popup_close(a);
        if (what == 0) tbui_share_open(a);
        else if (what == 1) tbui_share_folder(a);
        else tbui_share_copy_path(a);
        break;
    }
    case TB_POP_LANGUAGE:
        tb_copy(a->st.language, sizeof a->st.language, tb_lang_code(i));
        tbui_hold(a, "transcribe.language");
        tbui_send(a, "set transcribe.language %s", tb_lang_code(i));
        popup_close(a);
        break;
    case TB_POP_NONE:
    case TB_POP_HELP:
    case TB_POP_CONFIRM_DELETE:
    case TB_POP_CONFIRM_TRANSCRIBE:
    default:
        break;
    }
}

static void popup_key(tb_uiapp *a, const tb_event *ev)
{
    if (a->popup == TB_POP_SHARED && tbui_clock() < a->popup_ignore_until) return;
    int n = popup_count(a);
    int page = 8;
    if (a->popup == TB_POP_CONFIRM_DELETE) {
        bool yes = ev->key == TB_K_DELETE || ev->key == TB_K_ENTER || (ev->key == TB_K_CHAR && ev->cp == 'y');
        popup_close(a);
        if (yes) tbui_delete(a, a->act_path);
        return;
    }
    if (a->popup == TB_POP_CONFIRM_TRANSCRIBE) {
        bool yes = ev->key == TB_K_ENTER || (ev->key == TB_K_CHAR && !(ev->mods & TB_MOD_CTRL) && (ev->cp == 'y' || ev->cp == 't'));
        popup_close(a);
        if (yes) tbui_transcribe_path(a, a->act_path);
        return;
    }
    if (ev->key == TB_K_ESC || (ev->key == TB_K_CHAR && !(ev->mods & TB_MOD_CTRL) && (ev->cp == 'q' || (a->popup == TB_POP_HELP && ev->cp == '?')))) {
        popup_close(a);
    } else if (ev->key == TB_K_UP || (ev->key == TB_K_CHAR && ev->cp == 'k')) {
        if (a->popup_sel > 0) a->popup_sel--;
    } else if (ev->key == TB_K_DOWN || (ev->key == TB_K_CHAR && ev->cp == 'j')) {
        if (a->popup_sel + 1 < n) a->popup_sel++;
    } else if (ev->key == TB_K_HOME) {
        a->popup_sel = 0;
    } else if (ev->key == TB_K_END) {
        a->popup_sel = n > 0 ? n - 1 : 0;
    } else if (ev->key == TB_K_PGUP) {
        a->popup_sel = a->popup_sel > page ? a->popup_sel - page : 0;
    } else if (ev->key == TB_K_PGDN) {
        a->popup_sel = a->popup_sel + page < n ? a->popup_sel + page : (n > 0 ? n - 1 : 0);
    } else if (ev->key == TB_K_ENTER || (ev->key == TB_K_CHAR && ev->cp == ' ')) {
        if (a->popup == TB_POP_HELP) popup_close(a);
        else popup_activate(a, a->popup_sel);
    }
    a->need_frame = true;
}

/* ---------------------------------------------------------------- inline fields */

static int edit_limit(enum tb_edit_kind k)
{
    switch (k) {
    case TB_E_NAME: return 100;
    case TB_E_RENAME: return 120;
    case TB_E_SPEAKER: return 80;
    case TB_E_FOLDER: return TB_EDIT_CAP - 8;
    case TB_E_NONE:
    default: return 0;
    }
}

static void edit_open(tb_uiapp *a, enum tb_edit_kind kind, const char *initial)
{
    a->edit = kind;
    tb_copy(a->edit_text, sizeof a->edit_text, initial);
    a->edit_cursor = (int)strlen(a->edit_text);
    a->need_frame = true;
}

static void edit_close(tb_uiapp *a)
{
    a->edit = TB_E_NONE;
    if (a->select_next[0]) tbui_scan_soon(a); /* what was held back while the field was open */
    a->need_frame = true;
}

static int char_start(const char *s, int at) /* the start of the character that ends before `at` */
{
    do at--;
    while (at > 0 && ((unsigned char)s[at] & 0xC0) == 0x80);
    return at < 0 ? 0 : at;
}

static int char_end(const char *s, int at)
{
    int len = (int)strlen(s);
    if (at >= len) return len;
    do at++;
    while (at < len && ((unsigned char)s[at] & 0xC0) == 0x80);
    return at;
}

static void edit_cut(tb_uiapp *a, int from, int to)
{
    if (from >= to) return;
    memmove(a->edit_text + from, a->edit_text + to, strlen(a->edit_text + to) + 1);
    a->edit_cursor = from;
}

/* Tab in the folder field: the longest common start of the folders that begin like what is typed */
static void complete_folder(tb_uiapp *a)
{
    char text[TB_EDIT_CAP], dir[TB_PATH], prefix[256], best[256] = "";
    tb_copy(text, sizeof text, a->edit_text);
    if (text[0] == '~' && (text[1] == '/' || text[1] == '\0')) {
        char t2[TB_EDIT_CAP];
        tb_buf b;
        tb_buf_init(&b, t2, sizeof t2);
        tb_buf_add(&b, a->home);
        tb_buf_add(&b, text + 1);
        tb_copy(text, sizeof text, t2);
    }
    char *slash = strrchr(text, '/');
    if (!slash) return;
    tb_copy(prefix, sizeof prefix, slash + 1);
    *slash = '\0';
    tb_copy(dir, sizeof dir, text[0] ? text : "/");
    DIR *d = opendir(dir);
    if (!d) return;
    int matches = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.' && prefix[0] != '.') continue;
        if (strncmp(e->d_name, prefix, strlen(prefix)) != 0) continue;
        char full[TB_PATH + 300];
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        struct stat sb;
        if (stat(full, &sb) != 0 || !S_ISDIR(sb.st_mode)) continue;
        if (matches == 0) {
            tb_copy(best, sizeof best, e->d_name);
        } else {
            size_t k = 0;
            while (best[k] && best[k] == e->d_name[k]) k++;
            best[k] = '\0';
        }
        matches++;
    }
    closedir(d);
    if (matches == 0) return;
    char out[TB_EDIT_CAP];
    tb_buf b;
    tb_buf_init(&b, out, sizeof out);
    tb_buf_addf(&b, "%s/%s%s", tb_streq(dir, "/") ? "" : dir, best, matches == 1 ? "/" : "");
    if (b.overflow) return;
    tb_copy(a->edit_text, sizeof a->edit_text, out);
    a->edit_cursor = (int)strlen(a->edit_text);
}

static void rename_open(tb_uiapp *a)
{
    const tb_rec *r = tbui_current(a);
    if (!r) return;
    tb_copy(a->act_path, sizeof a->act_path, r->path);
    edit_open(a, TB_E_RENAME, r->name);
}

/* t: write the selected recording down. One that has a transcript already asks first (the new one replaces the
 * text and the names given to the voices); on the row of the recording being made it only arranges for that one */
static void transcribe_key(tb_uiapp *a)
{
    if (tbui_live_selected(a)) {
        tbui_transcribe_live(a);
        return;
    }
    const tb_rec *r = tbui_current(a);
    if (!r) return;
    if (r->transcript[0] && !tb_kid_running(KID_SCRIBE)) {
        tb_copy(a->act_path, sizeof a->act_path, r->path);
        popup_open(a, TB_POP_CONFIRM_TRANSCRIBE);
        return;
    }
    tbui_transcribe(a);
}

static void delete_open(tb_uiapp *a)
{
    const tb_rec *r = tbui_current(a);
    if (!r) return;
    tb_copy(a->act_path, sizeof a->act_path, r->path);
    popup_open(a, TB_POP_CONFIRM_DELETE);
}

static void share_open(tb_uiapp *a)
{
    const tb_rec *r = tbui_current(a);
    if (!r) return;
    if (tb_kid_running(KID_SHARE)) { /* S again: stop it (TERM; the child removes its half-made files) */
        a->share_stopping = true;
        tb_kid_term(KID_SHARE);
        tbui_say(a, "Stopping the share files...", false);
        return;
    }
    tb_copy(a->act_path, sizeof a->act_path, r->path);
    popup_open(a, TB_POP_SHARE);
}

static void speaker_open(tb_uiapp *a, int index)
{
    if (tbui_live_wait(a)) return;
    if (!a->have_tr || index < 0 || index >= a->tr.nspeakers) return;
    const tb_speaker *sp = &a->tr.speakers[index];
    if (!tbui_current(a)) return;
    tb_copy(a->act_path, sizeof a->act_path, tbui_current(a)->path);
    tb_copy(a->speaker_for, sizeof a->speaker_for, sp->id);
    edit_open(a, TB_E_SPEAKER, sp->name);
}

/* the name with its spaces tidied: "  a   b " is "a b" */
static void tidy_words(const char *in, char *out, size_t n)
{
    size_t o = 0;
    bool gap = false;
    for (; *in && o + 1 < n; in++) {
        if ((unsigned char)*in <= ' ') {
            gap = o > 0;
            continue;
        }
        if (gap && o + 2 < n) out[o++] = ' ';
        gap = false;
        out[o++] = *in;
    }
    out[o] = '\0';
}

static void edit_commit(tb_uiapp *a)
{
    enum tb_edit_kind kind = a->edit;
    char text[TB_EDIT_CAP];
    tb_copy(text, sizeof text, a->edit_text);
    edit_close(a);
    switch (kind) {
    case TB_E_NAME:
        tidy_words(text, a->name, sizeof a->name);
        if (a->name[0]) tbui_sayf(a, false, "Name for the next recording: %s (r records)", a->name);
        break;
    case TB_E_RENAME:
        tbui_rename(a, a->act_path, text);
        break;
    case TB_E_FOLDER: {
        char path[TB_EDIT_CAP + TB_PATH];
        if (text[0] == '~' && (text[1] == '/' || text[1] == '\0')) snprintf(path, sizeof path, "%s%s", a->home, text + 1);
        else tb_copy(path, sizeof path, text);
        if (path[0] != '/') {
            tbui_say(a, "The folder is a full path (it starts with / or ~/).", true);
        } else if (tbui_send(a, "set folder %s", path)) {
            tbui_sayf(a, false, "Saving to %s from now on", path);
        }
        break;
    }
    case TB_E_SPEAKER: {
        char name[96];
        tidy_words(text, name, sizeof name);
        if (!name[0]) break;
        bool voice = false;
        for (int i = 0; a->have_tr && tb_streq(a->sel_path, a->act_path) && i < a->tr.nspeakers; i++)
            if (tb_streq(a->tr.speakers[i].id, a->speaker_for) && a->tr.speakers[i].voice) voice = true;
        if (voice) { /* a voice can be remembered: the next recordings then know it by this name */
            tb_copy(a->ask_name, sizeof a->ask_name, name);
            tb_copy(a->ask_path, sizeof a->ask_path, a->act_path);
            a->ask_remember = true;
            tbui_sayf(a, false, "Remember this voice as %s for the next recordings? y / n (Esc cancels)", name);
            a->msg_until = a->now + 3600.0;
        } else {
            tbui_speaker_rename(a, a->act_path, a->speaker_for, name, false);
        }
        break;
    }
    case TB_E_NONE:
    default:
        break;
    }
}

static void edit_key(tb_uiapp *a, const tb_event *ev)
{
    char *t = a->edit_text;
    int len = (int)strlen(t);
    a->need_frame = true;
    if (ev->key == TB_K_ESC) {
        edit_close(a);
    } else if (ev->key == TB_K_ENTER) {
        edit_commit(a);
    } else if (ev->key == TB_K_LEFT) {
        a->edit_cursor = char_start(t, a->edit_cursor);
    } else if (ev->key == TB_K_RIGHT) {
        a->edit_cursor = char_end(t, a->edit_cursor);
    } else if (ev->key == TB_K_HOME) {
        a->edit_cursor = 0;
    } else if (ev->key == TB_K_END) {
        a->edit_cursor = len;
    } else if (ev->key == TB_K_BACKSPACE) {
        edit_cut(a, char_start(t, a->edit_cursor), a->edit_cursor);
    } else if (ev->key == TB_K_DELETE) {
        edit_cut(a, a->edit_cursor, char_end(t, a->edit_cursor));
    } else if (ev->key == TB_K_TAB) {
        if (a->edit == TB_E_FOLDER) complete_folder(a);
    } else if (ev->key == TB_K_CHAR && (ev->mods & TB_MOD_CTRL)) {
        if (ev->cp == 'a') a->edit_cursor = 0;
        else if (ev->cp == 'e') a->edit_cursor = len;
        else if (ev->cp == 'u') edit_cut(a, 0, a->edit_cursor);
        else if (ev->cp == 'k') edit_cut(a, a->edit_cursor, len);
        else if (ev->cp == 'w') {
            int at = a->edit_cursor;
            while (at > 0 && t[at - 1] == ' ') at--;
            while (at > 0 && t[at - 1] != ' ') at--;
            edit_cut(a, at, a->edit_cursor);
        }
    } else if (ev->key == TB_K_CHAR && !(ev->mods & TB_MOD_ALT) && ev->cp >= 32) {
        size_t add = strlen(ev->utf8);
        if (add == 0 || len + (int)add > edit_limit(a->edit)) return;
        memmove(t + a->edit_cursor + add, t + a->edit_cursor, (size_t)(len - a->edit_cursor) + 1);
        memcpy(t + a->edit_cursor, ev->utf8, add);
        a->edit_cursor += (int)add;
    }
}

/* ---------------------------------------------------------------- focus and selection */

void tbui_set_tab(tb_uiapp *a, int tab)
{
    a->tab = tab < 0 ? 0 : tab > 3 ? 3 : tab;
    a->focus = a->tab == 0 ? TB_FOCUS_DECK : a->tab == 1 ? TB_FOCUS_STRIP : a->tab == 2 ? TB_FOCUS_LIST : TB_FOCUS_TRANSCRIPT;
    a->need_frame = true;
}

/* Tab goes round: the deck, the four strips, the recordings, the transcript */
static void focus_cycle(tb_uiapp *a, int dir)
{
    int pos = a->focus == TB_FOCUS_DECK ? 0 : a->focus == TB_FOCUS_STRIP ? 1 + a->strip : a->focus == TB_FOCUS_LIST ? 5 : 6;
    pos = (pos + dir + 7) % 7;
    if (pos == 0) a->focus = TB_FOCUS_DECK;
    else if (pos <= 4) {
        a->focus = TB_FOCUS_STRIP;
        a->strip = pos - 1;
    } else a->focus = pos == 5 ? TB_FOCUS_LIST : TB_FOCUS_TRANSCRIPT;
    if (a->layout.tabs) /* the tab that shows the focused thing */
        a->tab = a->focus == TB_FOCUS_DECK ? 0 : a->focus == TB_FOCUS_STRIP ? 1 : a->focus == TB_FOCUS_LIST ? 2 : 3;
    a->need_frame = true;
}

static void list_move(tb_uiapp *a, int by)
{
    if (a->recs.n <= 0) return;
    /* the recording being made has the row above the newest (its live transcript): Up gets there, Down leaves it */
    int idx = a->view.sel + by;
    if (tbui_live_selected(a)) { /* the row is above index 0 */
        if (by <= 0) return;
        tbui_select(a, by - 1 >= a->recs.n ? a->recs.n - 1 : by - 1);
        return;
    }
    if (idx < 0 && a->view.sel == 0 && tbui_live_row(a)) {
        tbui_select_live(a);
        return;
    }
    tbui_select(a, idx < 0 ? 0 : idx >= a->recs.n ? a->recs.n - 1 : idx);
}

static void line_move(tb_uiapp *a, int by)
{
    if (!a->have_tr || a->tr.nlines == 0) return;
    int idx = a->tr_sel < 0 ? (by > 0 ? 0 : (int)a->tr.nlines - 1) : a->tr_sel + by;
    a->tr_sel = idx < 0 ? 0 : idx >= (int)a->tr.nlines ? (int)a->tr.nlines - 1 : idx;
    a->need_frame = true;
}

static void speaker_of_cursor(tb_uiapp *a)
{
    if (tbui_live_wait(a)) return;
    if (!a->have_tr || a->tr.nspeakers == 0) {
        tbui_say(a, "There is no transcript with speakers here.", false);
        return;
    }
    int sp = 0;
    if (a->tr_sel >= 0 && (size_t)a->tr_sel < a->tr.nlines) sp = a->tr.lines[a->tr_sel].speaker;
    speaker_open(a, sp);
}

/* ---------------------------------------------------------------- keys */

static void key_arrows(tb_uiapp *a, const tb_event *ev)
{
    bool shift = (ev->mods & TB_MOD_SHIFT) != 0;
    bool strips = a->focus == TB_FOCUS_STRIP, tr = a->focus == TB_FOCUS_TRANSCRIPT;
    if (ev->key == TB_K_LEFT || ev->key == TB_K_RIGHT) {
        float sign = ev->key == TB_K_RIGHT ? 1.0f : -1.0f;
        if (strips) fader_step(a, a->strip, sign * (shift ? 3.0f : 0.5f));
        else if (!tr) tbui_seek_by(a, (double)sign * 5.0);
    } else if (ev->key == TB_K_UP || ev->key == TB_K_DOWN) {
        int by = ev->key == TB_K_DOWN ? 1 : -1;
        if (tr) line_move(a, by);
        else if (!strips) list_move(a, by);
    } else if (ev->key == TB_K_HOME || ev->key == TB_K_END || ev->key == TB_K_PGUP || ev->key == TB_K_PGDN) {
        int by = ev->key == TB_K_HOME ? -100000 : ev->key == TB_K_END ? 100000 : ev->key == TB_K_PGUP ? -10 : 10;
        if (tr) {
            line_move(a, by);
        } else if (!strips) {
            list_move(a, by);
        }
    }
}

static void key_char(tb_uiapp *a, const tb_event *ev)
{
    if (ev->mods & TB_MOD_CTRL) {
        if (ev->cp == 'r') record_toggle(a);
        else if (ev->cp == 'q' || ev->cp == 'c') a->quit = true;
        else if (ev->cp == 'l') a->term.full = true;
        return;
    }
    if (ev->mods & TB_MOD_ALT) return;
    switch (ev->cp) {
    case 'q': a->quit = true; break;
    case 'r': record_toggle(a); break;
    case 'p': pause_toggle(a); break;
    case 'n': edit_open(a, TB_E_NAME, a->name); break;
    case 'f': format_cycle(a); break;
    case 's':
        if (idle_only(a)) flag_toggle(a, "stems", &a->st.stems);
        break;
    case 'F':
        if (idle_only(a)) edit_open(a, TB_E_FOLDER, a->st.folder);
        break;
    case 'o': tbui_open_folder(a); break;
    case 'm': mute_toggle(a, a->strip); break;
    case 'l': flag_toggle(a, "limiter", &a->st.limiter); break;
    case 'M': popup_open(a, TB_POP_MIC); break;
    case 'a': popup_open(a, TB_POP_APPS); break;
    case '0': fader_set(a, a->strip, 0.0f); break;
    case 'R':
        rename_open(a);
        break;
    case 'c':
        if (tbui_current(a)) popup_open(a, TB_POP_CONVERT);
        break;
    case 'S': share_open(a); break;
    case 'L': tbui_listen_cycle(a); break;
    case 't': transcribe_key(a); break;
    case 'x': tbui_transcribe_stop(a); break;
    case 'y': tbui_transcript_copy(a); break;
    case 'O': tbui_transcript_open(a); break;
    case 'T': flag_toggle(a, "transcribe", &a->st.transcribe); break;
    case 'g': popup_open(a, TB_POP_LANGUAGE); break;
    case 'N': speaker_of_cursor(a); break;
    case '?': popup_open(a, TB_POP_HELP); break;
    case ' ': tbui_play_toggle(a); break;
    case '1': case '2': case '3': case '4': tbui_set_tab(a, (int)ev->cp - '1'); break;
    default: break;
    }
}

static void key_global(tb_uiapp *a, const tb_event *ev)
{
    if (ev->key == TB_K_ESC) {
        a->quit = true; /* a recording goes on without the window */
    } else if (ev->key == TB_K_TAB) {
        focus_cycle(a, 1);
    } else if (ev->key == TB_K_BACKTAB) {
        focus_cycle(a, -1);
    } else if (ev->key == TB_K_ENTER) {
        if (a->focus == TB_FOCUS_TRANSCRIPT) tbui_play_line(a, a->tr_sel < 0 ? 0 : a->tr_sel);
        else if (a->focus != TB_FOCUS_STRIP) tbui_play_toggle(a);
    } else if (ev->key == TB_K_DELETE) {
        delete_open(a);
    } else if (ev->key == TB_K_F1) {
        popup_open(a, TB_POP_HELP);
    } else if (ev->key == (enum tb_key)(TB_K_F1 + 1)) {
        rename_open(a);
    } else if (ev->key == TB_K_CHAR) {
        key_char(a, ev);
    } else {
        key_arrows(a, ev);
    }
}

void tbui_on_key(tb_uiapp *a, const tb_event *ev)
{
    a->need_frame = true;
    if (ev->key == TB_K_CHAR && (ev->mods & TB_MOD_CTRL) && ev->cp == 'c') { /* whatever is open: this always leaves */
        a->quit = true;
        return;
    }
    if (a->ask_remember) {
        bool yes = ev->key == TB_K_CHAR && ev->cp == 'y', no = ev->key == TB_K_CHAR && ev->cp == 'n';
        bool cancel = ev->key == TB_K_ESC || (ev->key == TB_K_CHAR && !(ev->mods & TB_MOD_CTRL) && ev->cp == 'q');
        if (yes || no || cancel) {
            a->ask_remember = false;
            a->msg_until = 0.0;
            if (!cancel) tbui_speaker_rename(a, a->ask_path, a->speaker_for, a->ask_name, yes);
        }
        return;
    }
    if (a->edit != TB_E_NONE) edit_key(a, ev);
    else if (a->popup != TB_POP_NONE) popup_key(a, ev);
    else key_global(a, ev);
}

/* ---------------------------------------------------------------- mouse */

static void click_button(tb_uiapp *a, int idx)
{
    a->focus = TB_FOCUS_DECK;
    if (idx == 0) {
        record_toggle(a); /* records, or stops */
    } else if (idx == 7) {
        popup_open(a, TB_POP_MIC);
    } else if (idx == 1) {
        pause_toggle(a);
    } else if (idx == 2) {
        if (a->st.state != TB_IDLE) tbui_send(a, "stop");
    } else if (idx == 3) {
        if (idle_only(a)) popup_open(a, TB_POP_FORMATS);
    } else if (idx == 4) {
        if (idle_only(a)) flag_toggle(a, "stems", &a->st.stems);
    } else if (idx == 5) {
        a->focus = TB_FOCUS_STRIP;
        a->strip = TB_STRIP_OUT;
        flag_toggle(a, "limiter", &a->st.limiter);
    } else if (idx >= 10 && idx < 10 + TB_STRIPS) {
        a->bal[idx - 10].clip = false;
    }
}

static void mouse_press(tb_uiapp *a, const tb_event *ev)
{
    tb_hit hit;
    bool found = tb_hits_find(&a->hits, ev->x, ev->y, &hit);
    if (a->popup != TB_POP_NONE) {
        if (found && hit.kind == TB_H_POPUP_ITEM) {
            a->popup_sel = hit.index;
            popup_activate(a, hit.index);
        } else if (a->popup == TB_POP_CONFIRM_DELETE || !found || hit.kind == TB_H_NONE) {
            popup_close(a);
        }
        return;
    }
    if (a->edit != TB_E_NONE) edit_close(a);
    if (!found) return;
    switch (hit.kind) {
    case TB_H_BUTTON: click_button(a, hit.index); break;
    case TB_H_FADER:
        a->focus = TB_FOCUS_STRIP;
        a->strip = hit.index;
        a->drag_strip = hit.index;
        a->drag_r = hit.r;
        fader_from_x(a, hit.index, hit.r, ev->x);
        break;
    case TB_H_MUTE:
        a->focus = TB_FOCUS_STRIP;
        a->strip = hit.index;
        mute_toggle(a, hit.index);
        break;
    case TB_H_REC_ROW: {
        a->focus = TB_FOCUS_LIST;
        if (hit.index < 0) { /* the row of the recording being made */
            tbui_select_live(a);
            a->click_path[0] = '\0';
            break;
        }
        tbui_select(a, hit.index);
        const tb_rec *cur = tbui_current(a);
        /* the same recording, not the same row: a rescan between the clicks may have shifted the list */
        bool twice = cur && a->click_path[0] && tb_streq(a->click_path, cur->path) && a->now - a->click_at < 0.4;
        tb_copy(a->click_path, sizeof a->click_path, cur ? cur->path : "");
        a->click_at = a->now;
        if (twice) tbui_play_toggle(a);
        break;
    }
    case TB_H_WAVE: {
        int span = hit.r.w > 1 ? hit.r.w - 1 : 1;
        a->focus = TB_FOCUS_LIST;
        tbui_seek_fraction(a, (double)(ev->x - hit.r.x) / (double)span);
        break;
    }
    case TB_H_SPEAKER:
        a->focus = TB_FOCUS_TRANSCRIPT;
        speaker_open(a, hit.index);
        break;
    case TB_H_TLINE:
        a->focus = TB_FOCUS_TRANSCRIPT;
        a->tr_sel = hit.index;
        tbui_play_line(a, hit.index);
        break;
    case TB_H_TAB: tbui_set_tab(a, hit.index); break;
    case TB_H_NONE:
    case TB_H_POPUP_ITEM:
    default: break;
    }
    a->need_frame = true;
}

static void mouse_wheel(tb_uiapp *a, const tb_event *ev)
{
    int dir = ev->mouse == TB_M_WHEEL_UP ? -1 : 1;
    if (a->popup != TB_POP_NONE) {
        int n = popup_count(a), sel = a->popup_sel + dir;
        a->popup_sel = sel < 0 ? 0 : sel >= n ? (n > 0 ? n - 1 : 0) : sel;
        a->need_frame = true;
        return;
    }
    tb_hit hit;
    if (!tb_hits_find(&a->hits, ev->x, ev->y, &hit)) return;
    if (hit.kind == TB_H_FADER || hit.kind == TB_H_MUTE) {
        a->focus = TB_FOCUS_STRIP;
        fader_step(a, hit.index, -(float)dir); /* up is louder: 1 dB a notch */
    } else if (hit.kind == TB_H_REC_ROW || hit.kind == TB_H_WAVE) {
        list_move(a, dir);
    } else if (hit.kind == TB_H_TLINE || hit.kind == TB_H_SPEAKER) {
        line_move(a, dir * 3);
    }
}

void tbui_on_mouse(tb_uiapp *a, const tb_event *ev)
{
    a->need_frame = true;
    if (ev->mouse == TB_M_PRESS) {
        if (ev->button == 0) mouse_press(a, ev);
    } else if (ev->mouse == TB_M_DRAG) {
        if (a->drag_strip >= 0) fader_from_x(a, a->drag_strip, a->drag_r, ev->x);
    } else if (ev->mouse == TB_M_RELEASE) {
        a->drag_strip = -1;
    } else {
        mouse_wheel(a, ev);
    }
}
