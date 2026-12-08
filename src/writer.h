/* writer: the files of one recording. The real-time side pushes blocks into queues and never waits;
 * a thread of its own empties them into the files (the mix, and one file per channel when asked). */
#ifndef TB_WRITER_H
#define TB_WRITER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "names.h"

typedef struct tb_writer tb_writer;

tb_writer *tb_writer_new(void);
void tb_writer_free(tb_writer *w);

/* can this build of libsndfile write the format at this rate? */
bool tb_format_supported(enum tb_format f, int rate);

/* Open the files and start the thread. False with a message when a file cannot be made. */
bool tb_writer_start(tb_writer *w, const tb_file_plan *plan, char *err, size_t errlen);
bool tb_writer_running(const tb_writer *w);
/* Is a file of its own kept for this channel? (real-time safe) */
bool tb_writer_has_stem(const tb_writer *w, int ch);
/* Real-time side. n frames, interleaved stereo; stems[ch] may be NULL (silence is written then).
 * mix NULL: n frames of silence everywhere. A full queue drops the block and counts it. */
void tb_writer_push(tb_writer *w, const float *mix, float *const stems[TB_NCH], uint32_t n);
/* The tap: a 16 kHz mono s16le copy of the microphone and of the others (call + other sounds) as the
 * faders set them, for the transcriber that follows a recording while it is made. Raw files that only
 * grow; a tap that cannot be written stops on its own and the recording goes on. */
#define TB_TAP_RATE 16000
/* before tb_writer_start: where the copies go ("" or NULL: no tap). tb_writer_stop clears it. */
void tb_writer_set_tap(tb_writer *w, const char *mic_path, const char *them_path);
/* real-time side, after tb_writer_push: stems as tb_mixer_process wrote them (all TB_NCH set), gain = the
 * faders (linear). A full queue drops the block and counts it. */
void tb_writer_push_tap(tb_writer *w, float *const stems[TB_NCH], const float gain[TB_NCH], uint32_t n);
/* the tap files are open and none failed (real-time safe) */
bool tb_writer_tapping(const tb_writer *w);
uint64_t tb_writer_tap_dropped(const tb_writer *w); /* frames the tap lost to a full queue */

/* Write what was pushed, close the files, stop the thread. The pushing side must have stopped. */
void tb_writer_stop(tb_writer *w);

uint32_t tb_writer_room(const tb_writer *w);   /* frames the queues can take now (real-time safe) */
uint64_t tb_writer_pushed(const tb_writer *w);  /* frames taken from the real-time side */
uint64_t tb_writer_dropped(const tb_writer *w); /* frames lost to a full queue */
/* "" while all is well; the first failure otherwise (the disk is full...) */
void tb_writer_error(tb_writer *w, char *out, size_t n);
/* a descriptor that becomes readable when the thread fails (for a poll loop); -1 if none */
int tb_writer_fail_fd(const tb_writer *w);

#endif
