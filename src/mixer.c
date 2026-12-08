#include "mixer.h"

#include <math.h>
#include <string.h>

void tb_mixer_set_rate(tb_mixer *m, int rate)
{
    if (rate < 8000) rate = 48000;
    /* reach the wanted gain well inside the look-ahead; let go in about 150 ms */
    m->attack = 1.0f - expf(-1.0f / ((float)TB_LOOKAHEAD / 6.0f));
    m->release = 1.0f - expf(-1.0f / (0.150f * (float)rate));
}

void tb_mixer_init(tb_mixer *m, int rate)
{
    memset(m, 0, sizeof *m);
    m->g = 1.0f;
    tb_mixer_set_rate(m, rate);
}

static inline float clean(float x)
{
    return isfinite(x) ? x : 0.0f; /* a broken stream must not poison the file */
}

/* the lowest wanted gain among the frames still in the delay line (this one and the TB_LOOKAHEAD before it) */
static inline float window_min(tb_mixer *m, float want)
{
    const uint32_t cap = TB_LOOKAHEAD + 1;
    /* what left the window goes first: the queue then never holds more than the window has frames */
    while (m->count > 0 && m->frame - m->when[m->head] > TB_LOOKAHEAD) {
        m->head = (m->head + 1) % cap;
        m->count--;
    }
    while (m->count > 0) {
        uint32_t last = (m->head + m->count - 1) % cap;
        if (m->want[last] < want) break;
        m->count--;
    }
    uint32_t slot = (m->head + m->count) % cap;
    m->want[slot] = want;
    m->when[slot] = m->frame;
    m->count++;
    return m->want[m->head];
}

void tb_mixer_process(tb_mixer *m, const tb_mix_params *p, const float *in[TB_NCH][2], uint32_t n, float *out,
                      float *const stems[TB_NCH], tb_mix_meter *meter)
{
    memset(meter, 0, sizeof *meter);
    meter->reduction = 1.0f;
    if (n == 0) return;
    memset(out, 0, (size_t)n * 2 * sizeof(float));
    if (!m->started) { /* the first block starts at the faders, it does not fade in from nothing */
        for (int ch = 0; ch < TB_NCH; ch++) m->gain[ch] = p->mute[ch] ? 0.0f : p->gain[ch];
        m->master = p->master;
        m->started = true;
    }
    for (int ch = 0; ch < TB_NCH; ch++) {
        const float *l = in[ch][0], *r = in[ch][1];
        float target = p->mute[ch] ? 0.0f : p->gain[ch];
        float g = m->gain[ch];
        float step = (target - g) / (float)n;
        float *stem = stems ? stems[ch] : NULL;
        float (*late)[TB_LOOKAHEAD] = m->stem_delay[ch];
        uint32_t at = m->stem_at;
        bool mute = p->mute[ch];
        m->gain[ch] = target;
        float pl = 0.0f, pr = 0.0f;
        /* nothing plugged in runs through as silence: the channel's file still gets what waits in its delay */
        for (uint32_t i = 0; i < n; i++) {
            float xl = l ? clean(l[i]) : 0.0f, xr = r ? clean(r[i]) : 0.0f;
            float al = fabsf(xl), ar = fabsf(xr);
            if (al > pl) pl = al;
            if (ar > pr) pr = ar;
            g += step;
            out[2 * i] += xl * g;
            out[2 * i + 1] += xr * g;
            if (stem) {
                stem[2 * i] = late[0][at];
                stem[2 * i + 1] = late[1][at];
            }
            late[0][at] = mute ? 0.0f : xl;
            late[1][at] = mute ? 0.0f : xr;
            at = at + 1 == TB_LOOKAHEAD ? 0 : at + 1;
        }
        meter->peak[ch][0] = pl;
        meter->peak[ch][1] = pr;
    }
    m->stem_at = (m->stem_at + n) % TB_LOOKAHEAD;
    float mg = m->master;
    float mstep = (p->master - mg) / (float)n;
    m->master = p->master;
    const float ceiling = p->limiter ? TB_CEILING : 1.0f;
    float ol = 0.0f, orr = 0.0f, low = 1.0f;
    for (uint32_t i = 0; i < n; i++) {
        mg += mstep;
        float xl = out[2 * i] * mg, xr = out[2 * i + 1] * mg;
        float pk = fabsf(xl) > fabsf(xr) ? fabsf(xl) : fabsf(xr);
        float want = p->limiter && pk > ceiling ? ceiling / pk : 1.0f;
        float target = window_min(m, want);
        m->g += (target - m->g) * (target < m->g ? m->attack : m->release);
        if (m->g < low) low = m->g;
        /* what comes out is the frame of TB_LOOKAHEAD ago, at the gain the frames after it asked for */
        float yl = m->delay[0][m->at] * m->g, yr = m->delay[1][m->at] * m->g;
        m->delay[0][m->at] = xl;
        m->delay[1][m->at] = xr;
        m->at = (m->at + 1) % TB_LOOKAHEAD;
        m->frame++;
        if (yl > ceiling) yl = ceiling;
        if (yl < -ceiling) yl = -ceiling;
        if (yr > ceiling) yr = ceiling;
        if (yr < -ceiling) yr = -ceiling;
        out[2 * i] = yl;
        out[2 * i + 1] = yr;
        if (fabsf(yl) > ol) ol = fabsf(yl);
        if (fabsf(yr) > orr) orr = fabsf(yr);
    }
    meter->out[0] = ol;
    meter->out[1] = orr;
    meter->reduction = low;
}

uint64_t tb_gap_frames(uint64_t last_end, uint64_t now, uint64_t block_ns, int rate)
{
    if (rate <= 0 || now <= last_end || now - last_end <= 2 * block_ns) return 0;
    return (now - last_end) / UINT64_C(1000) * (uint64_t)rate / UINT64_C(1000000);
}
