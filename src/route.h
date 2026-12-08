/* route: what gets plugged into what. A pure function of the sound graph (nodes, ports, links as PipeWire
 * lists them) and the settings: which microphone feeds the mic input, which playing apps are "the call",
 * which are the other sounds, and the links that follow from it. The engine only carries the plan out. */
#ifndef TB_ROUTE_H
#define TB_ROUTE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "conf.h"

#define TB_MAX_WANT 192
#define TB_MAX_APPS 24
#define TB_MAX_SOURCES 24

enum tb_node_kind { TB_NODE_NONE = 0, TB_NODE_SOURCE, TB_NODE_STREAM_OUT, TB_NODE_STREAM_IN };

typedef struct {
    uint32_t id;
    enum tb_node_kind kind;
    char name[128];    /* node.name */
    char desc[128];    /* node.description */
    char app_name[96]; /* application.name */
    char binary[64];   /* application.process.binary */
    char portal[96];   /* pipewire.access.portal.app_id (a sandboxed app) */
    char hint[64];     /* a better name found in the process' command line (Electron apps all say Chromium) */
    long long pid;     /* application.process.id, 0 = unknown */
    bool loop;         /* node.link-group: one end of a loopback or filter chain, not an app */
    bool meter;        /* stream.monitor: a level meter, not a listener */
    bool hidden;       /* tapebox.ignore: it asked to be left out (the recorder's own player) */
    bool passive;      /* node.passive: it listens without keeping what it listens to awake */
    bool known;        /* its full properties have arrived (streams) */
    bool bt_loop;      /* bluez5.loopback: a Bluetooth headset's microphone, silent until something captures it */
} tb_node;

typedef struct {
    uint32_t id, node;
    bool output;
    bool monitor;     /* port.monitor: a copy of what goes into the node */
    char channel[12]; /* audio.channel: FL, FR, MONO... "" when not said */
    uint32_t index;   /* port.id inside its node */
    char name[40];    /* port.name (how the engine finds its own inputs) */
} tb_port;

typedef struct {
    uint32_t id, out_node, out_port, in_node, in_port;
} tb_link;

typedef struct {
    const tb_node *nodes;
    int nnodes;
    const tb_port *ports;
    int nports;
    const tb_link *links;
    int nlinks;
    uint32_t self;               /* our node, 0 = not there yet */
    uint32_t in_port[TB_NCH][2]; /* our inputs (left, right), 0 = not there yet */
    const char *default_source;  /* node.name of the session's default microphone, "" unknown */
} tb_graph;

typedef struct {
    uint32_t out_port, in_port;
    bool passive; /* asked for (PipeWire before 1.6 honours it, later ones decide by themselves) */
} tb_want;

typedef struct {
    char id[96];    /* what call.apps lists */
    char label[96];
    int channel;    /* TB_CH_CALL or TB_CH_OTHER */
    bool on_mic;    /* it listens to a microphone right now */
    bool pinned;    /* in call.apps */
    int streams;    /* 0: only remembered (pinned), not playing */
} tb_app;

typedef struct {
    char name[128], label[128];
    bool is_default;
} tb_source;

typedef struct {
    tb_want want[TB_MAX_WANT];
    int nwant;
    tb_app apps[TB_MAX_APPS];
    int napps;
    tb_source sources[TB_MAX_SOURCES];
    int nsources;
    char mic_name[128], mic_label[128]; /* the microphone in use, "" = none */
    bool mic_present;
    int feeding[TB_NCH]; /* nodes plugged into each input */
    bool truncated;      /* more than fits: some sound is left out */
    /* the microphone plugged in is a Bluetooth headset's: the engine keeps a capture stream of its own on it
     * (tapebox-mic-wake), which the session manager links and takes as the sign to switch the headset to
     * its microphone profile. Our own node is not enough: it is no stream the session manager knows, and
     * it listens to many nodes at once. */
    bool wake;
} tb_plan;

/* How much is plugged in. Somebody only looking at the meters must not be the one who opens the microphone
 * (the microphone-in-use light, a headset that wakes up, a voice changer playing your voice back to you):
 * then it is plugged in only while an app has it open anyway (a call), and its meter moves then. A recording
 * opens it. (A passive link would not do: once the recorder runs for the sound of any app, PipeWire wakes
 * everything that feeds it, passive or not.) */
enum tb_plug {
    TB_PLUG_NONE = 0, /* nothing (the lists are still made) */
    TB_PLUG_WATCH,    /* what plays, and the microphone while an app listens to it */
    TB_PLUG_RECORD,   /* everything */
};
void tb_route(const tb_graph *g, const tb_settings *s, enum tb_plug plug, tb_plan *out);

/* which of our two sides a source port feeds: bit 0 left, bit 1 right. nports: output ports of its node. */
unsigned tb_port_sides(const char *channel, uint32_t index, int nports);
void tb_app_id(const tb_node *n, char *out, size_t len);
void tb_app_label(const tb_node *n, char *out, size_t len);
/* two streams of one program have the same key; "" when the stream says nothing about its program */
void tb_app_key(const tb_node *n, char *out, size_t len);
/* args: a command line as /proc/PID/cmdline has it (NUL between words). A name for an Electron/Chromium app. */
bool tb_hint_from_cmdline(const char *args, size_t len, char *out, size_t n);
/* does application.name say nothing (every Electron app is "Chromium")? */
bool tb_generic_app_name(const char *app_name);

typedef struct {
    uint32_t out_port, in_port;
} tb_pair;
/* what to make (indices into want) and what to drop (indices into have) */
void tb_route_diff(const tb_want *want, int nwant, const tb_pair *have, int nhave, int *make, int *nmake, int *drop,
                   int *ndrop);

#endif
