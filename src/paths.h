/* paths: where the engine's socket and the settings file live. */
#ifndef TB_PATHS_H
#define TB_PATHS_H

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

/* TAPEBOX_RUN_DIR, else XDG_RUNTIME_DIR/tapebox, else /tmp/tapebox-UID; made (0700) when make is set */
bool tb_run_dir(char *out, size_t n, bool make);
/* a directory (not a link) of this user's that nobody else can enter; its mode is put right when it is ours */
bool tb_dir_is_private(const char *path);
/* TAPEBOX_SETTINGS, else XDG_CONFIG_HOME/tapebox/settings.conf, else HOME/.config/tapebox/settings.conf */
bool tb_settings_path(char *out, size_t n, bool make_dir);
/* mkdir -p */
bool tb_mkdirs(const char *path, unsigned mode);
const char *tb_home(void);

/* The live files of one recording, for the transcriber that follows it while it is made: the 16 kHz copies
 * of the microphone and of the others (raw s16le mono), the engine's word that the recording ended
 * (.done) or that the follower was told to stop (.stopped), and the transcript so far. */
typedef struct {
    char mic[TB_PATH], them[TB_PATH], done[TB_PATH], stopped[TB_PATH], json[TB_PATH];
} tb_live_files;
/* XDG_CACHE_HOME/tapebox/live, else HOME/.cache/tapebox/live; made (0700) when make is set */
bool tb_live_dir(char *out, size_t n, bool make);
/* "<dir>/<name without folder and extension>.mic.raw", ".them.raw", ".done", ".stopped", ".transcript.live.json" */
bool tb_live_files_for(const char *recording, tb_live_files *out);
/* unlink all five (and a .done.part or .transcript.live.json.part left half-written), missing ones ignored */
void tb_live_remove(const tb_live_files *f);
/* removes the live files (by their suffixes; regular files, never what a link points to) of the live folder
 * older than that (left by a crash); how many */
int tb_live_sweep(double max_age_s);

#endif
