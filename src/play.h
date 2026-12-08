/* play: plays a recording over PipeWire for the terminal UI. A stream of its own (role Music, marked
 * tapebox.ignore so the engine never records it or lists it as an app), a decode thread that fills a ring
 * from the file (libsndfile: FLAC, WAV, Ogg Opus, MP3), and a process callback that only reads the ring.
 *
 * The player lives on the UI's pw_loop: the owner of that loop must have called pw_loop_enter on it in the
 * thread that iterates it, and iterates it (pw_loop_iterate) whenever its fd is readable. The end of a file
 * and stream errors are handled there, never in the real-time callback.
 * The decode thread is the only thread added; stop, seek and free join it. Nothing is ever printed: a
 * problem after loading is read with tb_play_error. */
#ifndef TB_PLAY_H
#define TB_PLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ring.h"

struct pw_loop;
typedef struct tb_play tb_play;
enum tb_play_state { TB_PLAY_STOPPED, TB_PLAY_PLAYING, TB_PLAY_PAUSED };

/* loop: the UI's loop. The sound server is only contacted when playing starts. NULL on no memory. */
tb_play *tb_play_new(struct pw_loop *loop, char *err, size_t n);
/* stops what played, opens the file (false and a message when it cannot be played); position 0 */
bool tb_play_load(tb_play *p, const char *path, char *err, size_t n);
void tb_play_toggle(tb_play *p); /* stopped: play from the position; playing: pause; paused: go on */
void tb_play_pause(tb_play *p);
void tb_play_stop(tb_play *p);   /* position back to 0 */
void tb_play_seek(tb_play *p, double seconds); /* clamped to the file; keeps playing or pausing */
double tb_play_pos(const tb_play *p);
double tb_play_len(const tb_play *p);
enum tb_play_state tb_play_state(const tb_play *p);
/* a decode or stream problem since the last call (false: none) */
bool tb_play_error(tb_play *p, char *err, size_t n);
void tb_play_free(tb_play *p);

/* pure parts (tested without a sound server) */
/* what the process callback does: up to `frames` whole frames out of the ring, silence after them;
 * returns the frames really copied */
uint32_t tb_play_pull(tb_ring *r, float *dst, uint32_t frames, uint32_t channels);
double tb_play_clamp(double seconds, double len); /* NaN is 0 */

#endif
