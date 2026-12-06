// mp_session.h: online co-op session for 2..4 players: lobby, version and settings sync, save transfer, lockstep, desync stop
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef MP_SESSION_H
#define MP_SESSION_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define MP_PROTOCOL 2           // 2: up to 4 players, 56-word input records
#define MP_MAX_PLAYERS 4
#define MP_DEFAULT_PORT 27015

enum {
    MS_OFF,         // no session: solo
    MS_HOSTING,     // waiting for players to join
    MS_JOINING,     // waiting for the host to answer
    MS_SYNC,        // connected: checking versions, sending settings and saves
    MS_LOBBY,       // in sync, waiting for ready and start
    MS_RUNNING,     // in the game, lockstep
    MS_ENDED,       // a player left during the game; the others stay idle
    MS_DESYNC,      // the simulations differ: the game stops
    MS_FAILED,      // the session did not start; msg says why
};

typedef struct {
    int state, player;          // player: 0 host (P1), 1..3 a client (P2..P4)
    int rtt_ms, delay, stall_ms;
    int ready_local, ready_peer, files_done, files_total;   // ready_peer: all other players are ready
    uint32_t tick;
    char name[32], peer_name[32], peer_addr[64], msg[200];  // peer: the host, or on the host the first client
    int players, max_players;   // in the lobby now (with you), and the most the host takes
    int slot_ready[MP_MAX_PLAYERS], slot_char[MP_MAX_PLAYERS];  // the lobby list in join order: P1 is the host
    char names[MP_MAX_PLAYERS][32];
} mp_session_status;

// main.c: --host [port], --join ip:port, --name NAME, --lobby, --players N (host). Returns 1 when it took the option.
int mp_session_arg(int argc, char **argv, int *i);
// main.c, before the guest starts: runs the lobby until the game starts (0), or solo was chosen (1), or it failed (-1).
// frame() redraws the window (the overlay draws the lobby); NULL when there is no window.
int mp_session_lobby(void (*frame)(void));

// -1 without a session.
int mp_local_player(void);   // 0..3 in a session
void mp_session_get(mp_session_status *s);
int mp_session_lobby_open(void);

// Lobby actions for the UI (any thread).
void mp_session_host(int port);
void mp_session_join(const char *addr);   // "ip:port" or "ip" (default port)
void mp_session_set_ready(int on);
void mp_session_set_character(int c);    // COOP_CHAR_*, sent to the host until the start
void mp_session_start(void);              // host only
void mp_session_leave(void);              // back to the lobby before start; during play it ends the session for all
void mp_session_solo(void);               // close the lobby and play alone
void mp_session_quit(void);               // the program ends: tell the other players (safe in a signal handler)
void mp_session_set_name(const char *name);
int mp_session_recent(char (*addrs)[64], int max);

#ifdef __cplusplus
}
#endif
#endif
