/* jread: reads JSON (the transcripts this program writes, and whatever another program made of them).
 * A cursor walks the text once; a mistake in the text makes every later call fail (bad stays set). */
#ifndef TB_JREAD_H
#define TB_JREAD_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    const char *at, *end;
    bool bad;
} tb_jr;

void tb_jr_open(tb_jr *j, const char *text, size_t len);
/* '{' or '[': step into the object / array that stands at the cursor */
bool tb_jr_enter(tb_jr *j, char open);
/* in an object: the next key (cut to n), the cursor then stands at its value; false at the end of the object */
bool tb_jr_key(tb_jr *j, char *key, size_t n);
/* in an array: true when a value stands at the cursor; false at the end of the array */
bool tb_jr_item(tb_jr *j);
/* a string: into a buffer (cut when longer; always a whole number of UTF-8 characters) or as a new block to free() */
bool tb_jr_copy(tb_jr *j, char *out, size_t n);
bool tb_jr_text(tb_jr *j, char **out);
bool tb_jr_number(tb_jr *j, double *out);
bool tb_jr_bool(tb_jr *j, bool *out); /* true or false */
/* step over any value */
bool tb_jr_skip(tb_jr *j);
/* nothing but spaces is left */
bool tb_jr_done(tb_jr *j);

#endif
