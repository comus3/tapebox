/* test_play: the pure parts of playback (what the stream callback does with the ring, seek clamping) and
 * the file side of the player (load errors, length) without a sound server. */
#include <math.h>
#include <pipewire/pipewire.h>
#include <sndfile.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "play.h"
#include "ring.h"

static void test_pull(void)
{
    tb_ring r;
    CHECK(tb_ring_init(&r, 64));
    float in[12], out[16];
    for (int i = 0; i < 12; i++) in[i] = (float)(i + 1);
    CHECK(tb_ring_push(&r, in, 12));
    for (int i = 0; i < 16; i++) out[i] = 9.0f;
    /* 8 stereo frames asked, 6 there: 6 copied, the rest silence */
    CHECK(tb_play_pull(&r, out, 8, 2) == 6);
    CHECK(out[0] == 1.0f && out[11] == 12.0f);
    CHECK(out[12] == 0.0f && out[15] == 0.0f);
    CHECK(tb_ring_avail(&r) == 0);
    /* empty: all silence */
    CHECK(tb_play_pull(&r, out, 8, 2) == 0 && out[0] == 0.0f);
    /* a partial frame is never taken (3 channels, 7 samples = 2 frames and one left over) */
    CHECK(tb_ring_push(&r, in, 7));
    CHECK(tb_play_pull(&r, out, 4, 3) == 2);
    CHECK(tb_ring_avail(&r) == 1);
    CHECK(out[5] == 6.0f && out[6] == 0.0f);
    tb_ring_free(&r);
}

static void test_clamp(void)
{
    CHECK(tb_play_clamp(1.5, 3.0) == 1.5);
    CHECK(tb_play_clamp(-2.0, 3.0) == 0.0);
    CHECK(tb_play_clamp(9.0, 3.0) == 3.0);
    CHECK(tb_play_clamp(NAN, 3.0) == 0.0);
    CHECK(tb_play_clamp(INFINITY, 3.0) == 3.0);
}

static void make_wav(const char *path, int frames)
{
    SF_INFO si = {.samplerate = 8000, .channels = 2, .format = SF_FORMAT_WAV | SF_FORMAT_PCM_16};
    SNDFILE *f = sf_open(path, SFM_WRITE, &si);
    CHECK(f != NULL);
    if (!f) return;
    float *buf = calloc((size_t)frames * 2, sizeof(float));
    CHECK(buf != NULL);
    if (buf) sf_writef_float(f, buf, frames);
    free(buf);
    sf_close(f);
}

static void test_load(void)
{
    char dir[] = "/tmp/tb-play-XXXXXX", good[256], cut[256], none[256], err[256];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(good, sizeof good, "%s/good.wav", dir);
    snprintf(cut, sizeof cut, "%s/cut.wav", dir);
    snprintf(none, sizeof none, "%s/none.wav", dir);
    make_wav(good, 16000);
    FILE *f = fopen(cut, "wb");
    CHECK(f != NULL);
    if (f) {
        fwrite("RIFF", 1, 4, f); /* a header and nothing else */
        fclose(f);
    }
    CHECK(tb_play_new(NULL, err, sizeof err) == NULL && err[0] != '\0');
    pw_init(NULL, NULL);
    struct pw_loop *loop = pw_loop_new(NULL);
    CHECK(loop != NULL);
    tb_play *p = tb_play_new(loop, err, sizeof err);
    CHECK(p != NULL);
    if (p) {
        CHECK(tb_play_state(p) == TB_PLAY_STOPPED && tb_play_len(p) == 0.0);
        CHECK(tb_play_load(p, good, err, sizeof err));
        CHECK(fabs(tb_play_len(p) - 2.0) < 1e-9 && tb_play_pos(p) == 0.0);
        /* seeking a loaded, stopped file only moves the position */
        tb_play_seek(p, 1.25);
        CHECK(fabs(tb_play_pos(p) - 1.25) < 1e-9);
        tb_play_seek(p, 99.0);
        CHECK(fabs(tb_play_pos(p) - 2.0) < 1e-9);
        tb_play_stop(p);
        CHECK(tb_play_pos(p) == 0.0 && tb_play_state(p) == TB_PLAY_STOPPED);
        /* a bad file: a message, and nothing loaded */
        CHECK(!tb_play_load(p, cut, err, sizeof err) && err[0] != '\0');
        CHECK(tb_play_len(p) == 0.0);
        CHECK(!tb_play_load(p, none, err, sizeof err) && err[0] != '\0');
        CHECK(!tb_play_error(p, err, sizeof err)); /* load errors are the return value's, not the stream's */
        tb_play_free(p);
    }
    if (loop) pw_loop_destroy(loop);
    pw_deinit();
    unlink(good);
    unlink(cut);
    rmdir(dir);
}

int main(void)
{
    test_pull();
    test_clamp();
    test_load();
    return check_result("test_play");
}
