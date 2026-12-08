/* sharehtml: the page `tapebox share --html` writes: the player's template (shareweb.h) filled with the
 * recording (base64 in a data: URI), its waveform and its transcript, every piece escaped for where it goes. */
#ifndef TB_SHAREHTML_H
#define TB_SHAREHTML_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#include "transcript.h"

extern const char *const tb_speaker_colors[8]; /* speaker i has colour i mod 8 */

bool tb_b64_stream(FILE *in, FILE *out);               /* standard alphabet, padded, no line breaks */
void tb_html_text(FILE *f, const char *s);             /* & < > " ' escaped; invalid UTF-8 -> U+FFFD */
void tb_js_string(FILE *f, const char *s);             /* a JSON string; also < > & U+2028 U+2029 as \uXXXX */
/* <svg class="wave" viewBox="0 0 n 100" preserveAspectRatio="none">: one <path> of bars symmetric around
 * y=50, plus the gradient and the clip (a rect, width 0) that the player uses to draw the played part */
void tb_wave_svg(FILE *f, const float *peaks, int n);

typedef struct {
    const char *title, *date, *language; /* title: the recording's stem; date "2026-12-08 14:03" (file mtime, local) */
    double seconds;                      /* the audio's length */
    const tb_transcript *tr;             /* NULL: no transcript */
    const float *peaks;
    int npeaks;
    const char *mime;                    /* "audio/ogg; codecs=opus" or "audio/mpeg" */
    FILE *audio;                         /* the encoded audio, read from its start */
} tb_page;

/* fills the template's {{tb:NAME}} markers; an unknown marker is an error */
bool tb_page_write(FILE *f, const tb_page *p, char *err, size_t n);
/* the same with a template given (tb_page_write passes tb_web_html): the tests' entry */
bool tb_page_write_template(FILE *f, const char *tmpl, const tb_page *p, char *err, size_t n);

#endif
