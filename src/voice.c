#include "voice.h"

#include <math.h>
#include <onnxruntime_c_api.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fbank.h"

struct tb_voice {
    const OrtApi *api;
    OrtEnv *env;
    OrtSessionOptions *options;
    OrtSession *session;
    OrtMemoryInfo *memory;
    OrtAllocator *allocator; /* onnxruntime's own: not ours to free */
    char *input, *output;    /* the names the model gives its two ends */
    int dim;
    float *rows;             /* the pictures of one batch */
    size_t rows_cap;
};

/* true when the call went through; the status is consumed either way */
static bool fine(const tb_voice *v, OrtStatus *status, char *err, size_t errlen)
{
    if (!status) return true;
    if (err && errlen) snprintf(err, errlen, "the speaker model: %s", v->api->GetErrorMessage(status));
    v->api->ReleaseStatus(status);
    return false;
}

void tb_voice_close(tb_voice *v)
{
    if (!v) return;
    if (v->api) {
        if (v->input && v->allocator) (void)fine(v, v->api->AllocatorFree(v->allocator, v->input), NULL, 0);
        if (v->output && v->allocator) (void)fine(v, v->api->AllocatorFree(v->allocator, v->output), NULL, 0);
        if (v->memory) v->api->ReleaseMemoryInfo(v->memory);
        if (v->session) v->api->ReleaseSession(v->session);
        if (v->options) v->api->ReleaseSessionOptions(v->options);
        if (v->env) v->api->ReleaseEnv(v->env);
    }
    free(v->rows);
    free(v);
}

/* the size of the model's answer: the last dimension of its first output */
static bool read_dim(tb_voice *v, char *err, size_t errlen)
{
    OrtTypeInfo *type = NULL;
    const OrtTensorTypeAndShapeInfo *shape = NULL;
    size_t dims = 0;
    int64_t dim[8] = {0};
    bool ok = fine(v, v->api->SessionGetOutputTypeInfo(v->session, 0, &type), err, errlen) &&
              fine(v, v->api->CastTypeInfoToTensorInfo(type, &shape), err, errlen) && shape &&
              fine(v, v->api->GetDimensionsCount(shape, &dims), err, errlen) && dims >= 1 && dims <= 8 &&
              fine(v, v->api->GetDimensions(shape, dim, dims), err, errlen);
    if (type) v->api->ReleaseTypeInfo(type);
    if (!ok || dim[dims - 1] < 2 || dim[dims - 1] > TB_VOICE_MAX_DIM) {
        if (ok && err && errlen) snprintf(err, errlen, "the speaker model: not a model this program knows");
        return false;
    }
    v->dim = (int)dim[dims - 1];
    return true;
}

tb_voice *tb_voice_open(const char *model, int threads, char *err, size_t errlen)
{
    tb_voice *v = calloc(1, sizeof *v);
    if (!v) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    v->api = OrtGetApiBase()->GetApi(ORT_API_VERSION);
    if (!v->api) {
        snprintf(err, errlen, "the speaker model: the onnxruntime here is older than the one this was built with");
        free(v);
        return NULL;
    }
    if (threads < 1) threads = 1;
    bool ok = fine(v, v->api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "tapebox", &v->env), err, errlen) &&
              fine(v, v->api->CreateSessionOptions(&v->options), err, errlen) &&
              fine(v, v->api->SetIntraOpNumThreads(v->options, threads), err, errlen) &&
              fine(v, v->api->SetInterOpNumThreads(v->options, 1), err, errlen) &&
              fine(v, v->api->SetSessionGraphOptimizationLevel(v->options, ORT_ENABLE_ALL), err, errlen) &&
              fine(v, v->api->CreateSession(v->env, model, v->options, &v->session), err, errlen) &&
              fine(v, v->api->GetAllocatorWithDefaultOptions(&v->allocator), err, errlen) &&
              fine(v, v->api->SessionGetInputName(v->session, 0, v->allocator, &v->input), err, errlen) &&
              fine(v, v->api->SessionGetOutputName(v->session, 0, v->allocator, &v->output), err, errlen) &&
              fine(v, v->api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &v->memory), err, errlen) &&
              read_dim(v, err, errlen);
    if (!ok) {
        tb_voice_close(v);
        return NULL;
    }
    return v;
}

int tb_voice_dim(const tb_voice *v)
{
    return v->dim;
}

bool tb_voice_embed(tb_voice *v, const float *pieces, size_t len, size_t count, float *out, char *err, size_t errlen)
{
    size_t frames = tb_fbank_frames(len);
    if (len < TB_VOICE_MIN_SAMPLES || count == 0 || frames == 0) {
        snprintf(err, errlen, "the speaker model: a piece too short to say who speaks");
        return false;
    }
    size_t per = frames * TB_FBANK_BINS, need = per * count;
    if (need > v->rows_cap) {
        float *grown = realloc(v->rows, need * sizeof(float));
        if (!grown) {
            snprintf(err, errlen, "out of memory");
            return false;
        }
        v->rows = grown;
        v->rows_cap = need;
    }
    for (size_t i = 0; i < count; i++) {
        tb_fbank(pieces + i * len, len, v->rows + i * per);
        tb_fbank_center(v->rows + i * per, frames);
    }
    const int64_t shape[3] = {(int64_t)count, (int64_t)frames, TB_FBANK_BINS};
    OrtValue *in = NULL, *answer = NULL;
    const char *const in_names[1] = {v->input};
    const char *const out_names[1] = {v->output};
    float *data = NULL;
    bool ok = fine(v, v->api->CreateTensorWithDataAsOrtValue(v->memory, v->rows, need * sizeof(float), shape, 3,
                                                           ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in),
                   err, errlen);
    if (ok) {
        const OrtValue *const ins[1] = {in};
        ok = fine(v, v->api->Run(v->session, NULL, in_names, ins, 1, out_names, 1, &answer), err, errlen) &&
             fine(v, v->api->GetTensorMutableData(answer, (void **)&data), err, errlen) && data;
    }
    if (ok) {
        size_t dim = (size_t)v->dim;
        for (size_t i = 0; i < count; i++) {
            const float *e = data + i * dim;
            double norm = 0.0;
            for (size_t k = 0; k < dim; k++) norm += (double)e[k] * (double)e[k];
            float scale = norm > 0.0 ? (float)(1.0 / sqrt(norm)) : 0.0f;
            for (size_t k = 0; k < dim; k++) out[i * dim + k] = e[k] * scale;
        }
    }
    if (answer) v->api->ReleaseValue(answer);
    if (in) v->api->ReleaseValue(in);
    return ok;
}
