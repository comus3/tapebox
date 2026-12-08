/* tinput: terminal bytes to key and mouse events. Pure: bytes in, events out, no I/O, fixed buffer. */
#ifndef TB_TINPUT_H
#define TB_TINPUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum tb_key {
    TB_K_NONE, TB_K_CHAR, TB_K_ENTER, TB_K_ESC, TB_K_TAB, TB_K_BACKTAB, TB_K_BACKSPACE, TB_K_DELETE,
    TB_K_UP, TB_K_DOWN, TB_K_LEFT, TB_K_RIGHT, TB_K_HOME, TB_K_END, TB_K_PGUP, TB_K_PGDN,
    TB_K_F1 = 20, /* F1..F12 are consecutive */
    TB_K_MOUSE = 40, TB_K_FOCUS_IN, TB_K_FOCUS_OUT
};
enum { TB_MOD_SHIFT = 1, TB_MOD_ALT = 2, TB_MOD_CTRL = 4 };
enum tb_mouse { TB_M_PRESS, TB_M_RELEASE, TB_M_DRAG, TB_M_WHEEL_UP, TB_M_WHEEL_DOWN };
/* Ctrl+letter: TB_K_CHAR, cp = the letter, TB_MOD_CTRL. Mouse x/y: 0-based cells (SGR 1006). */
typedef struct {
    enum tb_key key;
    uint32_t cp;
    char utf8[5];
    int mods;
    enum tb_mouse mouse;
    int button, x, y;
} tb_event;
typedef struct {
    unsigned char buf[256];
    size_t len;
} tb_input;

/* Appends bytes; what does not fit is dropped (a terminal never sends 256 bytes between two reads of ours). */
void tb_input_feed(tb_input *in, const unsigned char *bytes, size_t n);
/* The next complete event. `flush` = true (no byte for 25 ms) makes a lone ESC an Esc key and drops a
 * half-received sequence. Malformed sequences are dropped silently. */
bool tb_input_next(tb_input *in, tb_event *ev, bool flush);

#endif
