/* known: the voices somebody gave a name to, kept so that the next recording knows who speaks.
 * One file (voices.json, readable by its owner only): a name, and what the voice sounds like (the
 * numbers of voice.h, never the sound itself). A voice gets in there when a speaker of a transcript is
 * named with "remember", and out with "forget"; nothing is remembered by itself. */
#ifndef TB_KNOWN_H
#define TB_KNOWN_H

#include <stdbool.h>
#include <stddef.h>

#define TB_KNOWN_DIM 512 /* the longest picture of a voice kept */
#define TB_KNOWN_MAX 200

/* How alike a voice must be to a remembered one to get its name, and how much more alike than to the
 * next remembered one. Measured on LibriVox readers: the same reader in different recordings scores 0.9 and more, two
 * different readers at most 0.46. Real rooms and microphones lower the first: 0.55 leaves room. A
 * wrong name is worse than "Speaker 2". */
#define TB_KNOWN_ALIKE 0.55f
#define TB_KNOWN_CLEAR 0.08f

typedef struct {
    char name[96];
    double seconds; /* how much speech the picture was made from */
    size_t dim;
    float voice[TB_KNOWN_DIM]; /* length 1 */
} tb_known;

typedef struct {
    tb_known *list;
    size_t n, cap;
} tb_knowns;

/* TAPEBOX_VOICES, else tapebox/voices.json in the user's data directory */
void tb_known_path(char *out, size_t n);
/* a file that is not there is an empty list (true); false: it is there and cannot be understood */
bool tb_known_load(tb_knowns *k, const char *path, char *err, size_t errlen);
bool tb_known_save(const tb_knowns *k, const char *path, char *err, size_t errlen);
void tb_known_free(tb_knowns *k);
/* A voice under a name. A name already there keeps one picture: the old and the new one, each
 * counting for the speech behind it. False: no room, or nothing to remember. */
bool tb_known_remember(tb_knowns *k, const char *name, const float *voice, size_t dim, double seconds);
bool tb_known_forget(tb_knowns *k, const char *name);
/* Whose voice is this? The index of the remembered voice it is most like, when it is alike enough
 * and clearly more than the next one; else -1. alike (may be NULL) gets the likeness of the best one. */
int tb_known_match(const tb_knowns *k, const float *voice, size_t dim, float *alike);

#endif
