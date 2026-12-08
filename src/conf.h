/* conf: the settings (mixer, sources, format, folder), their file and the names of things. */
#ifndef TB_CONF_H
#define TB_CONF_H

#include <stdbool.h>
#include <stddef.h>

#define TB_NCH 3
enum tb_channel { TB_CH_MIC = 0, TB_CH_CALL = 1, TB_CH_OTHER = 2 };
enum tb_format { TB_FMT_FLAC = 0, TB_FMT_WAV, TB_FMT_OPUS, TB_FMT_MP3, TB_FMT_COUNT };

#define TB_VOL_MIN (-60.0f)
#define TB_VOL_MAX 12.0f

typedef struct {
    float volume_db[TB_NCH]; /* TB_VOL_MIN (off) .. TB_VOL_MAX */
    bool mute[TB_NCH];
    float master_db;
    bool limiter;
    char mic_source[128]; /* "default", "none" or a node name */
    bool call_auto;       /* the apps that use a microphone are the call */
    char call_apps[512];  /* comma list of app ids that always are */
    enum tb_format format;
    bool stems;           /* one more file per channel */
    char folder[512];
    char ignore[512];     /* comma list of globs: node names / app ids never recorded */
    bool transcribe;      /* each finished recording is written down (tapebox transcribe) */
    char language[16];    /* the language spoken in them: auto, or a code (fr, en...) */
} tb_settings;

/* home: for the default folder (HOME/Music/Tapebox); dir / ignore: TAPEBOX_DIR / TAPEBOX_IGNORE or NULL */
void tb_settings_defaults(tb_settings *s, const char *home, const char *dir, const char *ignore);
/* One setting by name ("mic.volume", "call.mute", "format"...). NULL when taken, else why not.
 * Booleans take 1/0, on/off, true/false, yes/no and toggle. */
const char *tb_settings_set(tb_settings *s, const char *key, const char *value);
/* key=value lines; a missing file keeps the defaults (true); unknown or bad lines are skipped */
bool tb_settings_load(tb_settings *s, const char *path);
/* written beside the file, then renamed over it */
bool tb_settings_save(const tb_settings *s, const char *path);

const char *tb_channel_name(int ch);  /* mic, call, other */
const char *tb_channel_title(int ch); /* Microphone, Call, Other sounds */
int tb_channel_from(const char *name); /* -1 unknown */
const char *tb_format_name(enum tb_format f);
bool tb_format_from(const char *name, enum tb_format *out);
/* the format a file name asks for by its extension */
bool tb_format_of_path(const char *path, enum tb_format *out);

#endif
