#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "conf.h"

int main(void)
{
    tb_settings s;
    tb_settings_defaults(&s, "/home/user", NULL, NULL);
    CHECK(strcmp(s.folder, "/home/user/Music/Tapebox") == 0);
    CHECK(strcmp(s.mic_source, "default") == 0 && s.call_auto && s.limiter && s.format == TB_FMT_FLAC && !s.stems);
    CHECK(!s.mute[TB_CH_MIC] && !s.mute[TB_CH_CALL] && s.mute[TB_CH_OTHER]); /* a call recorder: music stays out */
    CHECK(s.volume_db[TB_CH_MIC] == 0.0f && s.master_db == 0.0f && s.ignore[0] == '\0' && s.call_apps[0] == '\0');
    tb_settings_defaults(&s, "/home/user", "/data/tapes", "voicefx_*");
    CHECK(strcmp(s.folder, "/data/tapes") == 0 && strcmp(s.ignore, "voicefx_*") == 0);

    /* names */
    CHECK(strcmp(tb_channel_name(TB_CH_CALL), "call") == 0 && strcmp(tb_channel_title(TB_CH_OTHER), "Other sounds") == 0);
    CHECK(tb_channel_from("mic") == TB_CH_MIC && tb_channel_from("other") == TB_CH_OTHER && tb_channel_from("master") == -1);
    CHECK(strcmp(tb_channel_name(7), "?") == 0 && strcmp(tb_channel_name(-1), "?") == 0);
    enum tb_format f = TB_FMT_FLAC;
    CHECK(tb_format_from("MP3", &f) && f == TB_FMT_MP3 && tb_format_from("ogg", &f) && f == TB_FMT_OPUS);
    CHECK(!tb_format_from("aac", &f) && !tb_format_from("", &f));
    CHECK(tb_format_of_path("/a/b.c/Call 1.flac", &f) && f == TB_FMT_FLAC && tb_format_of_path("x.WAV", &f) && f == TB_FMT_WAV);
    CHECK(!tb_format_of_path("/a/b.flac/noext", &f) && !tb_format_of_path("noext", &f) && !tb_format_of_path("x.txt", &f));

    /* one setting at a time */
    CHECK(tb_settings_set(&s, "mic.volume", "-3.5") == NULL && fabsf(s.volume_db[TB_CH_MIC] + 3.5f) < 1e-6f);
    CHECK(tb_settings_set(&s, "call.volume", "40") == NULL && s.volume_db[TB_CH_CALL] == TB_VOL_MAX); /* clamped */
    CHECK(tb_settings_set(&s, "other.volume", "-200") == NULL && s.volume_db[TB_CH_OTHER] == TB_VOL_MIN);
    CHECK(tb_settings_set(&s, "other.volume", "off") == NULL && s.volume_db[TB_CH_OTHER] == TB_VOL_MIN);
    CHECK(tb_settings_set(&s, "master.volume", "2") == NULL && s.master_db == 2.0f);
    CHECK(tb_settings_set(&s, "mic.volume", "loud") != NULL && tb_settings_set(&s, "mic.volume", "") != NULL);
    CHECK(tb_settings_set(&s, "mic.volume", "3dB") != NULL && tb_settings_set(&s, "mic.volume", "nan") != NULL);
    CHECK(fabsf(s.volume_db[TB_CH_MIC] + 3.5f) < 1e-6f); /* a refused value changes nothing */
    CHECK(tb_settings_set(&s, "mic.mute", "on") == NULL && s.mute[TB_CH_MIC]);
    CHECK(tb_settings_set(&s, "mic.mute", "toggle") == NULL && !s.mute[TB_CH_MIC]);
    CHECK(tb_settings_set(&s, "mic.mute", "toggle") == NULL && s.mute[TB_CH_MIC]);
    CHECK(tb_settings_set(&s, "mic.mute", "0") == NULL && !s.mute[TB_CH_MIC] && tb_settings_set(&s, "mic.mute", "maybe") != NULL);
    CHECK(tb_settings_set(&s, "mic.source", "alsa_input.usb mic") == NULL && strcmp(s.mic_source, "alsa_input.usb mic") == 0);
    CHECK(tb_settings_set(&s, "mic.source", "") != NULL && tb_settings_set(&s, "call.source", "x") != NULL);
    CHECK(tb_settings_set(&s, "call.auto", "off") == NULL && !s.call_auto && tb_settings_set(&s, "mic.auto", "off") != NULL);
    CHECK(tb_settings_set(&s, "call.apps", "electron,Google Chrome") == NULL && strcmp(s.call_apps, "electron,Google Chrome") == 0);
    CHECK(tb_settings_set(&s, "limiter", "no") == NULL && !s.limiter && tb_settings_set(&s, "stems", "yes") == NULL && s.stems);
    CHECK(!s.transcribe && strcmp(s.language, "auto") == 0);
    CHECK(tb_settings_set(&s, "transcribe", "on") == NULL && s.transcribe);
    CHECK(tb_settings_set(&s, "transcribe.language", "fr") == NULL && strcmp(s.language, "fr") == 0);
    CHECK(tb_settings_set(&s, "transcribe.language", "French") != NULL && strcmp(s.language, "fr") == 0);
    CHECK(tb_settings_set(&s, "transcribe.language", "f") != NULL && tb_settings_set(&s, "transcribe.language", "fr;rm") != NULL);
    CHECK(tb_settings_set(&s, "transcribe.language", "auto") == NULL && tb_settings_set(&s, "transcribe.language", "yue") == NULL);
    CHECK(tb_settings_set(&s, "format", "opus") == NULL && s.format == TB_FMT_OPUS && tb_settings_set(&s, "format", "aiff") != NULL);
    CHECK(tb_settings_set(&s, "folder", "/data/media/Calls") == NULL && strcmp(s.folder, "/data/media/Calls") == 0);
    CHECK(tb_settings_set(&s, "folder", "relative/path") != NULL && tb_settings_set(&s, "folder", "") != NULL);
    CHECK(tb_settings_set(&s, "ignore", "a_*,b") == NULL && strcmp(s.ignore, "a_*,b") == 0);
    CHECK(tb_settings_set(&s, "nonsense", "1") != NULL && tb_settings_set(&s, "mic.nonsense", "1") != NULL);
    CHECK(tb_settings_set(&s, "averyveryverylongprefix.volume", "1") != NULL);
    CHECK(tb_settings_set(&s, NULL, "1") != NULL && tb_settings_set(&s, "format", NULL) != NULL);
    CHECK(tb_settings_set(&s, "mic.source", "two\nlines") != NULL); /* it would break the one-line file */

    /* the file: there and back */
    char path[] = "/tmp/tapebox-test-conf-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd >= 0) close(fd);
    CHECK(tb_settings_save(&s, path));
    tb_settings back;
    tb_settings_defaults(&back, "/home/u", NULL, NULL);
    CHECK(tb_settings_load(&back, path));
    CHECK(memcmp(back.volume_db, s.volume_db, sizeof s.volume_db) == 0 && memcmp(back.mute, s.mute, sizeof s.mute) == 0);
    CHECK(back.master_db == s.master_db && back.limiter == s.limiter && back.call_auto == s.call_auto && back.stems == s.stems);
    CHECK(back.transcribe == s.transcribe && strcmp(back.language, s.language) == 0);
    CHECK(back.format == s.format && strcmp(back.mic_source, s.mic_source) == 0 && strcmp(back.call_apps, s.call_apps) == 0);
    CHECK(strcmp(back.folder, s.folder) == 0 && strcmp(back.ignore, s.ignore) == 0);
    /* a hand-edited file: comments, junk and unknown names are skipped, the rest is taken */
    FILE *file = fopen(path, "w");
    CHECK(file != NULL);
    if (file) {
        fputs("# mine\n\nmic.volume=-9\r\nbogus line\nfuture.key=1\nformat=mp3\nmic.volume=wrong\n", file);
        fclose(file);
    }
    tb_settings_defaults(&back, "/home/u", NULL, NULL);
    CHECK(tb_settings_load(&back, path) && back.volume_db[TB_CH_MIC] == -9.0f && back.format == TB_FMT_MP3);
    unlink(path);
    /* no file yet: the defaults stand, and that is fine */
    tb_settings_defaults(&back, "/home/u", NULL, NULL);
    CHECK(tb_settings_load(&back, path) && back.format == TB_FMT_FLAC);
    CHECK(!tb_settings_save(&s, "/nonexistent-dir/x/settings.conf"));
    return check_result("test_conf");
}
