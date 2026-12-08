/* fbank: what a speaker model looks at instead of the samples: Kaldi's log mel filterbank (80 bands,
 * frames of 25 ms every 10 ms, at 16 kHz), computed the way the model was trained (WeSpeaker:
 * samples on the 16-bit scale, DC taken out, pre-emphasis 0.97, Hamming window, 20 Hz to 8 kHz,
 * each band's mean over the piece taken out afterwards). */
#ifndef TB_FBANK_H
#define TB_FBANK_H

#include <stddef.h>

#define TB_FBANK_RATE 16000
#define TB_FBANK_BINS 80
#define TB_FBANK_FRAME 400 /* 25 ms */
#define TB_FBANK_SHIFT 160 /* 10 ms */
#define TB_FBANK_FFT 512

/* the frames n samples give (0: shorter than one frame) */
size_t tb_fbank_frames(size_t n);
/* samples -1..1; out takes tb_fbank_frames(n) rows of TB_FBANK_BINS; returns the rows written */
size_t tb_fbank(const float *samples, size_t n, float *out);
/* take each band's mean over the rows out */
void tb_fbank_center(float *rows, size_t frames);

#endif
