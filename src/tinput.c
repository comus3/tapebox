/* tinput: the parser. See tinput.h. */
#include "tinput.h"

#include <string.h>

#define NUM_MAX 1000000 /* parameters saturate here: a hostile "99999999999" cannot overflow */
#define SEQ_MAX 64      /* longer than any sequence we know: a CSI that is not over by then is junk */

void tb_input_feed(tb_input *in, const unsigned char *bytes, size_t n)
{
    size_t room = sizeof in->buf - in->len;
    if (n > room) n = room;
    if (n) memcpy(in->buf + in->len, bytes, n);
    in->len += n;
}

static void eat(tb_input *in, size_t n)
{
    memmove(in->buf, in->buf + n, in->len - n);
    in->len -= n;
}

static void set_char(tb_event *ev, uint32_t cp, const unsigned char *bytes, size_t n)
{
    ev->key = TB_K_CHAR;
    ev->cp = cp;
    memcpy(ev->utf8, bytes, n);
    ev->utf8[n] = '\0';
}

/* xterm encodes modifiers as 1 + (shift 1, alt 2, ctrl 4), which are our bits too */
static int mods_of(int param)
{
    return param >= 2 ? (param - 1) & 7 : 0;
}

static enum tb_key tilde_key(int n)
{
    switch (n) {
    case 1: case 7: return TB_K_HOME;
    case 3: return TB_K_DELETE;
    case 4: case 8: return TB_K_END;
    case 5: return TB_K_PGUP;
    case 6: return TB_K_PGDN;
    case 11: case 12: case 13: case 14: case 15: return (enum tb_key)(TB_K_F1 + (n - 11));
    case 17: case 18: case 19: case 20: case 21: return (enum tb_key)(TB_K_F1 + 5 + (n - 17));
    case 23: case 24: return (enum tb_key)(TB_K_F1 + 10 + (n - 23));
    default: return TB_K_NONE;
    }
}

static enum tb_key letter_key(unsigned char f)
{
    switch (f) {
    case 'A': return TB_K_UP;
    case 'B': return TB_K_DOWN;
    case 'C': return TB_K_RIGHT;
    case 'D': return TB_K_LEFT;
    case 'H': return TB_K_HOME;
    case 'F': return TB_K_END;
    case 'Z': return TB_K_BACKTAB;
    case 'P': case 'Q': case 'R': case 'S': return (enum tb_key)(TB_K_F1 + (f - 'P'));
    default: return TB_K_NONE;
    }
}

/* ESC [ ... final. Returns bytes used, 0 = incomplete. ev->key stays NONE for sequences we drop. */
static size_t parse_csi(const unsigned char *b, size_t len, tb_event *ev)
{
    size_t i = 2;
    int p[4] = {0, 0, 0, 0};
    int np = 0;
    bool have = false, lt = false;
    if (i < len && b[i] == '<') {
        lt = true;
        i++;
    }
    for (; i < len; i++) {
        unsigned char c = b[i];
        if (c >= '0' && c <= '9') {
            have = true;
            if (np < 4 && p[np] < NUM_MAX) p[np] = p[np] * 10 + (c - '0');
        } else if (c == ';' || c == ':') {
            if (np < 3) np++;
            have = false;
        } else if (c >= 0x20 && c <= 0x3F) {
            continue; /* other parameter/intermediate bytes: skipped */
        } else if (c >= 0x40 && c <= 0x7E) {
            break;
        } else {
            return i; /* a control or 8-bit byte inside the sequence: give up on it, keep the byte */
        }
        if (i >= SEQ_MAX) return i + 1;
    }
    if (i >= len) return len >= SEQ_MAX ? len : 0;
    unsigned char fin = b[i];
    (void)have;
    if (lt && (fin == 'M' || fin == 'm')) {
        int code = p[0];
        ev->key = TB_K_MOUSE;
        ev->x = p[1] > 0 ? p[1] - 1 : 0;
        ev->y = p[2] > 0 ? p[2] - 1 : 0;
        ev->mods = ((code & 4) ? TB_MOD_SHIFT : 0) | ((code & 8) ? TB_MOD_ALT : 0) | ((code & 16) ? TB_MOD_CTRL : 0);
        if (code & 64) {
            ev->mouse = (code & 1) ? TB_M_WHEEL_DOWN : TB_M_WHEEL_UP;
            ev->button = 0;
            if (fin == 'm') ev->key = TB_K_NONE; /* wheels never release */
        } else {
            ev->button = code & 3;
            ev->mouse = fin == 'm' ? TB_M_RELEASE : (code & 32) ? TB_M_DRAG : TB_M_PRESS;
        }
    } else if (lt) {
        /* some other private sequence: dropped */
    } else if (fin == 'I' && np == 0 && !have) {
        ev->key = TB_K_FOCUS_IN;
    } else if (fin == 'O' && np == 0 && !have) {
        ev->key = TB_K_FOCUS_OUT;
    } else if (fin == '~') {
        ev->key = tilde_key(p[0]);
        ev->mods = mods_of(p[1]);
    } else {
        ev->key = letter_key(fin);
        ev->mods = mods_of(p[1]);
        if (fin == 'Z') ev->mods |= TB_MOD_SHIFT;
    }
    return i + 1;
}

/* One UTF-8 character at b. Returns bytes used, 0 = incomplete; an invalid byte is used up and dropped. */
static size_t parse_utf8(const unsigned char *b, size_t len, tb_event *ev)
{
    size_t n;
    uint32_t c, min;
    if (b[0] >= 0xC2 && b[0] <= 0xDF) { n = 2; c = b[0] & 0x1Fu; min = 0x80; }
    else if (b[0] >= 0xE0 && b[0] <= 0xEF) { n = 3; c = b[0] & 0x0Fu; min = 0x800; }
    else if (b[0] >= 0xF0 && b[0] <= 0xF4) { n = 4; c = b[0] & 0x07u; min = 0x10000; }
    else return 1;
    for (size_t i = 1; i < n; i++) {
        if (i >= len) return 0;
        if ((b[i] & 0xC0) != 0x80) return i; /* the bad byte is looked at again as a new start */
        c = (c << 6) | (b[i] & 0x3Fu);
    }
    if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return n;
    set_char(ev, c, b, n);
    return n;
}

static size_t parse_one(const unsigned char *b, size_t len, bool flush, tb_event *ev)
{
    unsigned char c = b[0];
    if (c == 0x1B) {
        if (len == 1) {
            if (!flush) return 0;
            ev->key = TB_K_ESC;
            return 1;
        }
        if (b[1] == '[') return parse_csi(b, len, ev);
        if (b[1] == 'O') {
            if (len < 3) return 0;
            ev->key = letter_key(b[2]);
            if (b[2] < 'A' || b[2] > 'S') ev->key = TB_K_NONE;
            return 3;
        }
        if (b[1] == 0x1B) { /* Esc Esc: the first is an Esc key */
            ev->key = TB_K_ESC;
            return 1;
        }
        /* Alt + a key: the key after the ESC, with the Alt bit */
        size_t n = parse_one(b + 1, len - 1, flush, ev);
        if (n == 0) return 0;
        if (ev->key == TB_K_CHAR) ev->mods |= TB_MOD_ALT;
        return n + 1;
    }
    if (c == '\r' || c == '\n') { ev->key = TB_K_ENTER; return 1; }
    if (c == '\t') { ev->key = TB_K_TAB; return 1; }
    if (c == 0x7F || c == 0x08) { ev->key = TB_K_BACKSPACE; return 1; }
    if (c == 0) { set_char(ev, ' ', (const unsigned char *)" ", 1); ev->mods = TB_MOD_CTRL; return 1; }
    if (c < 0x1B) { /* Ctrl+A..Z (Tab, Enter and Backspace handled above) */
        unsigned char l = (unsigned char)('a' + c - 1);
        set_char(ev, l, &l, 1);
        ev->mods = TB_MOD_CTRL;
        return 1;
    }
    if (c < 0x20) return 1; /* 0x1C..0x1F: nothing we use */
    if (c < 0x7F) { set_char(ev, c, &c, 1); return 1; }
    return parse_utf8(b, len, ev);
}

bool tb_input_next(tb_input *in, tb_event *ev, bool flush)
{
    while (in->len > 0) {
        memset(ev, 0, sizeof *ev);
        size_t n = parse_one(in->buf, in->len, flush, ev);
        if (n == 0) {
            if (!flush) return false;
            in->len = 0; /* a half sequence that never finished: dropped */
            return false;
        }
        eat(in, n);
        if (ev->key != TB_K_NONE) return true;
    }
    return false;
}
