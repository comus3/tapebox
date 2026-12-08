/* names: where a recording goes. "Recording 2026-12-07 22.10.03.flac", and one file more per channel
 * ("... (Microphone).flac") when asked; a taken name gets " (2)", " (3)"... */
#ifndef TB_NAMES_H
#define TB_NAMES_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#include "conf.h"
#include "util.h"

typedef struct {
    char path[TB_PATH];           /* the mix */
    char stem[TB_NCH][TB_PATH];   /* "" = not written */
    enum tb_format format;
    int rate;
} tb_file_plan;

/* a file name out of what somebody typed: no '/', no control characters, no leading dot, trimmed, at most 120 bytes */
void tb_name_clean(const char *in, char *out, size_t n);
/* name: "" = from the time. taken(path) says a file is already there. False when nothing fits. */
bool tb_name_plan(const char *folder, const char *name, const struct tm *when, enum tb_format format, bool stems,
                  bool (*taken)(const char *path, void *ud), void *ud, tb_file_plan *out);

#endif
