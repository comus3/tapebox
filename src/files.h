/* files: what the recorder does with finished files: their length, a waveform, a copy in another format. */
#ifndef TB_FILES_H
#define TB_FILES_H

#include <signal.h>
#include <sndfile.h>
#include <stdbool.h>
#include <stddef.h>

#include "conf.h"

typedef struct {
    double seconds;
    int rate, channels;
} tb_file_info;

bool tb_file_info_read(const char *path, tb_file_info *info, char *err, size_t errlen);
/* bins values 0..1: the loudest sample of each slice of the file (all channels) */
bool tb_file_peaks(const char *path, int bins, float *out, tb_file_info *info, char *err, size_t errlen);
/* the format comes from the extension of `to` (flac, wav, opus/ogg, mp3); `to` must not exist */
/* For a process that only converts (`tapebox convert`): TERM, HUP and INT remove the half-made copy, then end it. */
void tb_file_convert_catch_signals(void);
bool tb_file_convert(const char *from, const char *to, char *err, size_t errlen);
/* [start, end) of `from` (end <= 0: to the end), mixed down to one channel when mono, into `to` (format
 * from its extension, written in place: the caller owns the name). Mono is for a voice, encoded small
 * (Opus ~29 kbit/s, MP3 ~56 kbit/s CBR). false when *stop becomes non-zero
 * (stop may be NULL); nothing is left under `to` when it fails. */
bool tb_file_encode_part(const char *from, const char *to, double start, double end, bool mono,
                         const volatile sig_atomic_t *stop, char *err, size_t errlen);

/* libsndfile's description of one of our formats (16-bit FLAC / WAV, Ogg Opus, MP3); false: not available here */
bool tb_sf_info(enum tb_format f, int rate, int channels, SF_INFO *info);
/* the encoder settings we use, on a file just opened for writing */
void tb_sf_tune(SNDFILE *sf, enum tb_format f);

#endif
