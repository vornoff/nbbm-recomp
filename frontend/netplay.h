/* Online play with rollback (GekkoNet): every machine runs the whole game with every player's inputs; each sends
 * its own player's inputs per frame over UDP. A missing remote input is predicted; a wrong prediction makes the
 * session put back the state of an earlier frame and run the frames since again with the real inputs. The
 * launcher keeps those states and runs the frames through the hooks below.
 *
 * Finding each other: a lobby by address (up to four players, the host's UDP port reachable) or two players by
 * codes (ICE through libjuice, no port forwarding). Adapted from Neo Geo Launcher (MIT, see THIRD_PARTY.md). */
#ifndef NBBM_NETPLAY_H
#define NBBM_NETPLAY_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One player's input for a frame: the joystick and button bits of its port (active high: 1 right, 2 left,
   4 down, 8 up, 64 jump, 128 attack) and NP_START / NP_COIN */
typedef struct { uint8_t joy, buttons; } np_input;
enum { NP_START = 1, NP_COIN = 2, NP_MAX = 4 };

/* The settings that change the game's course and are not part of its state: the host's DIP switches (cabinet,
   lives, difficulty, coins, ...) */
typedef struct { uint8_t sw1, sw2, pad[2]; } np_settings;

/* The launcher's side of a session */
typedef struct {
    /* keep the machine state for `frame` (any slot scheme: frames go back at most NP_KEPT - 1); its hash */
    bool (*save)(long frame, uint32_t *hash);
    /* put the state kept for `frame` back */
    bool (*load)(long frame);
    /* run one frame with every player's input; rerun: a frame run again after a rollback (not shown or heard) */
    bool (*advance)(const np_input *in, int players, long frame, bool rerun);
} np_hooks;
enum { NP_KEPT = 16 };

/* Lobby: the host waits for the others, a joiner knows the host's address (host or host:port, 7000 when left
   out). Both bind `port`, which the session binds again later. */
typedef struct {
    int  state;            /* 0 waiting, 1 every player is there (spec ready), -1 failed (netplay_error) */
    int  joined, players;  /* players there so far (the host included) */
    int  player;           /* this side's player number from 0 (-1 not yet known) */
    char spec[200];        /* for netplay_begin once ready */
} np_lobby;
bool netplay_lobby_host(int port, int players, uint32_t game_id);
bool netplay_lobby_join(const char *host, int port, uint32_t game_id);
void netplay_lobby_poll(np_lobby *l);
void netplay_lobby_close(bool leaving);   /* leaving: tell the others (the session does not start) */
/* Two players by codes, no port forwarding (ICE): the host's code goes to the other player, who answers with a
   code of its own. stun: "host[:port]" asked for this computer's public address (empty: local addresses only).
   Then poll as the lobby. */
bool netplay_code_host(int port, uint32_t game_id, const char *stun);
bool netplay_code_join(int port, uint32_t game_id, const char *stun, const char *host_code);
const char *netplay_code_local(void);          /* this side's code, NULL while still looking for addresses */
bool netplay_code_answer(const char *answer);  /* host: the other player's code */
void netplay_code_poll(np_lobby *l);
void netplay_code_close(void);
extern const char NP_CODE_PREFIX[];            /* every code starts with it */

/* this machine's address in its local network ("192.168.1.20") */
bool netplay_local_ip(char *out, size_t size);

/* A session. spec: player:host:port,host:port[,host:port,host:port], every player's address, this side's own
   included (player counts from 0). delay: frames this side's input is held back (fewer rollbacks). settings:
   this side's (the host's are the ones played with). False: netplay_error() says why. */
bool netplay_begin(const char *spec, uint32_t game_id, int delay, const np_settings *settings, const np_hooks *hooks);
/* the handshake, a step per call: 0 still waiting, 1 every side agreed (game, launcher version, players), -1
   failed (netplay_error) */
int netplay_connect(void);
void netplay_host_settings(np_settings *out);   /* after the handshake: the host's settings */
/* one pass: this side's input for its next frame; runs the frames GekkoNet asks for through the hooks.
   Returns the number of new frames to show (0: waiting, or this side ran ahead and leaves a frame out when
   may_wait), -1 when the session ended (netplay_error) */
int netplay_frame(const np_input *local, bool may_wait);
typedef struct {
    long frames, rerun, desyncs;
    unsigned rollbacks, last_rollback, max_rollback, stalls;
    float avg_rollback, ping_ms, frames_ahead;
} np_stats;
void netplay_stats(np_stats *st);
float netplay_frames_ahead(void);              /* > 0: this side runs ahead of the others */
int netplay_local_player(void);
int netplay_players(void);
bool netplay_active(void);
const char *netplay_error(void);
void netplay_end(void);

#ifdef __cplusplus
}
#endif
#endif
