/* voice: a voice as numbers. A speaker model (WeSpeaker ResNet34, an ONNX file run by onnxruntime on
 * the processor) turns a piece of speech into a direction in space: two pieces said by the same
 * person point the same way, whatever they say and in whatever language. */
#ifndef TB_VOICE_H
#define TB_VOICE_H

#include <stdbool.h>
#include <stddef.h>

#define TB_VOICE_MAX_DIM 512
#define TB_VOICE_MIN_SAMPLES 6400 /* 0.4 s at 16 kHz: under this a piece says nothing about who speaks */

typedef struct tb_voice tb_voice;

/* NULL with a message when the model cannot be loaded */
tb_voice *tb_voice_open(const char *model, int threads, char *err, size_t errlen);
void tb_voice_close(tb_voice *v);
int tb_voice_dim(const tb_voice *v);
/* `count` pieces of `len` samples each (16 kHz, -1..1), one after the other in `pieces`;
 * out takes count rows of tb_voice_dim values, each of length 1. */
bool tb_voice_embed(tb_voice *v, const float *pieces, size_t len, size_t count, float *out, char *err, size_t errlen);

#endif
