/* mixer: the sound path of one block. Three stereo inputs, each with its fader (ramped, no zipper noise),
 * summed, then the master fader and a look-ahead limiter. No allocation, no locks: real-time safe. */
#ifndef TB_MIXER_H
#define TB_MIXER_H

#include <stdbool.h>
#include <stdint.h>

#include "conf.h"

#define TB_LOOKAHEAD 256        /* frames the limiter sees ahead (5.3 ms at 48 kHz): the mix is late by this */
#define TB_CEILING 0.891f       /* -1 dBFS */

typedef struct {
    float gain[TB_NCH]; /* linear, 0 when the channel is off */
    bool mute[TB_NCH];  /* muted: out of the mix and silent in its own file */
    float master;
    bool limiter;
} tb_mix_params;

typedef struct {
    float peak[TB_NCH][2]; /* what came in, before the fader */
    float out[2];          /* what is written */
    float reduction;       /* the limiter's lowest gain in the block (1 = it did nothing) */
} tb_mix_meter;

typedef struct {
    float gain[TB_NCH], master; /* where the ramps are */
    bool started;
    /* limiter */
    float delay[2][TB_LOOKAHEAD];
    float want[TB_LOOKAHEAD + 1]; /* sliding minimum: a queue of rising gains ... */
    uint64_t when[TB_LOOKAHEAD + 1]; /* ... and the frame each one came in at */
    uint32_t head, count, at;
    /* the channel files wait as long as the mix does, so all the files of a recording line up */
    float stem_delay[TB_NCH][2][TB_LOOKAHEAD];
    uint32_t stem_at;
    uint64_t frame;
    float g, attack, release;
} tb_mixer;

void tb_mixer_init(tb_mixer *m, int rate);
void tb_mixer_set_rate(tb_mixer *m, int rate);
/* in[ch][0|1]: n samples, or NULL (nothing plugged in). out: n frames interleaved.
 * stems[ch]: n frames interleaved (the input as it came, silent when muted, as late as the mix), or NULL.
 * stems itself may be NULL. */
void tb_mixer_process(tb_mixer *m, const tb_mix_params *p, const float *in[TB_NCH][2], uint32_t n, float *out,
                      float *const stems[TB_NCH], tb_mix_meter *meter);


/* The file's time is the clock's time. When the block that starts at `now` comes later than the last one
 * ended (`last_end`, both in ns of the same clock) by more than two blocks, the blocks in between never
 * came: the frames of silence that stand for them, at `rate`. 0 while blocks follow each other. */
uint64_t tb_gap_frames(uint64_t last_end, uint64_t now, uint64_t block_ns, int rate);

#endif
