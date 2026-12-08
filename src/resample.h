/* resample: one channel from one rate to another (the tap the transcriber follows is 16 kHz). A rational
 * polyphase filter of our own, so that the engine needs no library more: a Kaiser-windowed sinc, cut at
 * 0.45 of the lower rate, about -80 dB past half of it. Calls in any block size give the same samples. */
#ifndef TB_RESAMPLE_H
#define TB_RESAMPLE_H

#include <stddef.h>

typedef struct tb_resampler tb_resampler;

/* NULL: a rate outside 8000..384000, or out of memory. The only allocation. */
tb_resampler *tb_resampler_new(int in_rate, int out_rate);
void tb_resampler_free(tb_resampler *r);
/* room `out` needs for n_in frames */
size_t tb_resampler_max_out(const tb_resampler *r, size_t n_in);
/* takes all of in; returns the frames written to out. Allocates nothing. */
size_t tb_resampler_run(tb_resampler *r, const float *in, size_t n_in, float *out);

#endif
