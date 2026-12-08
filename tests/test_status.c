#include <stdio.h>
#include <string.h>

#include "check.h"
#include "status.h"

int main(void)
{
    tb_settings s;
    tb_settings_defaults(&s, "/home/u", NULL, NULL);
    s.volume_db[TB_CH_CALL] = -6.0f;
    static tb_plan p;
    tb_copy(p.mic_name, sizeof p.mic_name, "voicefx_mic");
    tb_copy(p.mic_label, sizeof p.mic_label, "Voice FX \"Mic\"");
    p.mic_present = true;
    p.feeding[TB_CH_MIC] = 1;
    p.feeding[TB_CH_CALL] = 1;
    p.nsources = 2;
    tb_copy(p.sources[0].name, sizeof p.sources[0].name, "voicefx_mic");
    tb_copy(p.sources[0].label, sizeof p.sources[0].label, "Voice FX Mic");
    p.sources[0].is_default = true;
    tb_copy(p.sources[1].name, sizeof p.sources[1].name, "alsa_input.usb");
    tb_copy(p.sources[1].label, sizeof p.sources[1].label, "USB microphone");
    p.napps = 3;
    p.apps[0] = (tb_app){.id = "electron", .label = "Vesktop", .channel = TB_CH_CALL, .on_mic = true, .streams = 1};
    p.apps[1] = (tb_app){.id = "spotify", .label = "Spotify", .channel = TB_CH_OTHER, .streams = 2};
    p.apps[2] = (tb_app){.id = "gone", .label = "gone", .channel = TB_CH_CALL, .pinned = true, .streams = 0};
    tb_status st = {.version = "9.9.9", .pid = 4321, .state = TB_RECORDING, .file = "/rec/a \"b\".flac", .last = "", .seconds = 83.5,
                    .rate = 48000, .dropped = 0, .error = "", .listening = true, .set = &s, .plan = &p};
    st.format_ok[TB_FMT_FLAC] = st.format_ok[TB_FMT_WAV] = st.format_ok[TB_FMT_MP3] = true;

    static char json[16384], out[512];
    tb_buf b;
    tb_buf_init(&b, json, sizeof json);
    tb_status_json(&st, "re", "status", true, "all \"good\"", &b);
    CHECK(!b.overflow && strchr(json, '\n') == NULL && json[0] == '{' && json[b.len - 1] == '}');
    CHECK(tb_json_str(json, "re", out, sizeof out) && strcmp(out, "status") == 0);
    CHECK(tb_json_str(json, "msg", out, sizeof out) && strcmp(out, "all \"good\"") == 0);
    CHECK(tb_json_str(json, "state", out, sizeof out) && strcmp(out, "recording") == 0);
    CHECK(tb_json_str(json, "file", out, sizeof out) && strcmp(out, "/rec/a \"b\".flac") == 0);
    CHECK(tb_json_str(json, "format", out, sizeof out) && strcmp(out, "flac") == 0);
    CHECK(tb_json_str(json, "folder", out, sizeof out) && strcmp(out, "/home/u/Music/Tapebox") == 0);
    bool flag = false;
    CHECK(tb_json_bool(json, "ok", &flag) && flag && tb_json_bool(json, "limiter", &flag) && flag);
    CHECK(tb_json_bool(json, "stems", &flag) && !flag && tb_json_bool(json, "listening", &flag) && flag);
    CHECK(strstr(json, "\"pid\":4321,") && strstr(json, "\"seconds\":83.50,\"rate\":48000,\"dropped\":0,"));
    CHECK(strstr(json, "\"formats\":[\"flac\",\"wav\",\"mp3\"]") != NULL); /* opus is not offered here */
    CHECK(strstr(json, "\"mic\":{\"volume\":0.0,\"mute\":false,\"feeding\":1,\"source\":\"default\",\"name\":\"voicefx_mic\","
                       "\"label\":\"Voice FX \\\"Mic\\\"\",\"present\":true}") != NULL);
    CHECK(strstr(json, "\"call\":{\"volume\":-6.0,\"mute\":false,\"feeding\":1,\"auto\":true}") != NULL);
    CHECK(strstr(json, "\"other\":{\"volume\":0.0,\"mute\":true,\"feeding\":0}") != NULL);
    CHECK(strstr(json, "\"sources\":[{\"name\":\"voicefx_mic\",\"label\":\"Voice FX Mic\",\"default\":true},"
                       "{\"name\":\"alsa_input.usb\",\"label\":\"USB microphone\",\"default\":false}]") != NULL);
    CHECK(strstr(json, "{\"id\":\"electron\",\"label\":\"Vesktop\",\"channel\":\"call\",\"on_mic\":true,\"pinned\":false,\"streams\":1}") != NULL);
    CHECK(strstr(json, "{\"id\":\"gone\",\"label\":\"gone\",\"channel\":\"call\",\"on_mic\":false,\"pinned\":true,\"streams\":0}]}") != NULL);
    /* an event is the same object under another first key */
    tb_buf_init(&b, json, sizeof json);
    tb_status_json(&st, "ev", "state", true, "", &b);
    static const char head[] = "{\"ev\":\"state\",\"ok\":true,\"msg\":\"\",";
    CHECK(strncmp(json, head, sizeof head - 1) == 0);
    /* too small a buffer: flagged, never a cut line taken for a whole one */
    char tiny[64];
    tb_buf_init(&b, tiny, sizeof tiny);
    tb_status_json(&st, "re", "status", true, "", &b);
    CHECK(b.overflow);

    /* for people */
    static char text[4096];
    tb_buf_init(&b, text, sizeof text);
    tb_status_text(&st, &b);
    CHECK(!b.overflow);
    CHECK(strstr(text, "state: recording, 1:23\nfile: /rec/a \"b\".flac\n") == text);
    CHECK(strstr(text, "Microphone    +0.0 dB: Voice FX \"Mic\"\n") != NULL);
    CHECK(strstr(text, "Call          -6.0 dB: Vesktop\n") != NULL); /* the pinned app that does not play is not "now" */
    CHECK(strstr(text, "Other sounds  +0.0 dB, muted: Spotify\n") != NULL);
    CHECK(strstr(text, "Recording     +0.0 dB, limiter on\n") != NULL);
    CHECK(strstr(text, "format: flac, folder: /home/u/Music/Tapebox\n") != NULL);
    CHECK(strstr(text, "lost:") == NULL && strstr(text, "error:") == NULL && strstr(text, "last:") == NULL);
    st.state = TB_IDLE;
    st.file = "";
    st.last = "/rec/old.flac";
    st.error = "the disk is full";
    st.dropped = 24000;
    s.stems = true;
    s.volume_db[TB_CH_MIC] = TB_VOL_MIN;
    p.mic_present = false;
    p.apps[0].streams = 0;
    p.apps[1].streams = 0;
    tb_buf_init(&b, text, sizeof text);
    tb_status_text(&st, &b);
    CHECK(strstr(text, "state: idle\nlast: /rec/old.flac\nerror: the disk is full\nlost: 0.50 s") == text);
    CHECK(strstr(text, "Microphone    off: Voice FX \"Mic\" (not there)\n") != NULL);
    CHECK(strstr(text, "Call          -6.0 dB: no call\n") != NULL && strstr(text, "Other sounds  +0.0 dB, muted: nothing plays\n") != NULL);
    CHECK(strstr(text, "format: flac + one file per channel, folder") != NULL);
    p.mic_name[0] = '\0';
    tb_buf_init(&b, text, sizeof text);
    tb_status_text(&st, &b);
    CHECK(strstr(text, "Microphone    off: no microphone\n") != NULL);
    CHECK(strcmp(tb_state_name(TB_PAUSED), "paused") == 0 && strcmp(tb_state_name(TB_IDLE), "idle") == 0);

    /* levels */
    tb_levels lv = {.in = {{0.2f, 0.1f}, {0.0f, 0.0f}, {1.0f, 2.0f}}, .out = {0.5f, 0.891f}, .reduction = 0.5f, .seconds = 12.345};
    tb_buf_init(&b, json, sizeof json);
    tb_levels_json(&lv, &b);
    CHECK(strcmp(json, "{\"ev\":\"lv\",\"t\":12.35,\"mic\":[-14.0,-20.0],\"call\":[-120.0,-120.0],\"other\":[0.0,6.0],"
                       "\"out\":[-6.0,-1.0],\"gr\":-6.0}") == 0 ||
          strcmp(json, "{\"ev\":\"lv\",\"t\":12.34,\"mic\":[-14.0,-20.0],\"call\":[-120.0,-120.0],\"other\":[0.0,6.0],"
                       "\"out\":[-6.0,-1.0],\"gr\":-6.0}") == 0);
    return check_result("test_status");
}
