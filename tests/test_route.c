#include <stdio.h>
#include <string.h>

#include "check.h"
#include "route.h"
#include "util.h"

/* a small world to route: the live graph this was written against (a Discord call through an Electron
 * client, a virtual microphone, a system sounds daemon, a loopback), rebuilt by hand */
static tb_node nodes[64];
static tb_port ports[400];
static tb_link links[64];
static int nn, np, nl;
static uint32_t next_id;

static tb_node *node(enum tb_node_kind kind, const char *name, const char *app, const char *binary, long long pid)
{
    tb_node *n = &nodes[nn++];
    memset(n, 0, sizeof *n);
    n->id = ++next_id;
    n->kind = kind;
    n->known = true;
    tb_copy(n->name, sizeof n->name, name);
    tb_copy(n->app_name, sizeof n->app_name, app);
    tb_copy(n->binary, sizeof n->binary, binary);
    n->pid = pid;
    return n;
}

static uint32_t port(const tb_node *n, bool output, const char *channel, bool monitor)
{
    tb_port *p = &ports[np++];
    memset(p, 0, sizeof *p);
    p->id = ++next_id;
    p->node = n->id;
    p->output = output;
    p->monitor = monitor;
    tb_copy(p->channel, sizeof p->channel, channel);
    for (int i = 0; i < np - 1; i++)
        if (ports[i].node == n->id && ports[i].output == output) p->index++;
    return p->id;
}

static void link_(uint32_t out_node, uint32_t out_port, uint32_t in_node, uint32_t in_port)
{
    links[nl++] = (tb_link){++next_id, out_node, out_port, in_node, in_port};
}

static bool wants(const tb_plan *p, uint32_t out_port, uint32_t in_port, int passive)
{
    for (int i = 0; i < p->nwant; i++)
        if (p->want[i].out_port == out_port && p->want[i].in_port == in_port && (passive < 0 || p->want[i].passive == (passive != 0)))
            return true;
    return false;
}

static const tb_app *app(const tb_plan *p, const char *id)
{
    for (int i = 0; i < p->napps; i++)
        if (strcmp(p->apps[i].id, id) == 0) return &p->apps[i];
    return NULL;
}

int main(void)
{
    /* sides */
    CHECK(tb_port_sides("FL", 0, 2) == 1 && tb_port_sides("FR", 1, 2) == 2);
    CHECK(tb_port_sides("MONO", 0, 1) == 3 && tb_port_sides("FL", 0, 1) == 3); /* a lone port is both sides */
    CHECK(tb_port_sides("FC", 2, 6) == 3 && tb_port_sides("LFE", 3, 6) == 3);
    CHECK(tb_port_sides("RL", 4, 6) == 1 && tb_port_sides("RR", 5, 6) == 2 && tb_port_sides("SL", 6, 8) == 1);
    CHECK(tb_port_sides("AUX0", 0, 4) == 1 && tb_port_sides("AUX1", 1, 4) == 2 && tb_port_sides("AUX2", 2, 4) == 1);
    CHECK(tb_port_sides("", 0, 2) == 1 && tb_port_sides("", 1, 2) == 2 && tb_port_sides(NULL, 3, 4) == 2);
    CHECK(tb_port_sides("UNK", 1, 2) == 2);

    /* names out of command lines */
    char out[64];
    static const char electron[] = "/proc/self/exe\0--type=utility\0--user-data-dir=/home/u/.config/vesktop\0--lang=en-US";
    CHECK(tb_hint_from_cmdline(electron, sizeof electron, out, sizeof out) && strcmp(out, "Vesktop") == 0);
    static const char asar[] = "/usr/lib/electron40/electron\0/usr/lib/signal/app.asar\0--flag";
    CHECK(tb_hint_from_cmdline(asar, sizeof asar, out, sizeof out) && strcmp(out, "Signal") == 0);
    static const char both[] = "electron\0/opt/a/app.asar\0--user-data-dir=/x/element/";
    CHECK(tb_hint_from_cmdline(both, sizeof both, out, sizeof out) && strcmp(out, "Element") == 0); /* the profile wins */
    static const char plain[] = "/usr/bin/chromium\0--some-flag";
    CHECK(!tb_hint_from_cmdline(plain, sizeof plain, out, sizeof out) && out[0] == '\0');
    static const char dflt[] = "x\0--user-data-dir=/x/Default";
    CHECK(!tb_hint_from_cmdline(dflt, sizeof dflt, out, sizeof out));
    static const char unterminated[] = {'a', 'b', '.', 'a', 's', 'a', 'r'};
    CHECK(!tb_hint_from_cmdline(unterminated, sizeof unterminated, out, sizeof out)); /* no folder before it */
    CHECK(!tb_hint_from_cmdline("", 0, out, sizeof out));
    CHECK(tb_generic_app_name("Chromium") && tb_generic_app_name("Chromium input") && !tb_generic_app_name("Firefox"));

    /* who a stream belongs to */
    tb_node n;
    memset(&n, 0, sizeof n);
    tb_copy(n.name, sizeof n.name, "Chromium input");
    tb_copy(n.app_name, sizeof n.app_name, "Chromium input");
    tb_copy(n.binary, sizeof n.binary, "electron");
    n.pid = 19685;
    char id[96], label[96], key[128];
    tb_app_id(&n, id, sizeof id);
    tb_app_label(&n, label, sizeof label);
    tb_app_key(&n, key, sizeof key);
    CHECK(strcmp(id, "electron") == 0 && strcmp(label, "Chromium") == 0 && strcmp(key, "electron:19685") == 0);
    tb_copy(n.hint, sizeof n.hint, "Vesktop");
    tb_app_label(&n, label, sizeof label);
    CHECK(strcmp(label, "Vesktop") == 0);
    tb_copy(n.portal, sizeof n.portal, "org.example.Chat");
    n.pid = 2; /* a sandbox's own numbering: useless, the portal id is the program */
    tb_app_key(&n, key, sizeof key);
    CHECK(strcmp(key, "portal:org.example.Chat") == 0);
    memset(&n, 0, sizeof n);
    tb_copy(n.name, sizeof n.name, "voicefx,monitor");
    tb_app_id(&n, id, sizeof id);
    tb_app_key(&n, key, sizeof key);
    CHECK(strcmp(id, "voicefx monitor") == 0 && key[0] == '\0'); /* no comma in an id; says nothing about its program */

    /* ---- the world */
    tb_node *self = node(TB_NODE_NONE, "tapebox", "tapebox", "", 0);
    uint32_t in_port[TB_NCH][2];
    for (int ch = 0; ch < TB_NCH; ch++)
        for (int side = 0; side < 2; side++) in_port[ch][side] = port(self, false, side ? "FR" : "FL", false);
    tb_node *vmic = node(TB_NODE_SOURCE, "voicefx_mic", "", "", 0);
    tb_copy(vmic->desc, sizeof vmic->desc, "Voice FX Mic");
    uint32_t vmic_out = port(vmic, true, "MONO", false);
    tb_node *usb = node(TB_NODE_SOURCE, "alsa_input.usb", "", "", 0);
    uint32_t usb_l = port(usb, true, "FL", false), usb_r = port(usb, true, "FR", false);
    tb_node *call_out = node(TB_NODE_STREAM_OUT, "Chromium", "Chromium", "electron", 19685);
    tb_copy(call_out->hint, sizeof call_out->hint, "Vesktop");
    uint32_t call_l = port(call_out, true, "FL", false), call_r = port(call_out, true, "FR", false);
    tb_node *call_in = node(TB_NODE_STREAM_IN, "Chromium input", "Chromium input", "electron", 19685);
    uint32_t call_in_port = port(call_in, false, "MONO", false);
    uint32_t call_in_mon = port(call_in, true, "MONO", true);
    link_(vmic->id, vmic_out, call_in->id, call_in_port);
    tb_node *sfx = node(TB_NODE_STREAM_OUT, "sfxd", "sfxd", "sfxd", 19879);
    uint32_t sfx_l = port(sfx, true, "FL", false), sfx_r = port(sfx, true, "FR", false);
    tb_node *daemon_in = node(TB_NODE_STREAM_IN, "voicefx_capture", "", "", 0); /* a daemon on the real mic */
    uint32_t daemon_in_port = port(daemon_in, false, "FL", false);
    link_(usb->id, usb_l, daemon_in->id, daemon_in_port);
    tb_node *daemon_out = node(TB_NODE_STREAM_OUT, "voicefx_monitor", "", "", 0);
    uint32_t daemon_l = port(daemon_out, true, "FL", false);
    port(daemon_out, true, "FR", false);
    tb_node *loop = node(TB_NODE_STREAM_OUT, "output.loop", "loopy", "pipewire", 77);
    loop->loop = true;
    uint32_t loop_l = port(loop, true, "FL", false);
    port(loop, true, "FR", false);

    tb_settings s;
    tb_settings_defaults(&s, "/h", NULL, NULL);
    tb_graph g = {.nodes = nodes, .nnodes = nn, .ports = ports, .nports = np, .links = links, .nlinks = nl, .self = self->id,
                  .default_source = "voicefx_mic"};
    memcpy(g.in_port, in_port, sizeof in_port);
    static tb_plan p;

    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    /* the default microphone, mono on both sides, kept awake */
    CHECK(p.mic_present && strcmp(p.mic_name, "voicefx_mic") == 0 && strcmp(p.mic_label, "Voice FX Mic") == 0);
    CHECK(wants(&p, vmic_out, in_port[TB_CH_MIC][0], 0) && wants(&p, vmic_out, in_port[TB_CH_MIC][1], 0));
    CHECK(!wants(&p, usb_l, in_port[TB_CH_MIC][0], -1));
    CHECK(p.nsources == 2 && p.sources[0].is_default && !p.sources[1].is_default);
    /* the app on the microphone is the call: left to left, right to right, passive */
    CHECK(wants(&p, call_l, in_port[TB_CH_CALL][0], 1) && wants(&p, call_r, in_port[TB_CH_CALL][1], 1));
    CHECK(!wants(&p, call_l, in_port[TB_CH_CALL][1], -1) && !wants(&p, call_in_mon, in_port[TB_CH_CALL][0], -1));
    /* the rest is the other sounds; a loopback is nobody; the daemon without a program name is not "on the mic" */
    CHECK(wants(&p, sfx_l, in_port[TB_CH_OTHER][0], 1) && wants(&p, sfx_r, in_port[TB_CH_OTHER][1], 1));
    CHECK(wants(&p, daemon_l, in_port[TB_CH_OTHER][0], 1));
    CHECK(!wants(&p, loop_l, in_port[TB_CH_OTHER][0], -1) && !wants(&p, loop_l, in_port[TB_CH_CALL][0], -1));
    CHECK(p.feeding[TB_CH_MIC] == 1 && p.feeding[TB_CH_CALL] == 1 && p.feeding[TB_CH_OTHER] == 2 && !p.truncated);
    CHECK(p.nwant == 2 + 2 + 2 + 2);
    const tb_app *a = app(&p, "electron");
    CHECK(a && strcmp(a->label, "Vesktop") == 0 && a->channel == TB_CH_CALL && a->on_mic && !a->pinned && a->streams == 1);
    a = app(&p, "sfxd");
    CHECK(a && a->channel == TB_CH_OTHER && !a->on_mic);
    CHECK(app(&p, "pipewire") == NULL && p.napps == 3);

    /* nobody listens (no window, no recording): nothing is plugged in, the lists are still there */
    tb_route(&g, &s, TB_PLUG_NONE, &p);
    CHECK(p.nwant == 0 && p.napps == 3 && p.mic_present && p.feeding[TB_CH_CALL] == 0);
    a = app(&p, "electron");
    CHECK(a && a->channel == TB_CH_CALL);

    /* somebody only looks at the meters: the microphone is plugged in because the call app has it open... */
    tb_route(&g, &s, TB_PLUG_WATCH, &p);
    CHECK(wants(&p, vmic_out, in_port[TB_CH_MIC][0], 0) && wants(&p, vmic_out, in_port[TB_CH_MIC][1], 0));
    CHECK(wants(&p, call_l, in_port[TB_CH_CALL][0], 1) && wants(&p, sfx_l, in_port[TB_CH_OTHER][0], 1));
    CHECK(p.nwant == 2 + 2 + 2 + 2 && p.feeding[TB_CH_MIC] == 1);
    /* ...and one that nobody has open is left asleep: looking at the meters must not be what wakes it. The
     * daemon on the USB microphone says nothing about its program, but it does keep that microphone open. */
    tb_copy(s.mic_source, sizeof s.mic_source, "alsa_input.usb");
    tb_route(&g, &s, TB_PLUG_WATCH, &p);
    CHECK(p.mic_present && p.feeding[TB_CH_MIC] == 1 && wants(&p, usb_l, in_port[TB_CH_MIC][0], 0));
    daemon_in->passive = true; /* a listener that does not keep it awake */
    tb_route(&g, &s, TB_PLUG_WATCH, &p);
    CHECK(p.mic_present && p.feeding[TB_CH_MIC] == 0 && !wants(&p, usb_l, in_port[TB_CH_MIC][0], -1));
    CHECK(p.nwant == 2 + 2 + 2 && p.feeding[TB_CH_CALL] == 1); /* the rest is plugged in all the same */
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(p.feeding[TB_CH_MIC] == 1 && wants(&p, usb_l, in_port[TB_CH_MIC][0], 0)); /* a recording opens it */
    daemon_in->passive = false;
    daemon_in->meter = true; /* a level meter is nobody either */
    tb_route(&g, &s, TB_PLUG_WATCH, &p);
    CHECK(p.feeding[TB_CH_MIC] == 0);
    daemon_in->meter = false;
    tb_copy(s.ignore, sizeof s.ignore, "voicefx_*"); /* nor is what this setup ignores */
    tb_route(&g, &s, TB_PLUG_WATCH, &p);
    CHECK(p.feeding[TB_CH_MIC] == 0);
    s.ignore[0] = '\0';
    link_(usb->id, usb_l, self->id, in_port[TB_CH_MIC][0]); /* our own link does not count as somebody */
    g.nlinks = nl;
    daemon_in->passive = true;
    tb_route(&g, &s, TB_PLUG_WATCH, &p);
    CHECK(p.feeding[TB_CH_MIC] == 0);
    daemon_in->passive = false;
    nl--;
    g.nlinks = nl;
    tb_copy(s.mic_source, sizeof s.mic_source, "default");

    /* a stream that asks to be left out (the recorder's own player) is nobody: no app, no sound */
    sfx->hidden = true;
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(!wants(&p, sfx_l, in_port[TB_CH_OTHER][0], -1) && app(&p, "sfxd") == NULL && p.napps == 2);
    CHECK(p.feeding[TB_CH_OTHER] == 1);
    sfx->hidden = false;

    /* this setup's ignore list takes the daemon's echo out */
    tb_copy(s.ignore, sizeof s.ignore, "voicefx_*");
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(!wants(&p, daemon_l, in_port[TB_CH_OTHER][0], -1) && p.feeding[TB_CH_OTHER] == 1 && p.napps == 2);
    s.ignore[0] = '\0';

    /* another microphone by name; none; one that is not there */
    tb_copy(s.mic_source, sizeof s.mic_source, "alsa_input.usb");
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(wants(&p, usb_l, in_port[TB_CH_MIC][0], 0) && wants(&p, usb_r, in_port[TB_CH_MIC][1], 0));
    CHECK(!wants(&p, usb_l, in_port[TB_CH_MIC][1], -1) && !wants(&p, vmic_out, in_port[TB_CH_MIC][0], -1));
    tb_copy(s.mic_source, sizeof s.mic_source, "none");
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(!p.mic_present && p.mic_name[0] == '\0' && p.feeding[TB_CH_MIC] == 0);
    tb_copy(s.mic_source, sizeof s.mic_source, "unplugged_mic");
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(!p.mic_present && strcmp(p.mic_name, "unplugged_mic") == 0 && p.feeding[TB_CH_MIC] == 0);
    tb_copy(s.mic_source, sizeof s.mic_source, "default");
    g.default_source = "";
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(!p.mic_present && p.feeding[TB_CH_MIC] == 0); /* no session manager told us */
    g.default_source = "voicefx_mic";

    /* automatic off: the call app is one more sound; pinned: always the call */
    s.call_auto = false;
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(wants(&p, call_l, in_port[TB_CH_OTHER][0], 1) && p.feeding[TB_CH_CALL] == 0);
    a = app(&p, "electron");
    CHECK(a && a->channel == TB_CH_OTHER && a->on_mic);
    tb_copy(s.call_apps, sizeof s.call_apps, "sfxd, gone-app");
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(wants(&p, sfx_l, in_port[TB_CH_CALL][0], 1));
    a = app(&p, "sfxd");
    CHECK(a && a->channel == TB_CH_CALL && a->pinned);
    a = app(&p, "gone-app"); /* pinned but not playing: listed, so it can be unpinned */
    CHECK(a && a->pinned && a->streams == 0 && a->channel == TB_CH_CALL);
    s.call_auto = true;
    s.call_apps[0] = '\0';

    /* a level meter on the microphone does not make its program a call */
    tb_node *meter_in = node(TB_NODE_STREAM_IN, "pavucontrol", "Volume Control", "pavucontrol", 500);
    meter_in->meter = true;
    uint32_t meter_port = port(meter_in, false, "MONO", false);
    link_(vmic->id, vmic_out, meter_in->id, meter_port);
    tb_node *meter_out = node(TB_NODE_STREAM_OUT, "pavucontrol", "Volume Control", "pavucontrol", 500);
    uint32_t meter_out_l = port(meter_out, true, "FL", false);
    port(meter_out, true, "FR", false);
    /* a recorder that listens to what plays (a monitor port), not to a microphone, is not on a call either */
    tb_node *rec_in = node(TB_NODE_STREAM_IN, "recorder", "Recorder", "recorder", 600);
    uint32_t rec_port = port(rec_in, false, "MONO", false);
    link_(call_in->id, call_in_mon, rec_in->id, rec_port);
    tb_node *rec_out = node(TB_NODE_STREAM_OUT, "recorder", "Recorder", "recorder", 600);
    uint32_t rec_out_l = port(rec_out, true, "FL", false);
    port(rec_out, true, "FR", false);
    /* a stream whose properties have not arrived yet waits (it might be the call) */
    tb_node *young = node(TB_NODE_STREAM_OUT, "young", "", "", 0);
    young->known = false;
    uint32_t young_l = port(young, true, "FL", false);
    g.nnodes = nn;
    g.nports = np;
    g.nlinks = nl;
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(wants(&p, meter_out_l, in_port[TB_CH_OTHER][0], 1) && wants(&p, rec_out_l, in_port[TB_CH_OTHER][0], 1));
    CHECK(!wants(&p, young_l, in_port[TB_CH_OTHER][0], -1) && !wants(&p, young_l, in_port[TB_CH_CALL][0], -1));
    young->known = true;
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(wants(&p, young_l, in_port[TB_CH_OTHER][0], 1) && wants(&p, young_l, in_port[TB_CH_OTHER][1], 1)); /* one port: both sides */

    /* our own inputs not known yet: nothing to plug into, nothing asked */
    memset(g.in_port, 0, sizeof g.in_port);
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(p.nwant == 0 && p.feeding[TB_CH_MIC] == 0 && p.napps >= 3);
    memcpy(g.in_port, in_port, sizeof in_port);

    /* a Bluetooth headset's microphone (a bluez5.loopback source) needs a capture stream of its own on it, or
     * the session manager leaves the headset in its music profile, where that microphone is silent */
    int bt_nodes = nn, bt_ports = np, bt_links = nl;
    tb_node *bt = node(TB_NODE_SOURCE, "bluez_input.headset", "", "", 0);
    bt->bt_loop = true;
    uint32_t bt_out = port(bt, true, "MONO", false);
    g.nnodes = nn;
    g.nports = np;
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(!p.wake); /* the default microphone is not a headset */
    tb_copy(s.mic_source, sizeof s.mic_source, "bluez_input.headset");
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(p.wake && p.feeding[TB_CH_MIC] == 1 && wants(&p, bt_out, in_port[TB_CH_MIC][0], 0));
    tb_route(&g, &s, TB_PLUG_NONE, &p);
    CHECK(!p.wake && p.feeding[TB_CH_MIC] == 0);
    tb_route(&g, &s, TB_PLUG_WATCH, &p); /* nobody has it open: left in its music profile */
    CHECK(!p.wake && p.feeding[TB_CH_MIC] == 0);
    /* the wake stream is ours (tapebox.ignore): it is not an app on the microphone, so the meters alone do
     * not plug the headset in, and it does not make its program "the call" */
    tb_node *wake = node(TB_NODE_STREAM_IN, "tapebox-mic-wake", "tapebox", "tapebox", 4545);
    wake->hidden = true;
    uint32_t wake_in = port(wake, false, "MONO", false);
    link_(bt->id, bt_out, wake->id, wake_in);
    tb_node *same_prog = node(TB_NODE_STREAM_OUT, "tapebox-out", "tapebox", "tapebox", 4545);
    uint32_t same_prog_l = port(same_prog, true, "FL", false);
    g.nnodes = nn;
    g.nports = np;
    g.nlinks = nl;
    tb_route(&g, &s, TB_PLUG_WATCH, &p);
    CHECK(!p.wake && p.feeding[TB_CH_MIC] == 0 && !wants(&p, bt_out, in_port[TB_CH_MIC][0], -1));
    a = app(&p, "tapebox");
    CHECK(a && !a->on_mic && a->channel == TB_CH_OTHER && wants(&p, same_prog_l, in_port[TB_CH_OTHER][0], 1));
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(p.wake && p.feeding[TB_CH_MIC] == 1);
    /* an app that does have it open plugs it in while watching, and then it is woken too */
    link_(bt->id, bt_out, call_in->id, call_in_port);
    g.nlinks = nl;
    tb_route(&g, &s, TB_PLUG_WATCH, &p);
    CHECK(p.wake && p.feeding[TB_CH_MIC] == 1);
    /* a headset whose microphone has no port yet: nothing plugged, nothing woken */
    nl = bt_links;
    np = bt_ports;
    g.nlinks = nl;
    g.nports = np;
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(!p.wake && p.feeding[TB_CH_MIC] == 0 && p.mic_present);
    nn = bt_nodes;
    g.nnodes = nn;
    tb_copy(s.mic_source, sizeof s.mic_source, "default");

    /* far too many streams: what fits is plugged in, and the plan says something is left out */
    int base_nodes = nn, base_ports = np;
    for (int i = 0; i < 40; i++) {
        char name[32];
        snprintf(name, sizeof name, "surround%d", i);
        tb_node *big = node(TB_NODE_STREAM_OUT, name, name, name, 1000 + i);
        static const char *const ch71[] = {"FL", "FR", "FC", "LFE", "RL", "RR"};
        for (int c = 0; c < 6 && np < (int)TB_LEN(ports); c++) port(big, true, ch71[c], false);
    }
    g.nnodes = nn;
    g.nports = np;
    tb_route(&g, &s, TB_PLUG_RECORD, &p);
    CHECK(p.nwant <= TB_MAX_WANT && p.truncated);
    nn = base_nodes;
    np = base_ports;

    /* what to make, what to drop */
    tb_want want[4] = {{10, 1, false}, {11, 2, true}, {12, 1, true}, {10, 1, false}};
    tb_pair have[3] = {{11, 2}, {99, 1}, {98, 2}};
    int make[4], drop[3], nmake = -1, ndrop = -1;
    tb_route_diff(want, 4, have, 3, make, &nmake, drop, &ndrop);
    CHECK(nmake == 2 && make[0] == 0 && make[1] == 2); /* the pair asked twice is made once */
    CHECK(ndrop == 2 && drop[0] == 1 && drop[1] == 2);
    tb_route_diff(want, 0, have, 3, make, &nmake, drop, &ndrop);
    CHECK(nmake == 0 && ndrop == 3);
    tb_route_diff(want, 2, have, 0, make, &nmake, drop, &ndrop);
    CHECK(nmake == 2 && ndrop == 0);
    return check_result("test_route");
}
