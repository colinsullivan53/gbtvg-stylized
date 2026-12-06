// mp_net.c: UDP transport for netplay: up to 3 links (a star at the host), each with a reliable ordered message channel and redundant input records
// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
// ws2_32.dll is loaded at run time, so the link needs no import library.
#define WS(ret, name, args) static ret (WSAAPI *p_##name) args;
WS(int, WSAStartup, (WORD, LPWSADATA))
WS(SOCKET, socket, (int, int, int))
WS(int, bind, (SOCKET, const struct sockaddr *, int))
WS(int, sendto, (SOCKET, const char *, int, int, const struct sockaddr *, int))
WS(int, recvfrom, (SOCKET, char *, int, int, struct sockaddr *, int *))
WS(int, select, (int, fd_set *, fd_set *, fd_set *, const struct timeval *))
WS(int, ioctlsocket, (SOCKET, long, u_long *))
WS(int, closesocket, (SOCKET))
WS(int, getaddrinfo, (PCSTR, PCSTR, const ADDRINFOA *, PADDRINFOA *))
WS(void, freeaddrinfo, (PADDRINFOA))
WS(char *, inet_ntoa, (struct in_addr))
WS(int, WSAGetLastError, (void))
WS(int, setsockopt, (SOCKET, int, int, const char *, int))
WS(int, WSAIoctl, (SOCKET, DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE))
static int ws_load(void)
{
    HMODULE h = LoadLibraryA("ws2_32.dll");
    if (!h) return -1;
#define GET(name) if (!(p_##name = (void *)GetProcAddress(h, #name))) return -1;
    GET(WSAStartup) GET(socket) GET(bind) GET(sendto) GET(recvfrom) GET(select) GET(ioctlsocket) GET(closesocket)
    GET(getaddrinfo) GET(freeaddrinfo) GET(inet_ntoa) GET(WSAGetLastError) GET(setsockopt) GET(WSAIoctl)
    return 0;
}
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#define sock_err() p_WSAGetLastError()
#define ERR_AGAIN(e) ((e) == WSAEWOULDBLOCK)
// an ICMP "port unreachable" makes the next recvfrom fail: not a reason to stop reading
#define ERR_SOFT(e) ((e) == WSAECONNRESET || (e) == WSAEMSGSIZE || (e) == WSAENETRESET)
#define WSAStartup p_WSAStartup
#define socket p_socket
#define bind p_bind
#define sendto p_sendto
#define recvfrom p_recvfrom
#define select p_select
#define ioctlsocket p_ioctlsocket
#define closesocket p_closesocket
#define getaddrinfo p_getaddrinfo
#define freeaddrinfo p_freeaddrinfo
#define inet_ntoa p_inet_ntoa
#define setsockopt p_setsockopt
#undef htons
#undef ntohs
#undef htonl
#define htons(x) ((u_short)((((x) & 0xFF) << 8) | (((x) >> 8) & 0xFF)))
#define ntohs(x) htons(x)
#define htonl(x) ((u_long)__builtin_bswap32((uint32_t)(x)))
#define sock_close closesocket
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define BAD_SOCK (-1)
#define sock_close close
#define sock_err() errno
#define ERR_AGAIN(e) ((e) == EAGAIN || (e) == EWOULDBLOCK || (e) == EINTR)
#define ERR_SOFT(e) ((e) == ECONNREFUSED || (e) == ECONNRESET || (e) == EMSGSIZE)
#endif
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "mp_net.h"

#define MAGIC 0x314E4247u   // "GBN1"
#define HDR 16
#define RQ 256              // reliable messages in flight or waiting, each way
#define WINDOW 64
#define IRING 512
#define IN_PACKET 6         // input records per packet: 6 x 224 bytes fit in 1400
#define TIMEOUT_NS 10000000000ull

enum { K_REL = 1, K_ACK, K_INPUT, K_PING, K_PONG, K_BYE };

typedef struct { uint32_t seq; uint16_t len; uint64_t sent; uint8_t d[MP_NET_MSG_MAX]; } relmsg;
typedef struct { uint32_t tick; uint8_t d[MP_NET_REC_BYTES]; } netrec;

// One link. A client has one (the host); the host has one for each player that joined.
typedef struct {
    int state, need_ack;
    struct sockaddr_in addr;
    uint32_t token;
    char reason[160];
    relmsg sq[RQ], inbox[RQ];
    uint32_t send_next, send_base, recv_expect, in_head, in_tail;
    netrec out_rec[IRING], in_rec[IRING];
    uint32_t out_newest, peer_ack_tick, in_contig, out_sent_newest, ack_sent;
    uint64_t last_rx, last_ping, last_input, t_open;
    int rtt, rtt_ring[8], rtt_n;
} peer_t;

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static sock_t sock = BAD_SOCK;
static int state, hosting, accepting, max_peers = 1, recv_rr;
static char reason[160];
static peer_t peers[MP_NET_PEERS];

// Test switches: GBWII_NET_DROP (percent of sent packets), GBWII_NET_LAG_MS (one way), GBWII_NET_RECV_ERR (every Nth recv fails).
#define LAGQ 2048
static int t_drop = -1, t_lag, t_rerr;
static uint32_t t_rng = 0x9E3779B9u, t_recvs;
static struct { uint64_t due; struct sockaddr_in to; uint16_t len; uint8_t b[HDR + 1400]; } lagq[LAGQ];
static uint32_t lag_head, lag_tail;

static void test_init(void)
{
    const char *s;
    t_drop = (s = getenv("GBWII_NET_DROP")) ? atoi(s) : 0;
    t_lag = (s = getenv("GBWII_NET_LAG_MS")) ? atoi(s) : 0;
    t_rerr = (s = getenv("GBWII_NET_RECV_ERR")) ? atoi(s) : 0;
    t_rng ^= (uint32_t)rt_host_ns();
    if (t_drop || t_lag || t_rerr) fprintf(stderr, "net: test: drop %d %%, lag %d ms, recv error every %d\n", t_drop, t_lag, t_rerr);
}

static int test_roll(void)
{
    t_rng ^= t_rng << 13; t_rng ^= t_rng >> 17; t_rng ^= t_rng << 5;
    return (int)(t_rng % 100u);
}

// Every socket error is logged with its code: the first 10, then at most one line per 5 s.
static void net_err(const char *what, int code)
{
    static int count;
    static uint64_t last;
    static unsigned hidden;
    uint64_t now = rt_host_ns();
    count++;
    if (count > 10 && now - last < 5000000000ull) { hidden++; return; }
    fprintf(stderr, "net: %s failed, error %d%s", what, code, hidden ? "" : "\n");
    if (hidden) fprintf(stderr, " (%u more errors not shown)\n", hidden);
    hidden = 0;
    last = now;
}

static void wire_send(const struct sockaddr_in *to, const uint8_t *b, int n)
{
    if (sendto(sock, (const char *)b, n, 0, (const struct sockaddr *)to, sizeof *to) < 0) {
        int e = sock_err();
        net_err(ERR_AGAIN(e) ? "sendto (buffer full, packet lost)" : "sendto", e);
    }
}

static void lag_flush(uint64_t now)
{
    while (lag_head != lag_tail && lagq[lag_head % LAGQ].due <= now) {
        wire_send(&lagq[lag_head % LAGQ].to, lagq[lag_head % LAGQ].b, lagq[lag_head % LAGQ].len);
        lag_head++;
    }
}

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }

static int live(const peer_t *p) { return p->state == NET_UP || p->state == NET_CONNECTING; }

static void raw_send(peer_t *p, int kind, const void *body, int len)
{
    uint8_t b[HDR + 1400];
    if (p->state == NET_IDLE || sock == BAD_SOCK || len > 1400) return;
    put32(b, MAGIC);
    b[4] = (uint8_t)kind;
    b[5] = 0;
    b[6] = (uint8_t)len;
    b[7] = (uint8_t)(len >> 8);
    put32(b + 8, p->recv_expect);
    put32(b + 12, p->token);
    if (len) memcpy(b + HDR, body, (size_t)len);
    p->need_ack = 0;
    if (t_drop < 0) test_init();
    if (kind != K_BYE && t_drop && test_roll() < t_drop) return;
    if (kind != K_BYE && t_lag && lag_tail - lag_head < LAGQ) {
        lagq[lag_tail % LAGQ].due = rt_host_ns() + (uint64_t)t_lag * 1000000ull;
        lagq[lag_tail % LAGQ].to = p->addr;
        lagq[lag_tail % LAGQ].len = (uint16_t)(HDR + len);
        memcpy(lagq[lag_tail % LAGQ].b, b, (size_t)(HDR + len));
        lag_tail++;
        return;
    }
    wire_send(&p->addr, b, HDR + len);
}

static void reset_peer(peer_t *p)
{
    memset(p, 0, sizeof *p);
    p->rtt = -1;
    p->t_open = rt_host_ns();
}

static void reset(void)
{
    for (int i = 0; i < MP_NET_PEERS; i++) reset_peer(&peers[i]);
    hosting = accepting = recv_rr = 0;
    max_peers = 1;
    lag_head = lag_tail = 0;
    reason[0] = 0;
}

static void close_peer(peer_t *p, const char *why)
{
    if (live(p))
        for (int i = 0; i < 3; i++) raw_send(p, K_BYE, why, (int)strlen(why));
    if (p->state != NET_IDLE && p->state != NET_CLOSED && !p->reason[0]) snprintf(p->reason, sizeof p->reason, "%s", why);
    if (p->state != NET_IDLE) p->state = NET_CLOSED;
}

static int open_sock(uint16_t port, char *err, int n)
{
#ifdef _WIN32
    static int wsa;
    WSADATA w;
    if (!wsa && (ws_load() || WSAStartup(MAKEWORD(2, 2), &w))) { snprintf(err, n, "Winsock start-up failed"); return -1; }
    wsa = 1;
#endif
    if (sock != BAD_SOCK) { sock_close(sock); sock = BAD_SOCK; }
    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == BAD_SOCK) { snprintf(err, n, "cannot make a UDP socket"); return -1; }
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&a, sizeof a)) {
        snprintf(err, n, "cannot use UDP port %u (in use?)", port);
        sock_close(sock);
        sock = BAD_SOCK;
        return -1;
    }
#ifdef _WIN32
    u_long nb = 1;
    if (ioctlsocket(sock, FIONBIO, &nb)) net_err("ioctlsocket FIONBIO", sock_err());
    BOOL off = FALSE;
    DWORD got = 0;
    if (p_WSAIoctl(sock, SIO_UDP_CONNRESET, &off, sizeof off, 0, 0, &got, 0, 0)) net_err("WSAIoctl SIO_UDP_CONNRESET", sock_err());
#else
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL) | O_NONBLOCK);
#endif
    // Windows gives UDP sockets small buffers: a burst of save chunks would overflow them
    int bufsz = 1 << 20;
    if (setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (const char *)&bufsz, sizeof bufsz)) net_err("setsockopt SO_RCVBUF", sock_err());
    if (setsockopt(sock, SOL_SOCKET, SO_SNDBUF, (const char *)&bufsz, sizeof bufsz)) net_err("setsockopt SO_SNDBUF", sock_err());
    return 0;
}

int mp_net_host(uint16_t port, int peers_max, char *err, int n)
{
    pthread_mutex_lock(&mx);
    reset();
    int r = open_sock(port, err, n);
    if (!r) {
        state = NET_LISTEN;
        hosting = accepting = 1;
        max_peers = peers_max < 1 ? 1 : peers_max > MP_NET_PEERS ? MP_NET_PEERS : peers_max;
    }
    pthread_mutex_unlock(&mx);
    return r;
}

int mp_net_join(const char *host, uint16_t port, char *err, int n)
{
    struct addrinfo hints, *res = 0;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    pthread_mutex_lock(&mx);
    reset();
    int r = open_sock(0, err, n);
    if (!r && (getaddrinfo(host, 0, &hints, &res) || !res)) { snprintf(err, n, "cannot find host \"%s\"", host); r = -1; }
    if (!r) {
        peer_t *p = &peers[0];
        memcpy(&p->addr, res->ai_addr, sizeof p->addr);
        p->addr.sin_port = htons(port);
        p->token = (uint32_t)(rt_host_ns() ^ (rt_host_ns() >> 29)) | 1;
        p->state = state = NET_CONNECTING;
    }
    if (res) freeaddrinfo(res);
    pthread_mutex_unlock(&mx);
    return r;
}

void mp_net_close(const char *why)
{
    pthread_mutex_lock(&mx);
    for (int i = 0; i < MP_NET_PEERS; i++) close_peer(&peers[i], why);
    if (state != NET_CLOSED && !reason[0]) snprintf(reason, sizeof reason, "%s", why);
    state = NET_CLOSED;
    accepting = 0;
    pthread_mutex_unlock(&mx);
}

void mp_net_close_peer(int i, const char *why)
{
    if (i < 0 || i >= MP_NET_PEERS) return;
    pthread_mutex_lock(&mx);
    close_peer(&peers[i], why);
    if (!hosting) { if (!reason[0]) snprintf(reason, sizeof reason, "%s", why); state = NET_CLOSED; }
    pthread_mutex_unlock(&mx);
}

void mp_net_release(int i)
{
    if (i < 0 || i >= MP_NET_PEERS) return;
    pthread_mutex_lock(&mx);
    if (hosting && peers[i].state == NET_CLOSED) peers[i].state = NET_IDLE;
    pthread_mutex_unlock(&mx);
}

void mp_net_accept(int on)
{
    pthread_mutex_lock(&mx);
    accepting = on != 0;
    pthread_mutex_unlock(&mx);
}

void mp_net_bye(const char *why)
{
    int locked = !pthread_mutex_trylock(&mx);
    for (int i = 0; i < MP_NET_PEERS; i++) {
        peer_t *p = &peers[i];
        if (live(p))
            for (int k = 0; k < 3; k++) raw_send(p, K_BYE, why, (int)strlen(why));
        if (p->state != NET_IDLE) p->state = NET_CLOSED;
    }
    state = NET_CLOSED;
    if (locked) pthread_mutex_unlock(&mx);
}

int mp_net_state(void) { return state; }
const char *mp_net_close_reason(void) { return reason[0] || hosting ? reason : peers[0].reason; }
int mp_net_peer_state(int i) { return i >= 0 && i < MP_NET_PEERS ? peers[i].state : NET_IDLE; }
const char *mp_net_peer_reason(int i) { return i >= 0 && i < MP_NET_PEERS ? peers[i].reason : ""; }

void mp_net_peer_addr(int i, char *out, int n)
{
    pthread_mutex_lock(&mx);
    if (i >= 0 && i < MP_NET_PEERS && peers[i].state != NET_IDLE)
        snprintf(out, n, "%s:%u", inet_ntoa(peers[i].addr.sin_addr), ntohs(peers[i].addr.sin_port));
    else snprintf(out, n, "-");
    pthread_mutex_unlock(&mx);
}

int mp_net_send(int i, const void *msg, int len)
{
    int r = -1;
    if (i < 0 || i >= MP_NET_PEERS) return -1;
    pthread_mutex_lock(&mx);
    peer_t *p = &peers[i];
    if (len <= MP_NET_MSG_MAX && p->send_next - p->send_base < RQ) {
        relmsg *m = &p->sq[p->send_next % RQ];
        m->seq = p->send_next++;
        m->len = (uint16_t)len;
        m->sent = 0;
        memcpy(m->d, msg, (size_t)len);
        r = 0;
    }
    pthread_mutex_unlock(&mx);
    return r;
}

int mp_net_recv(int *from, void *msg, int cap)
{
    int r = 0;
    pthread_mutex_lock(&mx);
    for (int k = 0; k < MP_NET_PEERS && !r; k++) {
        int i = (recv_rr + k) % MP_NET_PEERS;
        peer_t *p = &peers[i];
        if (p->in_head == p->in_tail) continue;
        relmsg *m = &p->inbox[p->in_head++ % RQ];
        r = m->len < cap ? m->len : cap;
        memcpy(msg, m->d, (size_t)r);
        *from = i;
        recv_rr = i + 1;
    }
    pthread_mutex_unlock(&mx);
    return r;
}

void mp_net_send_input(int i, uint32_t tick, const uint8_t rec[MP_NET_REC_BYTES])
{
    if (i < 0 || i >= MP_NET_PEERS) return;
    pthread_mutex_lock(&mx);
    peer_t *p = &peers[i];
    p->out_rec[tick % IRING].tick = tick;
    memcpy(p->out_rec[tick % IRING].d, rec, MP_NET_REC_BYTES);
    if (tick > p->out_newest) p->out_newest = tick;
    pthread_mutex_unlock(&mx);
}

int mp_net_take_input(int i, uint32_t tick, uint8_t rec[MP_NET_REC_BYTES])
{
    int r = 0;
    if (i < 0 || i >= MP_NET_PEERS) return 0;
    pthread_mutex_lock(&mx);
    netrec *n = &peers[i].in_rec[tick % IRING];
    if (n->tick == tick && tick) { memcpy(rec, n->d, MP_NET_REC_BYTES); r = 1; }
    pthread_mutex_unlock(&mx);
    return r;
}

void mp_net_input_base(uint32_t tick)
{
    pthread_mutex_lock(&mx);
    for (int i = 0; i < MP_NET_PEERS; i++) {
        peer_t *p = &peers[i];
        if (p->in_contig < tick) p->in_contig = tick;
        if (p->peer_ack_tick < tick) p->peer_ack_tick = tick;
        while (p->in_rec[(p->in_contig + 1) % IRING].tick == p->in_contig + 1) p->in_contig++;
    }
    pthread_mutex_unlock(&mx);
}

int mp_net_rtt_ms(int i) { return i >= 0 && i < MP_NET_PEERS ? peers[i].rtt : -1; }

int mp_net_rtt_min_ms(int i)
{
    int m = -1;
    if (i < 0 || i >= MP_NET_PEERS) return -1;
    pthread_mutex_lock(&mx);
    peer_t *p = &peers[i];
    for (int k = 0; k < p->rtt_n && k < 8; k++) if (m < 0 || p->rtt_ring[k] < m) m = p->rtt_ring[k];
    pthread_mutex_unlock(&mx);
    return m;
}

uint64_t mp_net_rx_age_ms(int i)
{
    if (i < 0 || i >= MP_NET_PEERS || !peers[i].last_rx) return 0;
    return (rt_host_ns() - peers[i].last_rx) / 1000000;
}

static peer_t *find_peer(const struct sockaddr_in *from, uint32_t tok)
{
    for (int i = 0; i < MP_NET_PEERS; i++) {
        peer_t *p = &peers[i];
        if (p->state != NET_IDLE && from->sin_addr.s_addr == p->addr.sin_addr.s_addr && from->sin_port == p->addr.sin_port && tok == p->token)
            return p;
    }
    return 0;
}

// Host: a player that cannot get a link hears why at once, not after the 10 s time-out.
static void refuse(const struct sockaddr_in *to, uint32_t tok, const char *why)
{
    uint8_t b[HDR + 64];
    int len = (int)strlen(why);
    put32(b, MAGIC);
    b[4] = K_BYE;
    b[5] = 0;
    b[6] = (uint8_t)len;
    b[7] = 0;
    put32(b + 8, 0);
    put32(b + 12, tok);
    memcpy(b + HDR, why, (size_t)len);
    wire_send(to, b, HDR + len);
}

static void on_packet(const uint8_t *b, int n, const struct sockaddr_in *from, uint64_t now)
{
    if (n < HDR || get32(b) != MAGIC) return;
    int kind = b[4], len = b[6] | b[7] << 8;
    uint32_t ack = get32(b + 8), tok = get32(b + 12);
    const uint8_t *d = b + HDR;
    if (len > n - HDR) return;
    peer_t *p = find_peer(from, tok);
    if (!p) {
        // a new player opens with reliable message 0 and takes the first free link
        if (!hosting || state == NET_CLOSED) return;
        if (kind != K_REL || len < 4 || get32(d) != 0) return;
        if (!accepting) { refuse(from, tok, "the game has started"); return; }
        for (int i = 0; i < max_peers && !p; i++) if (peers[i].state == NET_IDLE) p = &peers[i];
        if (!p) { refuse(from, tok, "the session is full"); return; }
        reset_peer(p);
        p->addr = *from;
        p->token = tok;
        p->state = NET_UP;
    }
    if (p->state == NET_CONNECTING && kind == K_BYE) {
        snprintf(p->reason, sizeof p->reason, "the host refused: %.*s", len > 100 ? 100 : len, (const char *)d);
        snprintf(reason, sizeof reason, "%s", p->reason);
        p->state = state = NET_CLOSED;
        return;
    }
    if (p->state == NET_CONNECTING) p->state = state = NET_UP;
    if (p->state != NET_UP) return;
    p->last_rx = now;
    if ((int32_t)(ack - p->send_base) > 0 && (int32_t)(ack - p->send_next) <= 0) p->send_base = ack;
    switch (kind) {
    case K_REL: {
        if (len < 4) return;
        uint32_t seq = get32(d);
        p->need_ack = 1;
        if (seq != p->recv_expect || p->in_tail - p->in_head >= RQ || len - 4 > MP_NET_MSG_MAX) return;
        relmsg *m = &p->inbox[p->in_tail++ % RQ];
        m->len = (uint16_t)(len - 4);
        memcpy(m->d, d + 4, (size_t)(len - 4));
        p->recv_expect++;
        break;
    }
    case K_INPUT: {
        if (len < 12) return;
        uint32_t pa = get32(d), first = get32(d + 4);
        int cnt = d[8];
        if (pa > p->peer_ack_tick) p->peer_ack_tick = pa;
        if (len < 12 + cnt * MP_NET_REC_BYTES) return;
        for (int i = 0; i < cnt; i++) {
            uint32_t t = first + (uint32_t)i;
            if (t <= p->in_contig || t - p->in_contig >= IRING) continue;
            p->in_rec[t % IRING].tick = t;
            memcpy(p->in_rec[t % IRING].d, d + 12 + i * MP_NET_REC_BYTES, MP_NET_REC_BYTES);
        }
        while (p->in_rec[(p->in_contig + 1) % IRING].tick == p->in_contig + 1) p->in_contig++;
        break;
    }
    case K_PING:
        raw_send(p, K_PONG, d, len >= 8 ? 8 : 0);
        break;
    case K_PONG:
        if (len >= 8) {
            uint64_t t0 = get64(d);
            if (t0 > now) break;
            int s = (int)((now - t0) / 1000000);
            p->rtt = p->rtt < 0 ? s : (p->rtt * 7 + s) / 8;
            p->rtt_ring[p->rtt_n++ % 8] = s;
        }
        break;
    case K_BYE:
        if (hosting) snprintf(p->reason, sizeof p->reason, "%.*s", len > 100 ? 100 : len, (const char *)d);
        else snprintf(p->reason, sizeof p->reason, "the host left (%.*s)", len > 100 ? 100 : len, (const char *)d);
        p->state = NET_CLOSED;
        if (!hosting) { snprintf(reason, sizeof reason, "%s", p->reason); state = NET_CLOSED; }
        break;
    }
}

// Sends every record the peer has not acknowledged, oldest first. The ack rides along, also alone.
static void send_input(peer_t *p, uint64_t now)
{
    int fresh = p->out_newest != p->out_sent_newest, ackd = p->in_contig != p->ack_sent;
    uint64_t again = p->rtt < 0 ? 30000000ull : (uint64_t)(p->rtt + 10) * 1000000ull;
    if (again < 30000000ull) again = 30000000ull;
    if (again > 250000000ull) again = 250000000ull;
    if (!fresh && !ackd && (p->out_newest <= p->peer_ack_tick || now - p->last_input < again)) return;
    uint8_t b[12 + IN_PACKET * MP_NET_REC_BYTES];
    uint32_t t = p->peer_ack_tick + 1;
    int packets = 0;
    do {
        uint32_t first = t;
        int cnt = 0;
        while (t <= p->out_newest && cnt < IN_PACKET) {
            if (p->out_rec[t % IRING].tick != t) {
                if (cnt) break;
                first = ++t;
                continue;
            }
            memcpy(b + 12 + cnt * MP_NET_REC_BYTES, p->out_rec[t % IRING].d, MP_NET_REC_BYTES);
            cnt++;
            t++;
        }
        put32(b, p->in_contig);
        put32(b + 4, cnt ? first : 0);
        b[8] = (uint8_t)cnt;
        b[9] = b[10] = b[11] = 0;
        raw_send(p, K_INPUT, b, 12 + cnt * MP_NET_REC_BYTES);
        packets++;
    } while (t <= p->out_newest && packets < 16);
    p->ack_sent = p->in_contig;
    p->out_sent_newest = p->out_newest;
    p->last_input = now;
}

static void service_peer(peer_t *p, uint64_t now)
{
    uint64_t rto = p->rtt < 0 ? 200000000ull : (uint64_t)(p->rtt * 2 + 50) * 1000000ull;
    if (rto > 1000000000ull) rto = 1000000000ull;
    for (uint32_t s = p->send_base; s != p->send_next && s - p->send_base < WINDOW; s++) {
        relmsg *m = &p->sq[s % RQ];
        if (m->sent && now - m->sent < rto) continue;
        uint8_t pkt[4 + MP_NET_MSG_MAX];
        put32(pkt, m->seq);
        memcpy(pkt + 4, m->d, m->len);
        raw_send(p, K_REL, pkt, 4 + m->len);
        m->sent = now;
    }
    if (p->state == NET_UP) {
        send_input(p, now);
        if (now - p->last_ping > 250000000ull) {
            uint8_t t[8];
            put64(t, now);
            raw_send(p, K_PING, t, 8);
            p->last_ping = now;
        }
    }
    if (p->need_ack) raw_send(p, K_ACK, 0, 0);
    uint64_t since = p->last_rx ? p->last_rx : p->t_open;
    if (now - since > TIMEOUT_NS) {
        snprintf(p->reason, sizeof p->reason, p->state == NET_UP ? "the connection timed out" : "no answer from the host");
        p->state = NET_CLOSED;
        if (!hosting) { snprintf(reason, sizeof reason, "%s", p->reason); state = NET_CLOSED; }
    }
}

void mp_net_service(int wait_ms)
{
    if (sock != BAD_SOCK && wait_ms > 0) {
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(sock, &rs);
        struct timeval tv = { 0, wait_ms * 1000 };
        select((int)sock + 1, &rs, 0, 0, &tv);
    }
    pthread_mutex_lock(&mx);
    if (sock == BAD_SOCK || state == NET_IDLE || state == NET_CLOSED) { pthread_mutex_unlock(&mx); return; }
    uint64_t now = rt_host_ns();
    uint8_t b[2048];
    for (int i = 0; i < 4096; i++) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int n = (int)recvfrom(sock, (char *)b, sizeof b, 0, (struct sockaddr *)&from, &fl);
        if (t_rerr > 0 && ++t_recvs % (uint32_t)t_rerr == 0 && n > 0) {
            net_err("recvfrom (test error)", 10054);
            continue;
        }
        if (n < 0) {
            int e = sock_err();
            if (ERR_AGAIN(e)) break;
            net_err("recvfrom", e);
            if (ERR_SOFT(e)) continue;
            break;
        }
        if (n > 0) on_packet(b, n, &from, now);
    }
    lag_flush(now);
    for (int i = 0; i < MP_NET_PEERS; i++) if (live(&peers[i])) service_peer(&peers[i], now);
    pthread_mutex_unlock(&mx);
}
