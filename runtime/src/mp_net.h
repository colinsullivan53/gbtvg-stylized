// mp_net.h: UDP transport for netplay: links to peers, each with a reliable ordered message channel and redundant input records
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef MP_NET_H
#define MP_NET_H
#include <stdint.h>

#define MP_NET_MSG_MAX 1200     // largest reliable message
#define MP_NET_REC_BYTES 224    // one packed mp_input_rec (MP_INPUT_WORDS x 4)
#define MP_NET_PEERS 3          // links of a host: players 2..4. A client has link 0 only (the host)

enum { NET_IDLE, NET_LISTEN, NET_CONNECTING, NET_UP, NET_CLOSED };

// All calls are thread-safe. Errors land in err (n bytes). Link numbers are 0..MP_NET_PEERS-1.
int mp_net_host(uint16_t port, int max_peers, char *err, int n);
int mp_net_join(const char *host, uint16_t port, char *err, int n);
void mp_net_close(const char *reason);              // all links
void mp_net_close_peer(int peer, const char *reason);
void mp_net_release(int peer);                      // host: a closed link is free for a new player
void mp_net_accept(int on);                         // host: new players can open a link
void mp_net_bye(const char *reason);    // quit path, also from a signal handler: never blocks
int mp_net_state(void);                 // the client's link, or NET_LISTEN while the host is open
int mp_net_peer_state(int peer);
const char *mp_net_close_reason(void);
const char *mp_net_peer_reason(int peer);
void mp_net_peer_addr(int peer, char *out, int n);

// Sends, receives and resends; call often (the session thread does, every few ms).
void mp_net_service(int wait_ms);

int mp_net_send(int peer, const void *msg, int len);    // -1 when the send queue is full
int mp_net_recv(int *peer, void *msg, int cap);         // next message in order of one link: its length, or 0

// Input records: each packet repeats the ones the peer has not acknowledged.
void mp_net_send_input(int peer, uint32_t tick, const uint8_t rec[MP_NET_REC_BYTES]);
int mp_net_take_input(int peer, uint32_t tick, uint8_t rec[MP_NET_REC_BYTES]);   // 1 when the record for tick is in
void mp_net_input_base(uint32_t tick);  // the input delay: no records are sent for ticks up to here

int mp_net_rtt_ms(int peer);        // smoothed round trip, -1 before the first answer
int mp_net_rtt_min_ms(int peer);    // lowest of the last 8 samples (2 s): a busy moment does not count
uint64_t mp_net_rx_age_ms(int peer);  // time since the last packet from the peer

#endif
