#include "route.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "util.h"

unsigned tb_port_sides(const char *channel, uint32_t index, int nports)
{
    static const char *const left[] = {"FL", "RL", "SL", "FLC", "TFL", "TRL", "TSL", "FLW", "FLH", "RLC", "BLC"};
    static const char *const right[] = {"FR", "RR", "SR", "FRC", "TFR", "TRR", "TSR", "FRW", "FRH", "RRC", "BRC"};
    if (nports <= 1) return 3;
    if (channel && *channel) {
        for (size_t i = 0; i < TB_LEN(left); i++)
            if (strcmp(channel, left[i]) == 0) return 1;
        for (size_t i = 0; i < TB_LEN(right); i++)
            if (strcmp(channel, right[i]) == 0) return 2;
        if (strncmp(channel, "AUX", 3) != 0 && strcmp(channel, "UNK") != 0) return 3; /* MONO, FC, LFE, RC, TC... */
    }
    return index % 2 == 0 ? 1 : 2;
}

bool tb_generic_app_name(const char *app_name)
{
    static const char *const generic[] = {"Chromium", "Chromium input", "Electron", "electron", "WEBRTC VoiceEngine"};
    for (size_t i = 0; i < TB_LEN(generic); i++)
        if (tb_streq(app_name, generic[i])) return true;
    return false;
}

static void base_name(const char *path, size_t len, char *out, size_t n)
{
    while (len > 0 && path[len - 1] == '/') len--;
    size_t start = len;
    while (start > 0 && path[start - 1] != '/') start--;
    size_t k = len - start;
    if (k >= n) k = n - 1;
    memcpy(out, path + start, k);
    out[k] = '\0';
}

bool tb_hint_from_cmdline(const char *args, size_t len, char *out, size_t n)
{
    static const char key[] = "--user-data-dir=";
    char found[64] = "";
    if (n == 0) return false;
    out[0] = '\0';
    for (size_t at = 0; at < len;) {
        size_t wl = strnlen(args + at, len - at);
        const char *w = args + at;
        if (wl > sizeof key - 1 && memcmp(w, key, sizeof key - 1) == 0) {
            base_name(w + sizeof key - 1, wl - (sizeof key - 1), found, sizeof found);
            break; /* the profile folder names the app best */
        }
        if (!found[0] && wl > 5 && memcmp(w + wl - 5, ".asar", 5) == 0) {
            size_t cut = wl;
            while (cut > 0 && w[cut - 1] != '/') cut--; /* .../vesktop/app.asar -> vesktop */
            if (cut > 1) base_name(w, cut - 1, found, sizeof found);
        }
        at += wl + 1;
    }
    if (!found[0] || found[0] == '.' || tb_strcaseeq(found, "default") || tb_strcaseeq(found, "resources")) return false;
    found[0] = (char)toupper((unsigned char)found[0]);
    return tb_copy(out, n, found);
}

void tb_app_id(const tb_node *n, char *out, size_t len)
{
    const char *id = n->binary[0] ? n->binary : n->app_name[0] ? n->app_name : n->name;
    char tmp[96];
    tb_copy(tmp, sizeof tmp, id);
    for (char *p = tmp; *p; p++)
        if (*p == ',') *p = ' '; /* the id goes in a comma list */
    tb_copy(out, len, tmp);
}

void tb_app_label(const tb_node *n, char *out, size_t len)
{
    if (n->hint[0]) {
        tb_copy(out, len, n->hint);
        return;
    }
    const char *label = n->app_name[0] ? n->app_name : n->binary[0] ? n->binary : n->desc[0] ? n->desc : n->name;
    tb_copy(out, len, label);
    size_t l = strlen(out);
    if (l > 6 && strcmp(out + l - 6, " input") == 0) out[l - 6] = '\0'; /* "Chromium input" is Chromium's microphone side */
}

void tb_app_key(const tb_node *n, char *out, size_t len)
{
    if (len == 0) return;
    out[0] = '\0';
    if (n->portal[0])
        snprintf(out, len, "portal:%s", n->portal);
    else if (n->binary[0] && n->pid > 0)
        snprintf(out, len, "%s:%lld", n->binary, n->pid);
    else if (n->pid > 0)
        snprintf(out, len, "pid:%lld", n->pid);
    else if (n->binary[0])
        snprintf(out, len, "bin:%s", n->binary);
}

static bool ignored(const tb_node *n, const tb_settings *s)
{
    char id[96];
    if (n->loop || n->hidden) return true;
    tb_app_id(n, id, sizeof id);
    return tb_list_glob(s->ignore, n->name) || tb_list_glob(s->ignore, id);
}

static const tb_node *node_by_id(const tb_graph *g, uint32_t id)
{
    for (int i = 0; i < g->nnodes; i++)
        if (g->nodes[i].id == id) return &g->nodes[i];
    return NULL;
}

static const tb_port *port_by_id(const tb_graph *g, uint32_t id)
{
    for (int i = 0; i < g->nports; i++)
        if (g->ports[i].id == id) return &g->ports[i];
    return NULL;
}

/* plug every sound output of a node into one of our inputs; returns whether anything was */
static bool plug(const tb_graph *g, const tb_node *n, int ch, bool passive, tb_plan *out)
{
    int count = 0;
    bool any = false;
    for (int i = 0; i < g->nports; i++)
        if (g->ports[i].node == n->id && g->ports[i].output && !g->ports[i].monitor) count++;
    for (int i = 0; i < g->nports; i++) {
        const tb_port *p = &g->ports[i];
        if (p->node != n->id || !p->output || p->monitor) continue;
        unsigned sides = tb_port_sides(p->channel, p->index, count);
        for (int side = 0; side < 2; side++) {
            if (!(sides & (1u << side)) || !g->in_port[ch][side]) continue;
            if (out->nwant >= TB_MAX_WANT) {
                out->truncated = true;
                return any;
            }
            out->want[out->nwant++] = (tb_want){p->id, g->in_port[ch][side], passive};
            any = true;
        }
    }
    return any;
}

/* is this capture stream listening to a real microphone (a source's own port, not a monitor of what plays)? */
static bool hears_a_source(const tb_graph *g, const tb_node *n)
{
    for (int i = 0; i < g->nlinks; i++) {
        const tb_link *l = &g->links[i];
        if (l->in_node != n->id) continue;
        const tb_node *from = node_by_id(g, l->out_node);
        const tb_port *port = port_by_id(g, l->out_port);
        if (from && from->kind == TB_NODE_SOURCE && !(port && port->monitor)) return true;
    }
    return false;
}

/* does an app have this microphone open (a capture stream that keeps it awake, not ours, not a meter)? */
static bool in_use(const tb_graph *g, const tb_node *mic, const tb_settings *s)
{
    for (int i = 0; i < g->nlinks; i++) {
        const tb_link *l = &g->links[i];
        if (l->out_node != mic->id || l->in_node == g->self) continue;
        const tb_port *port = port_by_id(g, l->out_port);
        const tb_node *to = node_by_id(g, l->in_node);
        if ((port && port->monitor) || !to || to->kind != TB_NODE_STREAM_IN) continue;
        if (to->known && !to->meter && !to->passive && !ignored(to, s)) return true;
    }
    return false;
}

static tb_app *app_slot(tb_plan *out, const char *id)
{
    for (int i = 0; i < out->napps; i++)
        if (strcmp(out->apps[i].id, id) == 0) return &out->apps[i];
    if (out->napps >= TB_MAX_APPS) {
        out->truncated = true;
        return NULL;
    }
    tb_app *a = &out->apps[out->napps++];
    memset(a, 0, sizeof *a);
    tb_copy(a->id, sizeof a->id, id);
    tb_copy(a->label, sizeof a->label, id);
    a->channel = TB_CH_OTHER;
    return a;
}

void tb_route(const tb_graph *g, const tb_settings *s, enum tb_plug mode, tb_plan *out)
{
    const bool active = mode != TB_PLUG_NONE;
    memset(out, 0, sizeof *out);
    const char *def = g->default_source ? g->default_source : "";

    /* the microphones, and the one in use */
    const char *mic = s->mic_source;
    if (tb_streq(mic, "none"))
        mic = "";
    else if (tb_streq(mic, "default") || !*mic)
        mic = def;
    tb_copy(out->mic_name, sizeof out->mic_name, mic);
    tb_copy(out->mic_label, sizeof out->mic_label, mic);
    for (int i = 0; i < g->nnodes; i++) {
        const tb_node *n = &g->nodes[i];
        if (n->kind != TB_NODE_SOURCE || n->id == g->self) continue;
        if (out->nsources < TB_MAX_SOURCES) {
            tb_source *src = &out->sources[out->nsources++];
            tb_copy(src->name, sizeof src->name, n->name);
            tb_copy(src->label, sizeof src->label, n->desc[0] ? n->desc : n->name);
            src->is_default = *def && strcmp(n->name, def) == 0;
        }
        if (*mic && strcmp(n->name, mic) == 0 && !out->mic_present) {
            out->mic_present = true;
            tb_copy(out->mic_label, sizeof out->mic_label, n->desc[0] ? n->desc : n->name);
            bool open = mode == TB_PLUG_RECORD || (mode == TB_PLUG_WATCH && in_use(g, n, s));
            if (open && plug(g, n, TB_CH_MIC, false, out)) {
                out->feeding[TB_CH_MIC]++;
                out->wake = n->bt_loop;
            }
        }
    }

    /* the programs that listen to a microphone right now */
    char on_mic[TB_MAX_APPS][128];
    int non_mic = 0;
    for (int i = 0; i < g->nnodes; i++) {
        const tb_node *n = &g->nodes[i];
        char key[128];
        if (n->kind != TB_NODE_STREAM_IN || n->id == g->self || !n->known || n->meter || ignored(n, s)) continue;
        tb_app_key(n, key, sizeof key);
        if (!key[0] || !hears_a_source(g, n)) continue;
        bool seen = false;
        for (int k = 0; k < non_mic; k++)
            if (strcmp(on_mic[k], key) == 0) seen = true;
        if (!seen && non_mic < TB_MAX_APPS) tb_copy(on_mic[non_mic++], sizeof on_mic[0], key);
    }

    /* what plays: the call, or the other sounds */
    for (int i = 0; i < g->nnodes; i++) {
        const tb_node *n = &g->nodes[i];
        char id[96], key[128];
        if (n->kind != TB_NODE_STREAM_OUT || n->id == g->self || !n->known || ignored(n, s)) continue;
        tb_app_id(n, id, sizeof id);
        tb_app_key(n, key, sizeof key);
        bool listening = false;
        for (int k = 0; key[0] && k < non_mic; k++)
            if (strcmp(on_mic[k], key) == 0) listening = true;
        bool pinned = tb_list_has(s->call_apps, id);
        int ch = pinned || (s->call_auto && listening) ? TB_CH_CALL : TB_CH_OTHER;
        tb_app *a = app_slot(out, id);
        if (a) {
            if (a->streams == 0 || n->hint[0]) tb_app_label(n, a->label, sizeof a->label);
            a->streams++;
            a->pinned = pinned;
            if (listening) a->on_mic = true;
            if (ch == TB_CH_CALL) a->channel = TB_CH_CALL;
        }
        if (active && plug(g, n, ch, true, out)) out->feeding[ch]++;
    }

    /* pinned apps that are not playing stay listed, so they can be unpinned */
    char item[96];
    const char *cur = s->call_apps;
    while (*cur) {
        size_t k = 0;
        while (*cur == ',' || *cur == ' ') cur++;
        while (*cur && *cur != ',') {
            if (k + 1 < sizeof item) item[k++] = *cur;
            cur++;
        }
        while (k > 0 && item[k - 1] == ' ') k--;
        item[k] = '\0';
        if (!item[0]) continue;
        tb_app *a = app_slot(out, item);
        if (a && a->streams == 0) {
            a->pinned = true;
            a->channel = TB_CH_CALL;
        }
    }
}

void tb_route_diff(const tb_want *want, int nwant, const tb_pair *have, int nhave, int *make, int *nmake, int *drop,
                   int *ndrop)
{
    *nmake = 0;
    *ndrop = 0;
    for (int i = 0; i < nwant; i++) {
        bool there = false;
        for (int k = 0; k < nhave && !there; k++)
            there = have[k].out_port == want[i].out_port && have[k].in_port == want[i].in_port;
        for (int k = 0; k < i && !there; k++) /* the same pair asked twice is made once */
            there = want[k].out_port == want[i].out_port && want[k].in_port == want[i].in_port;
        if (!there) make[(*nmake)++] = i;
    }
    for (int k = 0; k < nhave; k++) {
        bool wanted = false;
        for (int i = 0; i < nwant && !wanted; i++)
            wanted = have[k].out_port == want[i].out_port && have[k].in_port == want[i].in_port;
        if (!wanted) drop[(*ndrop)++] = k;
    }
}
