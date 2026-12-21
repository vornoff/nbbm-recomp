/* Online play with rollback, see netplay.h. Adapted from Neo Geo Launcher (MIT, see THIRD_PARTY.md). */
#include "netplay.h"

#include <gekkonet.h>
#include <SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET np_fd;
#define NP_BAD INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int np_fd;
#define NP_BAD (-1)
#endif

enum { NP_WINDOW = 8, NP_PROTOCOL = 1 };
#ifndef NBBM_VERSION
#define NBBM_VERSION "dev"
#endif

/* ---------- UDP --------------------------------------------------------------------------------------------
 * One socket per session. A packet starts with its kind: 'G' GekkoNet's own, 'H' the hello of the handshake,
 * 'R' a refusal with its reason. Peers are named by "a.b.c.d:port" (GekkoNet compares these bytes to tell who sent a packet). */
static np_fd sock = NP_BAD;

static bool sock_open(int port)
{
#ifdef _WIN32
    static bool wsa;
    if (!wsa) { WSADATA d; if (WSAStartup(MAKEWORD(2, 2), &d)) return false; wsa = true; }
#endif
    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == NP_BAD) return false;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(sock, (struct sockaddr *)&a, sizeof a) != 0) return false;
#ifdef _WIN32
    u_long nb = 1; ioctlsocket(sock, FIONBIO, &nb);
#else
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
#endif
    return true;
}

static void sock_close(void)
{
    if (sock == NP_BAD) return;
#ifdef _WIN32
    closesocket(sock);
#else
    close(sock);
#endif
    sock = NP_BAD;
}

/* "host:port" -> address, and the canonical name "a.b.c.d:port" */
static bool resolve(const char *text, struct sockaddr_in *out, char *name, size_t name_size)
{
    char host[256];
    const char *colon = strrchr(text, ':');
    if (!colon || (size_t)(colon - text) >= sizeof host) return false;
    memcpy(host, text, (size_t)(colon - text)); host[colon - text] = 0;
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, colon + 1, &hints, &res) != 0 || !res) return false;
    memcpy(out, res->ai_addr, sizeof *out);
    freeaddrinfo(res);
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &out->sin_addr, ip, sizeof ip);
    snprintf(name, name_size, "%s:%u", ip, (unsigned)ntohs(out->sin_port));
    return true;
}

/* the peers: address and canonical name */
static struct sockaddr_in peer_addr[NP_MAX];
static char peer_name[NP_MAX][32];
static int peer_count;
static int peer_of(const char *name)
{
    for (int i = 0; i < peer_count; i++) if (!strcmp(peer_name[i], name)) return i;
    return -1;
}

/* Test conditions (NBBM_NETPLAY_LAG=ms[:jitter_ms[:loss_percent]]): every packet sent later, some dropped */
static int lag_ms, lag_jitter, lag_loss;
typedef struct { double due; struct sockaddr_in to; int len; char data[1500]; } lag_packet;
static lag_packet lag_q[1024];
static int lag_n;
static uint32_t lag_rnd = 0x12345u;
static uint32_t lag_next(void) { lag_rnd ^= lag_rnd << 13; lag_rnd ^= lag_rnd >> 17; lag_rnd ^= lag_rnd << 5; return lag_rnd; }
static double now_s(void) { return (double)SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency(); }

static void raw_send(const struct sockaddr_in *to, const char *data, int len)
{
    sendto(sock, data, len, 0, (const struct sockaddr *)to, sizeof *to);
}

static void sock_send(const struct sockaddr_in *to, const char *data, int len)
{
    if (!lag_ms && !lag_loss) { raw_send(to, data, len); return; }
    if (lag_loss && (int)(lag_next() % 100) < lag_loss) return;
    if (lag_n == 1024 || len > 1500) return;
    lag_packet *p = &lag_q[lag_n++];
    int j = lag_jitter ? (int)(lag_next() % (unsigned)(2 * lag_jitter + 1)) - lag_jitter : 0;
    p->due = now_s() + (lag_ms + j) / 1000.0;
    p->to = *to; p->len = len; memcpy(p->data, data, (size_t)len);
}

static void lag_flush(void)
{
    double t = now_s();
    int keep = 0;
    for (int i = 0; i < lag_n; i++) {
        if (lag_q[i].due <= t) raw_send(&lag_q[i].to, lag_q[i].data, lag_q[i].len);
        else lag_q[keep++] = lag_q[i];
    }
    lag_n = keep;
}

/* ---------- handshake -------------------------------------------------------------------------------------
 * Before the first frame every side sends its hello to every other until it has theirs and they have its own.
 * All sides must run the same game in the same launcher version with the same number of players; the settings
 * that change the game's course and are not part of the machine state come from player 1 (the host): every other
 * side takes them over before its machine starts (the launcher boots every side alike, with the default high
 * score table). */
typedef struct {
    char        magic[4];       /* "NBBN" */
    uint16_t    protocol;
    uint8_t     player, players;
    uint8_t     have_all;       /* the sender has every other side's hello */
    uint8_t     unused;
    char        version[24];
    uint32_t    game_id;
    np_settings settings;
} np_hello;

static np_hello mine, theirs[NP_MAX];
static bool have[NP_MAX], acked[NP_MAX];

static void hello_fill(np_hello *h, int player, int players)
{
    memset(h, 0, sizeof *h);
    memcpy(h->magic, "NBBN", 4);
    h->protocol = NP_PROTOCOL;
    h->player = (uint8_t)player; h->players = (uint8_t)players;
    snprintf(h->version, sizeof h->version, "%s", NBBM_VERSION);
}

/* what differs between two hellos ("" if nothing) */
static const char *hello_diff(const np_hello *a, const np_hello *b)
{
    if (a->protocol != b->protocol || strcmp(a->version, b->version)) return "launcher version";
    if (a->game_id != b->game_id) return "game";
    if (a->players != b->players) return "number of players";
    if (a->player == b->player) return "both sides chose the same player";
    return "";
}

static void hello_send(int to)
{
    char pkt[1 + sizeof(np_hello)];
    pkt[0] = 'H';
    memcpy(pkt + 1, &mine, sizeof mine);
    sock_send(&peer_addr[to], pkt, (int)sizeof pkt);
}

static char np_error[160];

/* a hello came: false if it does not fit (np_error says why) */
static bool hello_take(int from, const char *data, int len)
{
    np_hello h;
    if (len != (int)sizeof h) { snprintf(np_error, sizeof np_error, "the other side runs another launcher version"); return false; }
    memcpy(&h, data, sizeof h);
    if (memcmp(h.magic, "NBBN", 4)) return true;   /* not ours */
    const char *d = hello_diff(&mine, &h);
    if (*d) { snprintf(np_error, sizeof np_error, "not the same on both sides: %s", d); return false; }
    theirs[from] = h; have[from] = true;
    if (h.have_all) acked[from] = true;
    return true;
}

/* ---------- GekkoNet adapter over the socket ---------------------------------------------------------------- */
static GekkoNetResult *rx[256];
static int rx_n;
static bool rx_failed;

static void ad_send(GekkoNetAddress *addr, const char *data, int length)
{
    char name[32];
    if (addr->size >= sizeof name) return;
    memcpy(name, addr->data, addr->size); name[addr->size] = 0;
    int p = peer_of(name);
    if (p < 0 || length > 1499) return;
    char pkt[1500];
    pkt[0] = 'G';
    memcpy(pkt + 1, data, (size_t)length);
    sock_send(&peer_addr[p], pkt, length + 1);
}

/* everything that came: GekkoNet's packets for it, hellos answered here (a side that missed ours asks again) */
static void sock_poll(bool to_gekko)
{
    for (;;) {
        char buf[1600];
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int n = (int)recvfrom(sock, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) break;
        char ip[INET_ADDRSTRLEN], name[32];
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
        snprintf(name, sizeof name, "%s:%u", ip, (unsigned)ntohs(from.sin_port));
        int p = peer_of(name);
        if (p < 0) continue;
        if (buf[0] == 'H') {
            bool had = have[p];
            if (!hello_take(p, buf + 1, n - 1)) {
                rx_failed = true;
                char r[200];   /* tell the other side why, so it does not wait for us */
                r[0] = 'R';
                snprintf(r + 1, sizeof r - 1, "%s", np_error);
                sock_send(&peer_addr[p], r, (int)strlen(r));
            } else if (had && !theirs[p].have_all) hello_send(p);   /* it still waits for ours */
        } else if (buf[0] == 'R' && !rx_failed) {
            buf[n < (int)sizeof buf ? n : (int)sizeof buf - 1] = 0;
            snprintf(np_error, sizeof np_error, "the other side refused: %.120s", buf + 1);
            rx_failed = true;
        } else if (buf[0] == 'G' && to_gekko && rx_n < 256) {
            GekkoNetResult *r = malloc(sizeof *r);
            if (!r) continue;
            size_t nl = strlen(name);
            r->addr.data = malloc(nl); r->addr.size = (unsigned)nl; memcpy(r->addr.data, name, nl);
            r->data_len = (unsigned)(n - 1); r->data = malloc((size_t)(n - 1)); memcpy(r->data, buf + 1, (size_t)(n - 1));
            rx[rx_n++] = r;
        }
    }
}

static GekkoNetResult **ad_receive(int *length)
{
    rx_n = 0;
    sock_poll(true);
    *length = rx_n;
    return rx;
}

static void ad_free(void *p) { free(p); }

static GekkoNetAdapter adapter = { ad_send, ad_receive, ad_free };

/* ---------- the session ------------------------------------------------------------------------------------ */

static np_hooks hooks;

/* the session */
static int s_player = -1, s_players, s_delay = 2;
static GekkoSession *gs;
static double hs_start, hs_last;
static bool s_started, s_ended;
static long s_frames, s_rerun, s_desyncs;
static int s_skip_cool;

const char *netplay_error(void) { return np_error; }
void netplay_host_settings(np_settings *out) { *out = s_player == 0 ? mine.settings : theirs[0].settings; }
int netplay_local_player(void) { return s_player; }
int netplay_players(void) { return s_players; }

static bool fail(const char *msg) { snprintf(np_error, sizeof np_error, "%s", msg); return false; }

bool netplay_active(void) { return s_player >= 0; }

bool netplay_begin(const char *spec, uint32_t game_id, int delay, const np_settings *settings, const np_hooks *h)
{
    /* player:address,address[,address,address]: every player's host:port, this side's own included */
    char addrs[NP_MAX][128];
    int player = -1, players = 0, lport = 0;
    const char *c = strchr(spec, ':');
    np_error[0] = 0;
    if (c) {
        player = atoi(spec);
        for (const char *s = c + 1; *s && players < NP_MAX;) {
            size_t n = strcspn(s, ",");
            if (n >= sizeof addrs[0]) break;
            memcpy(addrs[players], s, n); addrs[players][n] = 0; players++;
            s += n; if (*s == ',') s++;
        }
    }
    if (player < 0 || player >= players || players < 2) return fail("online play: expected player:host:port,host:port");
    { const char *p = strrchr(addrs[player], ':'); lport = p ? atoi(p + 1) : 0; }
    { const char *e = getenv("NBBM_NETPLAY_LAG");
      if (e) { sscanf(e, "%d:%d:%d", &lag_ms, &lag_jitter, &lag_loss); lag_rnd ^= (uint32_t)player * 0x9E3779B9u; } }
    if (!sock_open(lport)) { snprintf(np_error, sizeof np_error, "cannot open UDP port %d", lport); return false; }
    peer_count = players;
    for (int p = 0; p < players; p++) {
        if (p == player) { peer_name[p][0] = 0; continue; }
        if (!resolve(addrs[p], &peer_addr[p], peer_name[p], sizeof peer_name[p])) {
            snprintf(np_error, sizeof np_error, "cannot find %.120s", addrs[p]);
            sock_close();
            return false;
        }
    }
    s_player = player; s_players = players; s_delay = delay < 0 ? 0 : delay > 8 ? 8 : delay;
    hooks = *h;
    memset(have, 0, sizeof have); memset(acked, 0, sizeof acked); memset(theirs, 0, sizeof theirs);
    rx_failed = false; s_started = s_ended = false; s_frames = s_rerun = s_desyncs = 0; s_skip_cool = 0; lag_n = 0;
    hello_fill(&mine, player, players);
    mine.game_id = game_id;
    if (settings) mine.settings = *settings;
    hs_start = now_s(); hs_last = 0;
    return true;
}

/* GekkoNet's session once every side agreed */
static void session_create(void)
{
    gekko_create(&gs, GekkoGameSession);
    GekkoConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.num_players = (unsigned char)s_players;
    cfg.max_spectators = 0;
    cfg.max_input_prediction_window = NP_WINDOW;
    cfg.input_size = sizeof(np_input);
    cfg.state_size = sizeof(long);   /* only the frame: the launcher keeps the state itself */
    cfg.desync_detection = true;
    cfg.check_distance = 30;
    gekko_start(gs, &cfg);
    gekko_net_adapter_set(gs, &adapter);
    for (int p = 0; p < s_players; p++) {
        if (p == s_player) { gekko_add_actor(gs, GekkoLocalPlayer, NULL); gekko_set_local_delay(gs, p, (unsigned char)s_delay); }
        else { GekkoNetAddress ga = { peer_name[p], (unsigned)strlen(peer_name[p]) }; gekko_add_actor(gs, GekkoRemotePlayer, &ga); }
    }
}

int netplay_connect(void)
{
    if (gs) return 1;
    if (s_player < 0) return -1;
    if (lag_n) lag_flush();
    sock_poll(false);
    if (rx_failed) {
        while (lag_n) { lag_flush(); SDL_Delay(5); }   /* the refusal goes out first */
        return -1;
    }
    bool all = true, all_acked = true;
    for (int p = 0; p < s_players; p++) {
        if (p == s_player) continue;
        all = all && have[p];
        all_acked = all_acked && acked[p];
    }
    mine.have_all = all;
    if (all && all_acked) {
        for (int p = 0; p < s_players; p++) if (p != s_player) hello_send(p);   /* the last one, with have_all */
        session_create();
        return 1;
    }
    if (now_s() - hs_last > 0.1) {
        for (int p = 0; p < s_players; p++) if (p != s_player) hello_send(p);
        hs_last = now_s();
    }
    if (now_s() - hs_start > 30) { fail("no answer from the other side"); return -1; }
    return 0;
}

int netplay_frame(const np_input *local, bool may_wait)
{
    if (!gs || s_ended) return -1;
    if (lag_n) lag_flush();
    gekko_network_poll(gs);
    if (rx_failed) { s_ended = true; return -1; }
    int n = 0;
    GekkoSessionEvent **se = gekko_session_events(gs, &n);
    for (int i = 0; i < n; i++) {
        switch (se[i]->type) {
        case GekkoSessionStarted: s_started = true; break;
        case GekkoPlayerDisconnected:
            snprintf(np_error, sizeof np_error, "player %d left", se[i]->data.disconnected.handle + 1);
            s_ended = true;
            return -1;
        case GekkoDesyncDetected:
            if (!s_desyncs++)
                snprintf(np_error, sizeof np_error, "the games came apart at frame %d", se[i]->data.desynced.frame);
            break;
        default: break;
        }
    }
    /* a side that runs ahead of the others leaves out a frame now and then (at most every 10th) */
    if (s_skip_cool) s_skip_cool--;
    if (may_wait && s_started && !s_skip_cool && gekko_frames_ahead(gs) >= 1.5f) { s_skip_cool = 10; return 0; }
    if (s_started) gekko_add_local_input(gs, s_player, (void *)local);
    int shown = 0;
    GekkoGameEvent **ev = gekko_update_session(gs, &n);
    for (int i = 0; i < n; i++) {
        GekkoGameEvent *e = ev[i];
        if (e->type == GekkoSaveEvent) {
            long f = e->data.save.frame;
            uint32_t hash = 0;
            if (!hooks.save(f, &hash)) { fail("out of memory"); s_ended = true; return -1; }
            *e->data.save.state_len = sizeof f;
            memcpy(e->data.save.state, &f, sizeof f);
            *e->data.save.checksum = hash;
        } else if (e->type == GekkoLoadEvent) {
            long f;
            memcpy(&f, e->data.load.state, sizeof f);
            if (!hooks.load(f)) { fail("rollback state missing"); s_ended = true; return -1; }
        } else if (e->type == GekkoAdvanceEvent) {
            np_input in[NP_MAX];
            memcpy(in, e->data.adv.inputs, sizeof(np_input) * (size_t)s_players);
            bool again = e->data.adv.rolling_back;
            if (!hooks.advance(in, s_players, e->data.adv.frame, again)) { fail("the game stopped"); s_ended = true; return -1; }
            if (again) s_rerun++;
            else { s_frames++; shown++; }
        }
    }
    return shown;
}

void netplay_stats(np_stats *st)
{
    memset(st, 0, sizeof *st);
    st->frames = s_frames; st->rerun = s_rerun; st->desyncs = s_desyncs;
    if (!gs) return;
    GekkoRollbackStats rs;
    gekko_rollback_stats(gs, &rs);
    st->rollbacks = rs.total_count; st->last_rollback = rs.last_frames; st->max_rollback = rs.max_frames;
    st->avg_rollback = rs.avg_frames; st->stalls = rs.total_stalls;
    float ping = 0;   /* the slowest remote side */
    for (int p = 0; p < s_players; p++) {
        if (p == s_player) continue;
        GekkoNetworkStats ns;
        memset(&ns, 0, sizeof ns);
        gekko_network_stats(gs, p, &ns);
        if (ns.avg_ping > ping) ping = ns.avg_ping;
    }
    st->ping_ms = ping;
    st->frames_ahead = gekko_frames_ahead(gs);
}

float netplay_frames_ahead(void) { return gs ? gekko_frames_ahead(gs) : 0.0f; }

void netplay_end(void)
{
    if (gs) gekko_destroy(&gs);
    gs = NULL;
    sock_close();
    s_player = -1;
}

/* ---------- lobby ------------------------------------------------------------------------------------------
 * Run by the library before the games start. The host opens its port and waits; a joiner knows the host's
 * address and sends 'J' (launcher version, game) every 250 ms; the host gives every joiner a player number and
 * answers with the roster 'W' (every player's address as the host sees it). When the session is full the host
 * marks the roster complete, each joiner acknowledges with 'A', and every side starts its game with the
 * addresses (the game's own handshake then checks them and takes over the host's settings). 'L' a joiner leaves,
 * 'R' a refusal with its reason. */
typedef struct { char magic[4]; uint16_t protocol; char version[24]; uint32_t game_id; } lb_join;
typedef struct {
    char    magic[4];
    uint8_t players, joined, you, complete;
    char    addr[NP_MAX][32];   /* the host's own entry stays empty: a joiner knows it */
} lb_roster;

static struct {
    bool host, open;
    int players, port, joined;
    uint32_t game_id;
    struct sockaddr_in addr[NP_MAX];   /* host: the joiners; joiner: [0] the host */
    char name[NP_MAX][32];
    double seen[NP_MAX];
    bool acked[NP_MAX], complete;
    double t_start, t_send, t_complete;
    int you;
    lb_roster roster;
} lb;

static bool lobby_open(int port)
{
    memset(&lb, 0, sizeof lb);
    np_error[0] = 0;
    rx_failed = false;
    if (!sock_open(port)) { snprintf(np_error, sizeof np_error, "cannot open UDP port %d (in use?)", port); return false; }
    lb.open = true; lb.port = port;
    lb.t_start = now_s();
    return true;
}

bool netplay_lobby_host(int port, int players, uint32_t game_id)
{
    if (players < 2 || players > NP_MAX) return fail("2 to 4 players");
    if (!lobby_open(port)) return false;
    lb.host = true; lb.players = players; lb.joined = 1; lb.game_id = game_id; lb.you = 0;
    return true;
}

bool netplay_lobby_join(const char *host, int port, uint32_t game_id)
{
    char text[200];
    snprintf(text, sizeof text, strrchr(host, ':') ? "%s" : "%s:7000", host);
    struct sockaddr_in a;
    char name[32];
    if (!resolve(text, &a, name, sizeof name)) { snprintf(np_error, sizeof np_error, "cannot find %.120s", text); return false; }
    if (!lobby_open(port)) return false;
    lb.host = false; lb.game_id = game_id; lb.addr[0] = a; lb.you = -1;
    snprintf(lb.name[0], sizeof lb.name[0], "%s", name);
    return true;
}

static void lb_send(const struct sockaddr_in *to, char kind, const void *body, int len)
{
    char pkt[1 + sizeof(lb_roster) + 200];
    pkt[0] = kind;
    if (len) memcpy(pkt + 1, body, (size_t)len);
    raw_send(to, pkt, len + 1);
}

static void lb_refuse(const struct sockaddr_in *to, const char *why)
{
    lb_send(to, 'R', why, (int)strlen(why));
}

static void lb_spec(np_lobby *l)
{
    /* player:addr,addr...; this side's own entry only gives the port */
    int n = snprintf(l->spec, sizeof l->spec, "%d:", lb.you);
    for (int p = 0; p < lb.players; p++) {
        const char *a = p == lb.you ? NULL : lb.host ? lb.name[p] : p == 0 ? lb.name[0] : lb.roster.addr[p];
        char own[32];
        if (!a) { snprintf(own, sizeof own, "0.0.0.0:%d", lb.port); a = own; }
        n += snprintf(l->spec + n, sizeof l->spec - (size_t)n, "%s%s", p ? "," : "", a);
    }
}

void netplay_lobby_poll(np_lobby *l)
{
    memset(l, 0, sizeof *l);
    l->state = -1;
    if (!lb.open) { if (!np_error[0]) fail("not open"); return; }
    double t = now_s();
    for (;;) {
        char buf[1600];
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int n = (int)recvfrom(sock, buf, sizeof buf - 1, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) break;
        buf[n] = 0;
        char ip[INET_ADDRSTRLEN], name[32];
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
        snprintf(name, sizeof name, "%s:%u", ip, (unsigned)ntohs(from.sin_port));
        if (lb.host) {
            int slot = -1;
            for (int p = 1; p < lb.joined; p++) if (!strcmp(lb.name[p], name)) slot = p;
            if (buf[0] == 'J' && n - 1 == (int)sizeof(lb_join)) {
                lb_join j;
                memcpy(&j, buf + 1, sizeof j);
                if (memcmp(j.magic, "NBBJ", 4)) continue;
                if (j.protocol != NP_PROTOCOL || strncmp(j.version, NBBM_VERSION, sizeof j.version))
                    { lb_refuse(&from, "the host runs another launcher version"); continue; }
                if (j.game_id != lb.game_id) { lb_refuse(&from, "the host plays another game (or another version of it)"); continue; }
                if (slot < 0) {
                    if (lb.complete || lb.joined >= lb.players) { lb_refuse(&from, "this session is full"); continue; }
                    slot = lb.joined++;
                    lb.addr[slot] = from;
                    snprintf(lb.name[slot], sizeof lb.name[slot], "%s", name);
                    lb.acked[slot] = false;
                }
                lb.seen[slot] = t;
            } else if (buf[0] == 'L' && slot > 0 && !lb.complete) {   /* left: the later ones move up */
                for (int p = slot; p + 1 < lb.joined; p++) {
                    lb.addr[p] = lb.addr[p + 1]; lb.seen[p] = lb.seen[p + 1];
                    memcpy(lb.name[p], lb.name[p + 1], sizeof lb.name[p]);
                }
                lb.joined--;
            } else if (buf[0] == 'A' && slot > 0) lb.acked[slot] = true;
        } else {
            if (strcmp(name, lb.name[0])) continue;   /* only the host talks to a joiner here */
            if (buf[0] == 'W' && n - 1 == (int)sizeof(lb_roster)) {
                lb_roster r;
                memcpy(&r, buf + 1, sizeof r);
                if (memcmp(r.magic, "NBBW", 4) || r.players < 2 || r.players > NP_MAX || r.you >= r.players) continue;
                for (int p = 0; p < NP_MAX; p++) r.addr[p][sizeof r.addr[p] - 1] = 0;
                lb.roster = r; lb.you = r.you; lb.players = r.players; lb.joined = r.joined;
                lb.seen[0] = t;
                if (r.complete && !lb.complete) {
                    lb.complete = true;
                    for (int k = 0; k < 3; k++) lb_send(&lb.addr[0], 'A', "NBBA", 4);
                }
            } else if (buf[0] == 'R') {
                snprintf(np_error, sizeof np_error, "%.150s", buf + 1);
                lb.open = false;
                sock_close();
                return;
            }
        }
    }
    if (lb.host) {
        if (!lb.complete) {
            for (int p = 1; p < lb.joined; p++)   /* gone without a word: the slot is free again */
                if (t - lb.seen[p] > 5) {
                    for (int q = p; q + 1 < lb.joined; q++) {
                        lb.addr[q] = lb.addr[q + 1]; lb.seen[q] = lb.seen[q + 1];
                        memcpy(lb.name[q], lb.name[q + 1], sizeof lb.name[q]);
                    }
                    lb.joined--; p--;
                }
            if (lb.joined == lb.players) { lb.complete = true; lb.t_complete = t; }
        }
        if (t - lb.t_send > 0.25 || (lb.complete && lb.t_complete == t)) {
            lb.t_send = t;
            for (int p = 1; p < lb.joined; p++) {
                lb_roster r;
                memset(&r, 0, sizeof r);
                memcpy(r.magic, "NBBW", 4);
                r.players = (uint8_t)lb.players; r.joined = (uint8_t)lb.joined; r.you = (uint8_t)p; r.complete = lb.complete;
                for (int q = 1; q < lb.joined; q++) snprintf(r.addr[q], sizeof r.addr[q], "%s", lb.name[q]);
                lb_send(&lb.addr[p], 'W', &r, sizeof r);
            }
        }
        bool all = true;
        for (int p = 1; p < lb.joined; p++) all = all && lb.acked[p];
        l->joined = lb.joined; l->players = lb.players; l->player = 0;
        if (lb.complete && (all || t - lb.t_complete > 3)) { lb_spec(l); l->state = 1; }
        else l->state = 0;
        return;
    }
    if (!lb.complete && t - lb.t_send > 0.25) {
        lb.t_send = t;
        lb_join j;
        memset(&j, 0, sizeof j);
        memcpy(j.magic, "NBBJ", 4);
        j.protocol = NP_PROTOCOL;
        snprintf(j.version, sizeof j.version, "%s", NBBM_VERSION);
        j.game_id = lb.game_id;
        lb_send(&lb.addr[0], 'J', &j, sizeof j);
    }
    if (lb.you < 0 && t - lb.t_start > 15) { fail("no answer from the host"); lb.open = false; sock_close(); return; }
    if (lb.you >= 0 && !lb.complete && t - lb.seen[0] > 5) { fail("the host is gone"); lb.open = false; sock_close(); return; }
    l->joined = lb.joined; l->players = lb.players; l->player = lb.you;
    if (lb.complete) { lb_spec(l); l->state = 1; }
    else l->state = 0;
}

void netplay_lobby_close(bool leaving)
{
    if (!lb.open) return;
    if (leaving) {
        if (lb.host) for (int p = 1; p < lb.joined; p++) lb_refuse(&lb.addr[p], "the host closed the session");
        else lb_send(&lb.addr[0], 'L', "NBBL", 4);
    }
    lb.open = false;
    sock_close();
}

/* this machine's address in its local network (the route a packet to the internet would take; nothing is sent) */
bool netplay_local_ip(char *out, size_t size)
{
#ifdef _WIN32
    static bool wsa;
    if (!wsa) { WSADATA d; if (WSAStartup(MAKEWORD(2, 2), &d)) return false; wsa = true; }
#endif
    np_fd s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == NP_BAD) return false;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(53);
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr);   /* TEST-NET-1: never routed, only the route is looked up */
    bool ok = connect(s, (struct sockaddr *)&a, sizeof a) == 0;
    socklen_t l = sizeof a;
    if (ok) ok = getsockname(s, (struct sockaddr *)&a, &l) == 0 && inet_ntop(AF_INET, &a.sin_addr, out, (socklen_t)size);
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
    return ok;
}

/* ---------- connection by codes (libjuice) -----------------------------------------------------------------
 * Two players behind routers without port forwarding: ICE finds a path. The host's code goes to the other
 * player (chat, mail), the answer code comes back; both are the ICE descriptions (credentials and candidates,
 * the public address asked from a STUN server) with launcher version and game, base64 with an "NBBM1." prefix.
 * Once ICE has a working address pair the agent is closed and the game takes the same local port and sends to
 * the address ICE found, before the routers forget the opening (they keep it for 30 s and more). */
#include <juice/juice.h>

static struct {
    juice_agent_t *agent;
    bool host, have_local;
    volatile int gathered, state;   /* set on libjuice's thread */
    int port;
    uint32_t game_id;
    char local_code[3000];
    double t_connected, t_start;
} ic;

static const char b64c[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64_enc(const char *in, size_t n, char *out, size_t size)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 5 < size; i += 3) {
        uint32_t v = (uint32_t)(uint8_t)in[i] << 16 | (i + 1 < n ? (uint32_t)(uint8_t)in[i + 1] << 8 : 0) |
                     (i + 2 < n ? (uint8_t)in[i + 2] : 0);
        out[o++] = b64c[v >> 18 & 63]; out[o++] = b64c[v >> 12 & 63];
        out[o++] = i + 1 < n ? b64c[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? b64c[v & 63] : '=';
    }
    out[o] = 0;
}

static int b64_dec(const char *in, char *out, size_t size)
{
    size_t o = 0;
    uint32_t v = 0;
    int bits = 0;
    for (; *in; in++) {
        const char *p = strchr(b64c, *in);
        if (*in == '=' ) break;
        if (!p || !*in) continue;   /* line breaks and spaces from chat programs */
        v = v << 6 | (uint32_t)(p - b64c);
        bits += 6;
        if (bits >= 8) { bits -= 8; if (o + 1 >= size) return -1; out[o++] = (char)(v >> bits & 0xFF); }
    }
    out[o] = 0;
    return (int)o;
}

static void ic_state(juice_agent_t *a, juice_state_t s, void *u) { (void)a; (void)u; ic.state = (int)s; }
static void ic_gathered(juice_agent_t *a, void *u) { (void)a; (void)u; ic.gathered = 1; }
static void ic_recv(juice_agent_t *a, const char *d, size_t n, void *u) { (void)a; (void)d; (void)n; (void)u; }

static bool ic_create(int port, uint32_t game_id, const char *stun, bool host)
{
    netplay_code_close();
    memset((void *)&ic, 0, sizeof ic);
    np_error[0] = 0;
    juice_set_log_level(JUICE_LOG_LEVEL_NONE);
    char sh[200] = "";
    int sp = 3478;
    if (stun && *stun) {
        snprintf(sh, sizeof sh, "%s", stun);
        char *c = strrchr(sh, ':');
        if (c) { sp = atoi(c + 1); *c = 0; }
    }
    juice_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.concurrency_mode = JUICE_CONCURRENCY_MODE_THREAD;
    cfg.stun_server_host = sh[0] ? sh : NULL;
    cfg.stun_server_port = (uint16_t)sp;
    cfg.bind_address = "0.0.0.0";   /* IPv4, as the game's socket */
    cfg.local_port_range_begin = cfg.local_port_range_end = (uint16_t)port;
    cfg.cb_state_changed = ic_state;
    cfg.cb_gathering_done = ic_gathered;
    cfg.cb_recv = ic_recv;
    ic.agent = juice_create(&cfg);
    if (!ic.agent) { snprintf(np_error, sizeof np_error, "cannot open UDP port %d (in use?)", port); return false; }
    ic.host = host; ic.port = port; ic.game_id = game_id; ic.t_start = now_s();
    return true;
}

const char NP_CODE_PREFIX[] = "NBBM1.";

/* "NBBM1." + base64("version\ngame id\n" + ICE description) */
static void ic_make_code(void)
{
    char sdp[JUICE_MAX_SDP_STRING_LEN], text[JUICE_MAX_SDP_STRING_LEN + 64];
    if (juice_get_local_description(ic.agent, sdp, sizeof sdp) < 0) return;
    snprintf(text, sizeof text, "%s\n%08x\n%s", NBBM_VERSION, (unsigned)ic.game_id, sdp);
    size_t pl = strlen(NP_CODE_PREFIX);
    memcpy(ic.local_code, NP_CODE_PREFIX, pl);
    b64_enc(text, strlen(text), ic.local_code + pl, sizeof ic.local_code - pl);
    ic.have_local = true;
}

/* the other side's code into its ICE description; false: np_error says why */
static bool ic_read_code(const char *code, char *sdp, size_t size)
{
    while (*code == ' ' || *code == '\n' || *code == '\r' || *code == '\t') code++;
    size_t pl = strlen(NP_CODE_PREFIX);
    if (strncmp(code, NP_CODE_PREFIX, pl)) return fail("that is not a code of this launcher");
    char text[JUICE_MAX_SDP_STRING_LEN + 64];
    if (b64_dec(code + pl, text, sizeof text) <= 0) return fail("the code is damaged or incomplete");
    char *l1 = strchr(text, '\n'), *l2 = l1 ? strchr(l1 + 1, '\n') : NULL;
    if (!l2) return fail("the code is damaged or incomplete");
    *l1 = 0; *l2 = 0;
    if (strcmp(text, NBBM_VERSION)) {
        snprintf(np_error, sizeof np_error, "the other side runs launcher %.30s, this one %.30s", text, NBBM_VERSION);
        return false;
    }
    if ((uint32_t)strtoul(l1 + 1, NULL, 16) != ic.game_id) return fail("the other side chose another game (or another version of it)");
    snprintf(sdp, size, "%s", l2 + 1);
    return true;
}

bool netplay_code_host(int port, uint32_t game_id, const char *stun)
{
    if (!ic_create(port, game_id, stun, true)) return false;
    if (juice_gather_candidates(ic.agent) < 0) { netplay_code_close(); return fail("cannot look for this computer's addresses"); }
    return true;
}

bool netplay_code_join(int port, uint32_t game_id, const char *stun, const char *host_code)
{
    if (!ic_create(port, game_id, stun, false)) return false;
    char sdp[JUICE_MAX_SDP_STRING_LEN];
    if (!ic_read_code(host_code, sdp, sizeof sdp)) { char e[sizeof np_error]; memcpy(e, np_error, sizeof e); netplay_code_close(); memcpy(np_error, e, sizeof e); return false; }
    if (juice_set_remote_description(ic.agent, sdp) < 0) { netplay_code_close(); return fail("the code is damaged"); }
    juice_set_remote_gathering_done(ic.agent);
    if (juice_gather_candidates(ic.agent) < 0) { netplay_code_close(); return fail("cannot look for this computer's addresses"); }
    return true;
}

const char *netplay_code_local(void) { return ic.have_local ? ic.local_code : NULL; }

bool netplay_code_answer(const char *answer)
{
    if (!ic.agent || !ic.host) return fail("no session");
    char sdp[JUICE_MAX_SDP_STRING_LEN];
    if (!ic_read_code(answer, sdp, sizeof sdp)) return false;
    if (juice_set_remote_description(ic.agent, sdp) < 0) return fail("the code is damaged");
    juice_set_remote_gathering_done(ic.agent);
    ic.t_start = now_s();
    return true;
}

void netplay_code_poll(np_lobby *l)
{
    memset(l, 0, sizeof *l);
    l->players = 2;
    l->player = ic.host ? 0 : 1;
    l->joined = 1;
    if (!ic.agent) { l->state = -1; if (!np_error[0]) fail("not open"); return; }
    if (ic.gathered && !ic.have_local) ic_make_code();
    int s = ic.state;
    if (s == JUICE_STATE_FAILED) {
        netplay_code_close();
        fail("no connection: both routers block it (port forwarding on one side helps)");
        l->state = -1;
        return;
    }
    if (s == JUICE_STATE_CONNECTED || s == JUICE_STATE_COMPLETED) {
        l->joined = 2;
        if (!ic.t_connected) ic.t_connected = now_s();
        /* the controlling side (host) nominates the pair: give it a moment to settle */
        if (s == JUICE_STATE_COMPLETED || now_s() - ic.t_connected > 1.0) {
            char lo[JUICE_MAX_ADDRESS_STRING_LEN], re[JUICE_MAX_ADDRESS_STRING_LEN];
            if (juice_get_selected_addresses(ic.agent, lo, sizeof lo, re, sizeof re) == 0 && strchr(re, '.')) {
                if (ic.host) snprintf(l->spec, sizeof l->spec, "0:0.0.0.0:%d,%s", ic.port, re);
                else snprintf(l->spec, sizeof l->spec, "1:%s,0.0.0.0:%d", re, ic.port);
                l->state = 1;
                return;
            }
        }
    }
    l->state = 0;
}

void netplay_code_close(void)
{
    if (ic.agent) juice_destroy(ic.agent);
    ic.agent = NULL;
}
