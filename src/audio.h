/* audio: a sound file as the speech models want it: one channel, 16 kHz, read piece by piece (a long
 * recording is never in memory as a whole). */
#ifndef TB_AUDIO_H
#define TB_AUDIO_H

#include <stdbool.h>
#include <stddef.h>

#define TB_AUDIO_RATE 16000

typedef struct tb_audio tb_audio;

/* NULL with a message when the file cannot be read */
tb_audio *tb_audio_open(const char *path, char *err, size_t errlen);
void tb_audio_close(tb_audio *a);
/* the length of the file in seconds (0: the file does not say) */
double tb_audio_seconds(const tb_audio *a);
/* The next samples (-1..1), at most max. Fewer than max: the file is over. False: reading failed. */
bool tb_audio_read(tb_audio *a, float *out, size_t max, size_t *got, char *err, size_t errlen);

/* Where to cut a long piece: the quietest stretch of `span` samples in samples[from..n), as the index
 * of its middle. n when there is no room for one. */
size_t tb_audio_quietest(const float *samples, size_t n, size_t from, size_t span);

#endif
