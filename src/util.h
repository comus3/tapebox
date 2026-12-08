/* util: small helpers shared by every module (text, decibels, a bounded text buffer). */
#ifndef TB_UTIL_H
#define TB_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define TB_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define TB_DB_FLOOR (-120.0f)   /* what "no signal" reads as */
#define TB_DB_OFF (-60.0f)      /* a fader at or under this is silent */
#define TB_PATH 1024

float tb_db_to_gain(float db);  /* <= TB_DB_OFF gives 0 */
float tb_gain_to_db(float gain); /* <= 0 gives TB_DB_FLOOR */

/* copy with truncation, always terminated; false when it did not fit (or src is NULL: dst becomes "") */
bool tb_copy(char *dst, size_t n, const char *src);
bool tb_streq(const char *a, const char *b);
bool tb_strcaseeq(const char *a, const char *b);
/* '*' (any run) and '?' (one byte), case-sensitive */
bool tb_glob(const char *pattern, const char *text);
/* comma lists ("a,b,c", spaces around items ignored) */
bool tb_list_has(const char *csv, const char *item);
bool tb_list_glob(const char *csv_patterns, const char *text);
/* add or remove an item; false when it does not fit */
bool tb_list_set(char *csv, size_t n, const char *item, bool present);

/* A text buffer over caller storage. Appending past the end sets overflow and keeps the text terminated. */
typedef struct {
    char *s;
    size_t len, cap;
    bool overflow;
} tb_buf;
void tb_buf_init(tb_buf *b, char *storage, size_t cap);
void tb_buf_add(tb_buf *b, const char *text);
void tb_buf_addf(tb_buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void tb_buf_json(tb_buf *b, const char *text); /* a JSON string, quotes included; invalid bytes become '?' */

/* The replies are JSON objects written by tb_buf_json: these read one top-level value back (clients). */
bool tb_json_str(const char *json, const char *key, char *out, size_t n);
bool tb_json_bool(const char *json, const char *key, bool *out);
bool tb_json_num(const char *json, const char *key, double *out); /* a finite number */

/* "1:02:03" / "2:03" */
void tb_clock(double seconds, char *out, size_t n);
/* the other way: "75", "1:15", "0:01:15" and "1:15.5" (a fraction only on the seconds) are seconds from the
 * start; false for anything else: negatives, empty, a minutes or seconds field of 60 or more after the first */
bool tb_clock_parse(const char *s, double *out);

/* A process as /proc/PID/stat tells it: its name, its state letter, its start time (clock ticks after
 * boot: with the PID, which process it is). False when there is no such process. */
bool tb_proc_stat(pid_t pid, char *comm, size_t n, char *state, unsigned long long *start);
/* the process of that PID and start time is still running (not a zombie) */
bool tb_proc_same(pid_t pid, unsigned long long start);

#endif
