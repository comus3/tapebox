#include "status.h"

#include <stdio.h>
#include <string.h>

const char *tb_state_name(enum tb_state s)
{
    switch (s) {
    case TB_RECORDING:
        return "recording";
    case TB_PAUSED:
        return "paused";
    case TB_IDLE:
    default:
        return "idle";
    }
}

static void key_str(tb_buf *b, const char *key, const char *value)
{
    tb_buf_addf(b, "\"%s\":", key);
    tb_buf_json(b, value);
}

void tb_status_json(const tb_status *st, const char *kind, const char *what, bool ok, const char *msg, tb_buf *b)
{
    const tb_settings *s = st->set;
    const tb_plan *p = st->plan;
    tb_buf_add(b, "{");
    key_str(b, kind, what);
    tb_buf_addf(b, ",\"ok\":%s,", ok ? "true" : "false");
    key_str(b, "msg", msg ? msg : "");
    tb_buf_add(b, ",");
    key_str(b, "version", st->version);
    tb_buf_addf(b, ",\"pid\":%ld,", st->pid);
    key_str(b, "state", tb_state_name(st->state));
    tb_buf_add(b, ",");
    key_str(b, "file", st->file);
    tb_buf_add(b, ",");
    key_str(b, "last", st->last);
    tb_buf_addf(b, ",\"seconds\":%.2f,\"rate\":%d,\"dropped\":%llu,", st->seconds, st->rate, (unsigned long long)st->dropped);
    key_str(b, "error", st->error);
    tb_buf_addf(b, ",\"listening\":%s,", st->listening ? "true" : "false");
    key_str(b, "format", tb_format_name(s->format));
    tb_buf_add(b, ",\"formats\":[");
    bool first = true;
    for (int f = 0; f < TB_FMT_COUNT; f++) {
        if (!st->format_ok[f]) continue;
        if (!first) tb_buf_add(b, ",");
        tb_buf_json(b, tb_format_name((enum tb_format)f));
        first = false;
    }
    tb_buf_addf(b, "],\"stems\":%s,", s->stems ? "true" : "false");
    key_str(b, "folder", s->folder);
    tb_buf_addf(b, ",\"limiter\":%s,\"master\":%.1f", s->limiter ? "true" : "false", (double)s->master_db);
    tb_buf_addf(b, ",\"transcribe\":%s,", s->transcribe ? "true" : "false");
    key_str(b, "language", s->language);
    for (int ch = 0; ch < TB_NCH; ch++) {
        tb_buf_addf(b, ",\"%s\":{\"volume\":%.1f,\"mute\":%s,\"feeding\":%d", tb_channel_name(ch), (double)s->volume_db[ch],
                    s->mute[ch] ? "true" : "false", p->feeding[ch]);
        if (ch == TB_CH_MIC) {
            tb_buf_add(b, ",");
            key_str(b, "source", s->mic_source);
            tb_buf_add(b, ",");
            key_str(b, "name", p->mic_name);
            tb_buf_add(b, ",");
            key_str(b, "label", p->mic_label);
            tb_buf_addf(b, ",\"present\":%s", p->mic_present ? "true" : "false");
        }
        if (ch == TB_CH_CALL) tb_buf_addf(b, ",\"auto\":%s", s->call_auto ? "true" : "false");
        tb_buf_add(b, "}");
    }
    tb_buf_add(b, ",\"sources\":[");
    for (int i = 0; i < p->nsources; i++) {
        tb_buf_add(b, i ? ",{" : "{");
        key_str(b, "name", p->sources[i].name);
        tb_buf_add(b, ",");
        key_str(b, "label", p->sources[i].label);
        tb_buf_addf(b, ",\"default\":%s}", p->sources[i].is_default ? "true" : "false");
    }
    tb_buf_add(b, "],\"apps\":[");
    for (int i = 0; i < p->napps; i++) {
        const tb_app *a = &p->apps[i];
        tb_buf_add(b, i ? ",{" : "{");
        key_str(b, "id", a->id);
        tb_buf_add(b, ",");
        key_str(b, "label", a->label);
        tb_buf_add(b, ",");
        key_str(b, "channel", tb_channel_name(a->channel));
        tb_buf_addf(b, ",\"on_mic\":%s,\"pinned\":%s,\"streams\":%d}", a->on_mic ? "true" : "false",
                    a->pinned ? "true" : "false", a->streams);
    }
    tb_buf_add(b, "]}");
}

void tb_status_text(const tb_status *st, tb_buf *b)
{
    const tb_settings *s = st->set;
    const tb_plan *p = st->plan;
    char clock[16];
    tb_clock(st->seconds, clock, sizeof clock);
    if (st->state == TB_IDLE)
        tb_buf_add(b, "state: idle\n");
    else
        tb_buf_addf(b, "state: %s, %s\nfile: %s\n", tb_state_name(st->state), clock, st->file);
    if (st->last[0]) tb_buf_addf(b, "last: %s\n", st->last);
    if (st->error[0]) tb_buf_addf(b, "error: %s\n", st->error);
    if (st->dropped) tb_buf_addf(b, "lost: %.2f s (the disk did not follow)\n", (double)st->dropped / (st->rate > 0 ? st->rate : 48000));
    for (int ch = 0; ch < TB_NCH; ch++) {
        char vol[24];
        if (s->volume_db[ch] <= TB_VOL_MIN)
            snprintf(vol, sizeof vol, "off");
        else
            snprintf(vol, sizeof vol, "%+.1f dB", (double)s->volume_db[ch]);
        tb_buf_addf(b, "%-13s %s%s", tb_channel_title(ch), vol, s->mute[ch] ? ", muted" : "");
        if (ch == TB_CH_MIC) {
            if (!p->mic_name[0])
                tb_buf_add(b, ": no microphone");
            else
                tb_buf_addf(b, ": %s%s", p->mic_label, p->mic_present ? "" : " (not there)");
        } else {
            bool any = false;
            for (int i = 0; i < p->napps; i++) {
                if (p->apps[i].channel != ch || p->apps[i].streams == 0) continue;
                tb_buf_addf(b, "%s%s", any ? ", " : ": ", p->apps[i].label);
                any = true;
            }
            if (!any) tb_buf_add(b, ch == TB_CH_CALL ? ": no call" : ": nothing plays");
        }
        tb_buf_add(b, "\n");
    }
    tb_buf_addf(b, "%-13s %+.1f dB, limiter %s\n", "Recording", (double)s->master_db, s->limiter ? "on" : "off");
    tb_buf_addf(b, "format: %s%s, folder: %s\n", tb_format_name(s->format), s->stems ? " + one file per channel" : "", s->folder);
}

void tb_levels_json(const tb_levels *lv, tb_buf *b)
{
    tb_buf_addf(b, "{\"ev\":\"lv\",\"t\":%.2f", lv->seconds);
    for (int ch = 0; ch < TB_NCH; ch++)
        tb_buf_addf(b, ",\"%s\":[%.1f,%.1f]", tb_channel_name(ch), (double)tb_gain_to_db(lv->in[ch][0]),
                    (double)tb_gain_to_db(lv->in[ch][1]));
    tb_buf_addf(b, ",\"out\":[%.1f,%.1f],\"gr\":%.1f}", (double)tb_gain_to_db(lv->out[0]), (double)tb_gain_to_db(lv->out[1]),
                (double)tb_gain_to_db(lv->reduction));
}
