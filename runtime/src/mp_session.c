// mp_session.c: online co-op session for 2..4 players: lobby, version and settings sync, save transfer, lockstep, desync stop
// SPDX-License-Identifier: GPL-3.0-or-later
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <unistd.h>
#endif
#include "rt.h"
#include "settings.h"
#include "game_tweaks.h"
#include "mp_det.h"
#include "mp_input.h"
#include "mp_net.h"
#include "mp_session.h"

_Static_assert(MP_NET_REC_BYTES == MP_INPUT_WORDS * 4, "one input record per net record");
_Static_assert(MP_NET_PEERS + 1 <= MP_MAX_PLAYERS && MP_MAX_PLAYERS <= MP_CHANNELS, "a channel for each player");

#define CORRUPT_ADDR 0x93FFFF00u    // top of MEM2, unused: GBWII_NET_CORRUPT_AT flips a byte here
#define HASH_RING 64
#define RELAY_RING 512

enum { M_HELLO = 1, M_WELCOME, M_REJECT, M_SETTING, M_FILE, M_FILES_DONE, M_READY, M_START, M_HASH, M_DESYNC, M_ROSTER, M_CHAR };

// Settings that change the simulation. The host's values apply on all peers (MULTIPLAYER.md).
static const char *const sim_env[] = {
    "GBWII_WIDESCREEN", "GBWII_FPS", "GBWII_SKIPLOGOS", "GBWII_CAMERA", "GBWII_WRANGLE", "GBWII_AIM_ASSIST",
    "GBWII_PITCH_MIN", "GBWII_PITCH_MAX", "GBWII_CAM_POS_SPRING", "GBWII_BEAM_AIM",
};
static struct { const char *key; int *v; } sim_set[] = {
    { "widescreen", &settings.widescreen }, { "fps_cap", &settings.fps_cap }, { "skip_logos", &settings.skip_logos },
    { "camera_mode", &settings.camera_mode }, { "camera_wrangle", &settings.camera_wrangle }, { "aim_assist", &settings.aim_assist },
    { "beam_aim", &settings.beam_aim }, { "hub_coop", &settings.hub_coop },
    { "coop_players", &settings.coop_players }, { "p1_character", &settings.coop_char[0] }, { "p2_character", &settings.coop_char[1] },
    { "p3_character", &settings.coop_char[2] }, { "p4_character", &settings.coop_char[3] },
};


static pthread_mutex_t smx = PTHREAD_MUTEX_INITIALIZER;
static mp_session_status st;
static int cli_port = -1, cli_lobby, cli_players, thread_up, lobby_open, started, want_solo, auto_ready, auto_start, start_req;
static char cli_join[96];
static void (*present)(void);
static char exe_dir[1024], sess_dir[1200];
static uint64_t build_id, disc_id;

// host: what goes to each client
static char **out_set;
static int n_out_set;
static struct { char rel[256]; uint32_t size; } *files;
static int n_files;
typedef struct {
    int used, seq, sent_settings, sent_done, file_i, ready, character, slot;
    uint64_t refused_at;    // a refused link closes a moment later, so the refusal can arrive
    uint32_t file_off;
    FILE *src;
    char name[32], addr[64];
} link_t;
static link_t lk[MP_NET_PEERS];
static int join_seq, link_of[MP_MAX_PLAYERS];   // link_of[slot]: the host's link of that player, -1 for the host
// client: what came from the host
static char **in_set;
static int n_in_set;
static FILE *in_file;
static int start_chars[MP_MAX_PLAYERS];

static struct { uint32_t tick; uint64_t meta[4], b[MP_HASH_BLOCKS]; } lhash[HASH_RING], rhash[MP_NET_PEERS][HASH_RING];
static FILE *lhash_f, *rhash_f;
static uint32_t hash_every = 30, corrupt_at, desync_tick;
static uint64_t stall_since, last_present;
static int stall_logged = -1;

// host relay: its own records, and the next tick each client gets
static pthread_mutex_t rmx = PTHREAD_MUTEX_INITIALIZER;
static mp_input_rec own[RELAY_RING];
static uint32_t relay_next[MP_NET_PEERS];

static void st_msg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void st_msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(st.msg, sizeof st.msg, fmt, ap);
    va_end(ap);
    printf("netplay: %s\n", st.msg);
}

static void set_state(int s)
{
    static const char *const names[] = { "off", "hosting", "joining", "sync", "lobby", "running", "ended", "desync", "failed" };
    if (st.state == s) return;
    st.state = s;
    printf("netplay: state %s\n", names[s]);
}

static void host_sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts = { 0, ms * 1000000L };
    nanosleep(&ts, 0);
#endif
}

static void set_env(const char *k, const char *v)
{
#ifdef _WIN32
    _putenv_s(k, v ? v : "");
#else
    if (v && *v) setenv(k, v, 1); else unsetenv(k);
#endif
}

static int mkdir1(const char *p)
{
#ifdef _WIN32
    return _mkdir(p);
#else
    return mkdir(p, 0755);
#endif
}

static void mkdirs(const char *path)
{
    char b[1300];
    snprintf(b, sizeof b, "%s", path);
    for (char *p = b + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir1(b); *p = '/'; }
    mkdir1(b);
}

static uint64_t fnv_file(const char *path, uint64_t h, size_t limit)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    static uint8_t buf[1 << 16];
    size_t n, total = 0;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0 && (!limit || total < limit)) {
        if (limit && total + n > limit) n = limit - total;
        for (size_t i = 0; i < n; i++) h = (h ^ buf[i]) * 0x100000001B3ull;
        total += n;
    }
    fclose(f);
    return h;
}

static void ids(void)
{
    char p[1300];
    extern const char *dvd_root;
#ifdef _WIN32
    GetModuleFileNameA(NULL, p, sizeof p);
#else
    ssize_t k = readlink("/proc/self/exe", p, sizeof p - 1);
    p[k > 0 ? k : 0] = 0;
#endif
    build_id = fnv_file(p, 0xCBF29CE484222325ull, 0);
    snprintf(p, sizeof p, "%s/../sys/main.dol", dvd_root ? dvd_root : ".");
    disc_id = fnv_file(p, 0xCBF29CE484222325ull, 0);
    snprintf(p, sizeof p, "%s/../sys/boot.bin", dvd_root ? dvd_root : ".");
    disc_id = fnv_file(p, disc_id, 6);
    printf("netplay: build %016llx, disc %016llx\n", (unsigned long long)build_id, (unsigned long long)disc_id);
}

static void make_sess_dir(void)
{
    if (sess_dir[0]) return;
    time_t t = time(0);
    struct tm *tm = localtime(&t);
    snprintf(sess_dir, sizeof sess_dir, "%s/netplay/%04d%02d%02d-%02d%02d%02d-p%d", exe_dir, tm->tm_year + 1900, tm->tm_mon + 1,
             tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec, st.player + 1);
    mkdirs(sess_dir);
    printf("netplay: session folder %s\n", sess_dir);
}

static int max_players(void)
{
    int n = cli_players ? cli_players : settings.net_max_players;
    return n < 2 ? 2 : n > MP_MAX_PLAYERS ? MP_MAX_PLAYERS : n;
}

static int is_host(void) { return st.player == 0; }

// ---- messages ----

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static void send_text(int to, int type, const char *s)
{
    uint8_t m[MP_NET_MSG_MAX];
    int n = (int)strlen(s);
    if (n > MP_NET_MSG_MAX - 1) n = MP_NET_MSG_MAX - 1;
    m[0] = (uint8_t)type;
    memcpy(m + 1, s, (size_t)n);
    mp_net_send(to, m, n + 1);
}

static void send_u32(int to, int type, uint32_t v)
{
    uint8_t m[5];
    m[0] = (uint8_t)type;
    put32(m + 1, v);
    mp_net_send(to, m, 5);
}

// Host: to every client in the game (or, before the start, every accepted one).
static void send_all(const void *m, int n, int except)
{
    for (int i = 0; i < MP_NET_PEERS; i++) if (lk[i].used && i != except) mp_net_send(i, m, n);
}

// Byte 61 is the joining player's rookie; a version 1 host reads only the first 61.
static void send_hello(void)
{
    uint8_t m[1 + 4 + 8 + 8 + 8 + 32 + 1];
    m[0] = M_HELLO;
    put32(m + 1, MP_PROTOCOL);
    memcpy(m + 5, &build_id, 8);
    memcpy(m + 13, &disc_id, 8);
    memcpy(m + 21, &mp_det_k, 8);
    memset(m + 29, 0, 32);
    snprintf((char *)m + 29, 32, "%s", st.name);
    m[61] = (uint8_t)settings.net_character;
    mp_net_send(0, m, sizeof m);
}

static int links_used(void)
{
    int n = 0;
    for (int i = 0; i < MP_NET_PEERS; i++) n += lk[i].used;
    return n;
}

// Host: the lobby list in join order. Slot k of the list is P(k+1) unless a player leaves first.
static void roster(void)
{
    int n = 1, order[MP_NET_PEERS], no = 0;
    for (int i = 0; i < MP_NET_PEERS; i++) if (lk[i].used) order[no++] = i;
    for (int a = 1; a < no; a++)
        for (int b = a; b > 0 && lk[order[b]].seq < lk[order[b - 1]].seq; b--) { int t = order[b]; order[b] = order[b - 1]; order[b - 1] = t; }
    memset(st.names, 0, sizeof st.names);
    snprintf(st.names[0], sizeof st.names[0], "%s", st.name);
    st.slot_ready[0] = st.ready_local;
    st.slot_char[0] = settings.net_character;
    for (int k = 0; k < no; k++, n++) {
        link_t *l = &lk[order[k]];
        snprintf(st.names[n], sizeof st.names[n], "%s", l->name);
        st.slot_ready[n] = l->ready && l->sent_done;
        st.slot_char[n] = l->character;
    }
    st.players = n;
    st.ready_peer = no > 0;
    for (int k = 1; k < n; k++) st.ready_peer &= st.slot_ready[k];
    snprintf(st.peer_name, sizeof st.peer_name, "%s", no ? lk[order[0]].name : "");
    if (no) snprintf(st.peer_addr, sizeof st.peer_addr, "%s", lk[order[0]].addr);
    uint8_t m[2 + MP_MAX_PLAYERS * 34];
    m[0] = M_ROSTER;
    m[1] = (uint8_t)n;
    for (int k = 0; k < n; k++) {
        m[2 + k * 34] = (uint8_t)st.slot_ready[k];
        m[3 + k * 34] = (uint8_t)st.slot_char[k];
        memcpy(m + 4 + k * 34, st.names[k], 32);
    }
    for (int i = 0; i < MP_NET_PEERS; i++) if (lk[i].used && lk[i].sent_done) mp_net_send(i, m, 2 + n * 34);
}

static void add_set(const char *s)
{
    out_set = realloc(out_set, sizeof *out_set * (size_t)(n_out_set + 1));
    out_set[n_out_set++] = strdup(s);
}

static void collect_settings(void)
{
    char b[600];
    for (unsigned i = 0; i < sizeof sim_env / sizeof *sim_env; i++) {
        const char *v = getenv(sim_env[i]);
        snprintf(b, sizeof b, "env:%s=%s", sim_env[i], v ? v : "");
        add_set(b);
    }
    for (unsigned i = 0; i < sizeof sim_set / sizeof *sim_set; i++) {
        snprintf(b, sizeof b, "set:%s=%d", sim_set[i].key, *sim_set[i].v);
        add_set(b);
    }
    int n = tweaks_count_sim_overrides();
    for (int i = 0; i < n; i++) {
        tweak_override o;
        if (tweaks_sim_override(i, &o)) { snprintf(b, sizeof b, "tweak:%s\t%s=%.9g", o.cat, o.name, (double)o.value); add_set(b); }
    }
}

static const char *nand_root(char *out, int n)
{
    const char *e = getenv("GBWII_NAND_ROOT");
    if (e && *e) snprintf(out, n, "%s", e);
    else snprintf(out, n, "%s/saves", exe_dir);
    return out;
}

static void walk(const char *root, const char *rel)
{
    char p[1600];
    snprintf(p, sizeof p, "%s%s%s", root, *rel ? "/" : "", rel);
    DIR *d = opendir(p);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char r[256], full[1900];
        if (strlen(rel) + strlen(e->d_name) + 2 > sizeof r) continue;
        snprintf(r, sizeof r, "%s%s%.200s", rel, *rel ? "/" : "", e->d_name);
        snprintf(full, sizeof full, "%s/%s", root, r);
        struct stat sb;
        if (stat(full, &sb)) continue;
        if (S_ISDIR(sb.st_mode)) walk(root, r);
        else if (S_ISREG(sb.st_mode) && sb.st_size < (64 << 20)) {
            files = realloc(files, sizeof *files * (size_t)(n_files + 1));
            snprintf(files[n_files].rel, sizeof files[n_files].rel, "%s", r);
            files[n_files++].size = (uint32_t)sb.st_size;
        }
    }
    closedir(d);
}

static void drop_link(int i)
{
    if (lk[i].src) fclose(lk[i].src);
    memset(&lk[i], 0, sizeof lk[i]);
    mp_net_release(i);
}

// Host: settings, then the saves in chunks to one client, as fast as its send queue takes them.
static void pump_host(int i)
{
    link_t *l = &lk[i];
    if (!l->used || l->sent_done) return;
    if (!l->sent_settings) {
        for (int k = 0; k < n_out_set; k++) send_text(i, M_SETTING, out_set[k]);
        l->sent_settings = 1;
        st.files_total = n_files;
    }
    char root[1100];
    nand_root(root, sizeof root);
    while (l->file_i < n_files) {
        uint8_t m[MP_NET_MSG_MAX];
        int pl = (int)strlen(files[l->file_i].rel);
        int room = MP_NET_MSG_MAX - (1 + 2 + pl + 8);
        uint32_t left = files[l->file_i].size - l->file_off, take = left < (uint32_t)room ? left : (uint32_t)room;
        char full[1400];
        snprintf(full, sizeof full, "%s/%s", root, files[l->file_i].rel);
        // one open per file: an open per chunk held this thread for 100s of ms on Windows
        if (!l->src && !(l->src = fopen(full, "rb"))) { l->file_i++; l->file_off = 0; continue; }
        fseek(l->src, (long)l->file_off, SEEK_SET);
        m[0] = M_FILE;
        m[1] = (uint8_t)pl;
        m[2] = (uint8_t)(pl >> 8);
        memcpy(m + 3, files[l->file_i].rel, (size_t)pl);
        put32(m + 3 + pl, l->file_off);
        put32(m + 7 + pl, files[l->file_i].size);
        size_t got = take ? fread(m + 11 + pl, 1, take, l->src) : 0;
        if (mp_net_send(i, m, 11 + pl + (int)got)) return;
        l->file_off += (uint32_t)got;
        if (l->file_off >= files[l->file_i].size || got < take) {
            fclose(l->src);
            l->src = 0;
            l->file_i++;
            l->file_off = 0;
            st.files_done = l->file_i;
        }
    }
    if (mp_net_send(i, (uint8_t[5]){ M_FILES_DONE, (uint8_t)n_files, (uint8_t)(n_files >> 8), 0, 0 }, 5)) return;
    l->sent_done = 1;
    st_msg("%s joined, saves sent (%d files)", l->name, n_files);
    roster();
}

static int safe_rel(const char *r)
{
    return *r && *r != '/' && *r != '\\' && !strstr(r, "..") && !strchr(r, ':');
}

static void client_file(const uint8_t *m, int n)
{
    int pl = m[1] | m[2] << 8;
    if (pl <= 0 || pl > 255 || n < 11 + pl) return;
    char rel[256], full[1600];
    memcpy(rel, m + 3, (size_t)pl);
    rel[pl] = 0;
    uint32_t off = get32(m + 3 + pl);
    if (!safe_rel(rel)) return;
    snprintf(full, sizeof full, "%s/saves/%s", sess_dir, rel);
    if (off == 0) {
        char dir[1600];
        snprintf(dir, sizeof dir, "%s", full);
        char *s = strrchr(dir, '/');
        if (s) { *s = 0; mkdirs(dir); }
        if (in_file) fclose(in_file);
        in_file = fopen(full, "wb");
        st.files_total++;
    }
    if (in_file) fwrite(m + 11 + pl, 1, (size_t)(n - 11 - pl), in_file);
    if (in_file && off + (uint32_t)(n - 11 - pl) >= get32(m + 7 + pl)) { fclose(in_file); in_file = 0; st.files_done++; }
}

static void write_hash_rec(FILE *f, uint32_t tick, const uint64_t meta[4], const uint64_t b[MP_HASH_BLOCKS])
{
    if (!f) return;
    uint64_t rec[4 + MP_HASH_BLOCKS];
    memcpy(rec, meta, 32);
    rec[1] = tick;
    memcpy(rec + 4, b, 8 * MP_HASH_BLOCKS);
    fwrite(rec, sizeof rec, 1, f);
    fflush(f);
}

static FILE *open_hash_file(const char *name)
{
    char p[1400];
    snprintf(p, sizeof p, "%s/%s", sess_dir, name);
    FILE *f = fopen(p, "wb");
    uint32_t h[4] = { 0x48574247u, 1, MP_HASH_BLOCKS, 20 };
    if (f) fwrite(h, sizeof h, 1, f);
    return f;
}

static void desync(uint32_t tick, const char *how)
{
    if (st.state == MS_DESYNC) return;
    desync_tick = tick;
    set_state(MS_DESYNC);
    char p[1400];
    snprintf(p, sizeof p, "%s/report.txt", sess_dir);
    FILE *f = fopen(p, "w");
    if (f) {
        fprintf(f, "desync at input tick %u (%s)\nplayer %d of %d (%s), peer %s at %s\nbuild %016llx disc %016llx K %llu delay %d\n",
                tick, how, st.player + 1, st.players, st.name, st.peer_name, st.peer_addr, (unsigned long long)build_id,
                (unsigned long long)disc_id, (unsigned long long)mp_det_k, st.delay);
        fprintf(f, "files: local.hash, remote.hash (tools/mp_hashcmp.py), inputs.bin (GBWII_INPUT_REPLAY)\n");
        fclose(f);
    }
    st_msg("The games went out of sync at tick %u (%s). The game stops. Report: %s", tick, how, sess_dir);
}

// Each client compares with the host. The host compares with each client and tells all of them.
static void compare_locked(uint32_t tick)
{
    int l = tick / hash_every % HASH_RING;
    if (lhash[l].tick != tick || st.state != MS_RUNNING) return;
    for (int i = 0; i < MP_NET_PEERS; i++) {
        if (rhash[i][l].tick != tick || (is_host() && !lk[i].used)) continue;
        char bl[160] = "";
        int nb = 0;
        for (int k = 0; k < MP_HASH_BLOCKS; k++)
            if (lhash[l].b[k] != rhash[i][l].b[k] && nb++ < 6) {
                uint32_t a = k < 24 ? 0x80000000u + ((uint32_t)k << 20) : 0x90000000u + ((uint32_t)(k - 24) << 20);
                snprintf(bl + strlen(bl), sizeof bl - strlen(bl), " %08x", a);
            }
        if (!nb) continue;
        char how[240];
        if (is_host()) snprintf(how, sizeof how, "P%d: %d RAM blocks differ:%s", lk[i].slot + 1, nb, bl);
        else snprintf(how, sizeof how, "%d RAM blocks differ:%s", nb, bl);
        desync(tick, how);
        if (is_host()) {
            uint8_t m[5] = { M_DESYNC };
            put32(m + 1, tick);
            send_all(m, 5, -1);
        } else send_u32(0, M_DESYNC, tick);
        return;
    }
}

static void host_hello(int from, const uint8_t *m, int n)
{
    link_t *l = &lk[from];
    if (n < 61 || l->used || l->refused_at) return;
    uint64_t b, d, k;
    char name[32];
    memcpy(&b, m + 5, 8); memcpy(&d, m + 13, 8); memcpy(&k, m + 21, 8);
    snprintf(name, sizeof name, "%.31s", (const char *)m + 29);
    const char *why = get32(m + 1) != MP_PROTOCOL ? "a different netplay version"
                    : b != build_id ? "a different gbwii.exe (all players need the same build)"
                    : d != disc_id ? "a different game disc" : k != mp_det_k ? "a different --det-k"
                    : started || st.state >= MS_RUNNING ? "the game has started"
                    : links_used() + 1 >= max_players() ? "the session is full" : 0;
    if (why) {
        send_text(from, M_REJECT, why);
        l->refused_at = rt_host_ns();
        st_msg("%s could not join: %s", name, why);
        return;
    }
    l->used = 1;
    l->seq = ++join_seq;
    l->character = n >= 62 && m[61] <= COOP_CHAR_FEMALE ? m[61] : COOP_CHAR_AUTO;
    snprintf(l->name, sizeof l->name, "%s", name);
    mp_net_peer_addr(from, l->addr, sizeof l->addr);
    uint8_t w[34] = { M_WELCOME };
    snprintf((char *)w + 1, 32, "%s", st.name);
    w[33] = (uint8_t)links_used();
    mp_net_send(from, w, sizeof w);
    if (st.state == MS_HOSTING) set_state(MS_SYNC);
    st_msg("%s is joining from %s", l->name, l->addr);
    roster();
}

static void on_msg(int from, const uint8_t *m, int n)
{
    switch (m[0]) {
    case M_HELLO:
        if (is_host()) host_hello(from, m, n);
        break;
    case M_WELCOME:
        if (is_host()) return;
        if (n >= 2) snprintf(st.peer_name, sizeof st.peer_name, "%.31s", (const char *)m + 1);
        if (n >= 34 && m[33] >= 1 && m[33] < MP_MAX_PLAYERS) st.player = m[33];
        mp_net_peer_addr(0, st.peer_addr, sizeof st.peer_addr);
        make_sess_dir();
        set_state(MS_SYNC);
        st_msg("connected to %s, getting settings and saves", st.peer_name);
        {
            // remember the host, newest first
            char p[1100], list[8][64];
            int k = mp_session_recent(list, 8);
            snprintf(p, sizeof p, "%s/netplay_hosts.txt", exe_dir);
            FILE *f = fopen(p, "w");
            if (f) {
                fprintf(f, "%s\n", cli_join);
                for (int i = 0; i < k; i++) if (strcmp(list[i], cli_join)) fprintf(f, "%s\n", list[i]);
                fclose(f);
            }
        }
        break;
    case M_REJECT:
        if (is_host()) return;
        set_state(MS_FAILED);
        st_msg("the host refused: %.*s", n - 1, (const char *)m + 1);
        mp_net_close("refused");
        break;
    case M_SETTING:
        if (is_host()) return;
        in_set = realloc(in_set, sizeof *in_set * (size_t)(n_in_set + 1));
        in_set[n_in_set] = malloc((size_t)n);
        memcpy(in_set[n_in_set], m + 1, (size_t)(n - 1));
        in_set[n_in_set++][n - 1] = 0;
        break;
    case M_FILE:
        if (!is_host()) client_file(m, n);
        break;
    case M_FILES_DONE:
        if (is_host()) return;
        set_state(MS_LOBBY);
        st_msg("in the lobby of %s: %d settings, %d save files", st.peer_name, n_in_set, st.files_done);
        if (st.ready_local) send_u32(0, M_READY, 1);
        break;
    case M_READY:
        if (!is_host() || n < 5 || !lk[from].used) return;
        lk[from].ready = get32(m + 1) != 0;
        st_msg("%s is %s", lk[from].name, lk[from].ready ? "ready" : "not ready");
        roster();
        break;
    case M_CHAR:
        if (!is_host() || n < 2 || !lk[from].used || m[1] > COOP_CHAR_FEMALE) return;
        lk[from].character = m[1];
        roster();
        break;
    case M_ROSTER:
        if (is_host() || n < 2 || m[1] > MP_MAX_PLAYERS || n < 2 + m[1] * 34) return;
        st.players = m[1];
        memset(st.names, 0, sizeof st.names);
        for (int k = 0; k < st.players; k++) {
            st.slot_ready[k] = m[2 + k * 34];
            st.slot_char[k] = m[3 + k * 34];
            memcpy(st.names[k], m + 4 + k * 34, 31);
        }
        st.ready_peer = st.slot_ready[0];
        break;
    case M_START:
        if (is_host() || n < 5) return;
        st.delay = (int)get32(m + 1);
        st.player = n >= 11 ? m[5] : 1;
        st.players = n >= 11 ? m[6] : 2;
        for (int k = 0; k < MP_MAX_PLAYERS; k++) start_chars[k] = n >= 11 ? m[7 + k] : COOP_CHAR_AUTO;
        if (st.player < 1 || st.player >= st.players || st.players > MP_MAX_PLAYERS) {
            set_state(MS_FAILED);
            st_msg("the host sent a bad start message");
            mp_net_close("bad start");
            return;
        }
        started = 1;
        break;
    case M_HASH: {
        if (n < 1 + 4 + 32 + 8 * MP_HASH_BLOCKS || (is_host() && !lk[from].used)) return;
        uint32_t t = get32(m + 1);
        int r = t / hash_every % HASH_RING;
        rhash[from][r].tick = t;
        memcpy(rhash[from][r].meta, m + 5, 32);
        memcpy(rhash[from][r].b, m + 37, 8 * MP_HASH_BLOCKS);
        if (!is_host()) write_hash_rec(rhash_f, t, rhash[from][r].meta, rhash[from][r].b);
        else if (lk[from].slot == 1) write_hash_rec(rhash_f, t, rhash[from][r].meta, rhash[from][r].b);
        compare_locked(t);
        break;
    }
    case M_DESYNC:
        if (n < 5) return;
        if (is_host()) send_all(m, 5, from);
        desync(get32(m + 1), "another player saw different RAM");
        break;
    }
}

static void relay(void);

// Host: the delay covers the two slowest links, as a client's record goes through the host to the other clients.
static int start_delay(void)
{
    int r1 = 0, r2 = 0;
    for (int i = 0; i < MP_NET_PEERS; i++) {
        if (!lk[i].used) continue;
        int r = mp_net_rtt_min_ms(i);
        r = r < 0 ? 0 : r;
        if (r > r1) r2 = r1, r1 = r;
        else if (r > r2) r2 = r;
    }
    int d = ((r1 + r2) / 2 + 20 + 32) / 33 + 1;
    const char *e = getenv("GBWII_NET_DELAY");
    if (e && *e) d = atoi(e);
    return d < 2 ? 2 : d > 6 ? 6 : d;
}

static void host_start(void)
{
    int order[MP_NET_PEERS], no = 0;
    for (int i = 0; i < MP_NET_PEERS; i++) if (lk[i].used) order[no++] = i;
    for (int a = 1; a < no; a++)
        for (int b = a; b > 0 && lk[order[b]].seq < lk[order[b - 1]].seq; b--) { int t = order[b]; order[b] = order[b - 1]; order[b - 1] = t; }
    st.players = no + 1;
    st.delay = start_delay();
    for (int k = 0; k < MP_MAX_PLAYERS; k++) link_of[k] = -1;
    // each player's own pick wins; auto takes the host's pN_character
    start_chars[0] = settings.net_character ? settings.net_character : settings.coop_char[0];
    for (int k = 1; k < MP_MAX_PLAYERS; k++) start_chars[k] = settings.coop_char[k];
    for (int k = 0; k < no; k++) {
        link_t *l = &lk[order[k]];
        l->slot = k + 1;
        link_of[k + 1] = order[k];
        if (l->character) start_chars[k + 1] = l->character;
    }
    for (int k = 0; k < no; k++) {
        uint8_t m[11] = { M_START };
        put32(m + 1, (uint32_t)st.delay);
        m[5] = (uint8_t)(k + 1);
        m[6] = (uint8_t)st.players;
        for (int c = 0; c < MP_MAX_PLAYERS; c++) m[7 + c] = (uint8_t)start_chars[c];
        mp_net_send(order[k], m, sizeof m);
    }
    mp_net_accept(0);
    started = 1;
}

static void host_links(void)
{
    uint64_t now = rt_host_ns();
    for (int i = 0; i < MP_NET_PEERS; i++) {
        int ps = mp_net_peer_state(i);
        if (lk[i].refused_at && (now - lk[i].refused_at > 3000000000ull || ps == NET_CLOSED)) {
            mp_net_close_peer(i, "refused");
            drop_link(i);
            continue;
        }
        if (ps == NET_CLOSED && !lk[i].used) { drop_link(i); continue; }
        if (ps != NET_CLOSED || !lk[i].used) continue;
        const char *why = mp_net_peer_reason(i);
        if (st.state == MS_RUNNING && lk[i].slot) {
            // lockstep needs every player: one that leaves ends the session for all
            set_state(MS_ENDED);
            st_msg("%s left (%s). You play on; the other players stand still.", lk[i].name, why[0] ? why : "the connection closed");
            mp_net_close("a player left the game");
        } else if (st.state < MS_RUNNING) {
            st_msg("%s left (%s)", lk[i].name, why[0] ? why : "the connection closed");
            drop_link(i);
            roster();
        }
    }
    if (st.state >= MS_HOSTING && st.state <= MS_LOBBY && !started) {
        int any = 0, syncing = 0;
        for (int i = 0; i < MP_NET_PEERS; i++) if (lk[i].used) { any = 1; syncing |= !lk[i].sent_done; }
        set_state(!any ? MS_HOSTING : syncing ? MS_SYNC : MS_LOBBY);
    }
}

static void *thread_main(void *arg)
{
    (void)arg;
    uint8_t m[MP_NET_MSG_MAX + 8];
    for (;;) {
        mp_net_service(4);
        pthread_mutex_lock(&smx);
        int n, from;
        while ((n = mp_net_recv(&from, m, sizeof m)) > 0) on_msg(from, m, n);
        if (is_host()) {
            for (int i = 0; i < MP_NET_PEERS; i++) pump_host(i);
            int r = -1;
            for (int i = 0; i < MP_NET_PEERS; i++) if (lk[i].used && mp_net_rtt_ms(i) > r) r = mp_net_rtt_ms(i);
            st.rtt_ms = r;
            if (st.state != MS_OFF && st.state != MS_FAILED) host_links();
        } else {
            st.rtt_ms = mp_net_rtt_ms(0);
            int ns = mp_net_state();
            if (ns == NET_CLOSED && st.state >= MS_HOSTING && st.state <= MS_LOBBY) {
                set_state(MS_FAILED);
                st_msg("%s", mp_net_close_reason()[0] ? mp_net_close_reason() : "the connection closed");
            } else if (ns == NET_CLOSED && st.state == MS_RUNNING) {
                set_state(MS_ENDED);
                st_msg("%s. You play on; the other players stand still.", mp_net_close_reason()[0] ? mp_net_close_reason() : "the connection closed");
            }
        }
        if (is_host() && st.state == MS_LOBBY && !started && st.ready_local && st.ready_peer &&
            (start_req || (auto_start && st.players >= max_players())))
            host_start();
        pthread_mutex_unlock(&smx);
        if (is_host() && st.state == MS_RUNNING) relay();
    }
    return 0;
}

static void ensure_thread(void)
{
    if (thread_up) return;
    thread_up = 1;
    pthread_t t;
    pthread_create(&t, 0, thread_main, 0);
}

// ---- lockstep hooks (guest thread) ----

static void stop_game(void) __attribute__((noreturn));

// Host: client c gets one record per tick with the channels of all other players, as soon as they are in.
static void relay(void)
{
    uint8_t b[MP_NET_REC_BYTES];
    pthread_mutex_lock(&rmx);
    for (int s = 1; s < st.players; s++) {
        int c = link_of[s];
        for (;;) {
            uint32_t t = relay_next[c];
            mp_input_rec r = own[t % RELAY_RING], x;
            if (r.tick != t) break;
            int ok = 1;
            for (int o = 1; o < st.players && ok; o++) {
                if (o == s) continue;
                ok = mp_net_take_input(link_of[o], t, b) && !mp_input_unpack(&x, b);
                if (ok) r.ch[o] = x.ch[o];
            }
            if (!ok) break;
            mp_input_pack(&r, b);
            mp_net_send_input(c, t, b);
            relay_next[c] = t + 1;
        }
    }
    pthread_mutex_unlock(&rmx);
}

static void on_local(const mp_input_rec *r, uint32_t mask)
{
    (void)mask;
    if (is_host()) {
        pthread_mutex_lock(&rmx);
        own[r->tick % RELAY_RING] = *r;
        pthread_mutex_unlock(&rmx);
        relay();
        return;
    }
    uint8_t b[MP_INPUT_WORDS * 4];
    mp_input_pack(r, b);
    mp_net_send_input(0, r->tick, b);
}

static int wait_input(uint32_t tick)
{
    static uint32_t wtick, have;
    uint8_t b[MP_INPUT_WORDS * 4];
    mp_input_rec r;
    uint32_t local = 1u << st.player, all = (1u << st.players) - 1;
    if (wtick != tick) wtick = tick, have = local;
    if (is_host()) {
        for (int s = 1; s < st.players; s++)
            if (!(have & 1u << s) && mp_net_take_input(link_of[s], tick, b) && !mp_input_unpack(&r, b)) {
                mp_input_put(&r, 1u << s);
                have |= 1u << s;
            }
        relay();
    } else if (mp_net_take_input(0, tick, b) && !mp_input_unpack(&r, b)) {
        mp_input_put(&r, all & ~local);
        have = all;
    }
    if (have == all) {
        stall_since = 0;
        stall_logged = -1;
        st.stall_ms = 0;
        return 0;
    }
    if (st.state == MS_DESYNC) stop_game();
    if (st.state != MS_RUNNING) {
        mp_input_set_need(local);
        return -1;
    }
    uint64_t now = rt_host_ns();
    if (!stall_since) stall_since = now;
    st.stall_ms = (int)((now - stall_since) / 1000000);
    if (st.stall_ms > 500 && present && now - last_present > 100000000ull) { present(); last_present = now; }
    if (st.stall_ms > 2000 && st.stall_ms / 5000 != stall_logged) {
        stall_logged = st.stall_ms / 5000;
        fprintf(stderr, "netplay: tick %u: waiting %d ms for players %x (last packet %llu ms ago)\n", tick, st.stall_ms,
                all & ~have, (unsigned long long)mp_net_rx_age_ms(is_host() ? link_of[__builtin_ctz(all & ~have)] : 0));
    }
    // the guest thread services the socket too, so a record that comes in is not left for the session thread's next turn
    mp_net_service(1);
    return 0;
}

static void stop_game(void)
{
    fflush(stdout);
    if (lhash_f) fflush(lhash_f);
    for (int i = 0; i < 80 && present; i++) { present(); host_sleep_ms(100); }
    mp_net_close("desync");
    fprintf(stderr, "netplay: stopped: %s\n", st.msg);
    exit(5);
}

static void on_tick(uint32_t tick)
{
    st.tick = tick;
    if (st.state == MS_DESYNC) stop_game();
    if (corrupt_at && tick == corrupt_at) {
        wr8(CORRUPT_ADDR, rd8(CORRUPT_ADDR) ^ 0x5A);
        printf("netplay: test: flipped the byte at %08x at tick %u\n", CORRUPT_ADDR, tick);
    }
    if (st.state != MS_RUNNING) return;
    // One full 88 MB hash was a frame hitch: each tick of the window hashes its own slice of blocks.
    static uint64_t blocks[MP_HASH_BLOCKS];
    uint32_t sl = tick % hash_every;
    int b0 = (int)(sl * MP_HASH_BLOCKS / hash_every), b1 = (int)((sl + 1) * MP_HASH_BLOCKS / hash_every);
    mp_hash_blocks(blocks, b0, b1 - b0);
    if (sl) return;
    uint8_t m[1 + 4 + 32 + 8 * MP_HASH_BLOCKS];
    int l = tick / hash_every % HASH_RING;
    uint64_t meta[4] = { vi_retrace_count, tick, rt_ticks(), rt_calls };
    pthread_mutex_lock(&smx);
    lhash[l].tick = tick;
    memcpy(lhash[l].meta, meta, sizeof meta);
    memcpy(lhash[l].b, blocks, sizeof blocks);
    write_hash_rec(lhash_f, tick, meta, blocks);
    m[0] = M_HASH;
    put32(m + 1, tick);
    memcpy(m + 5, meta, 32);
    memcpy(m + 37, blocks, sizeof blocks);
    if (is_host()) send_all(m, sizeof m, -1);
    else mp_net_send(0, m, sizeof m);
    compare_locked(tick);
    pthread_mutex_unlock(&smx);
}

static void apply_host_settings(void)
{
    for (int i = 0; i < n_in_set; i++) {
        char *s = in_set[i], *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        if (!strncmp(s, "env:", 4)) set_env(s + 4, eq + 1);
        else if (!strncmp(s, "set:", 4)) {
            for (unsigned k = 0; k < sizeof sim_set / sizeof *sim_set; k++)
                if (!strcmp(sim_set[k].key, s + 4)) *sim_set[k].v = atoi(eq + 1);
        } else if (!strncmp(s, "tweak:", 6)) {
            char *tab = strchr(s + 6, '\t');
            if (tab) { *tab = 0; tweaks_force(s + 6, tab + 1, 1, (float)atof(eq + 1)); }
        }
        printf("netplay: host setting %s = %s\n", s, eq + 1);
        *eq = '=';
    }
}

// All peers, before the guest starts: deterministic mode, the players, the lockstep hooks.
static void begin_game(void)
{
    char p[1400];
    make_sess_dir();
    if (!is_host()) {
        apply_host_settings();
        snprintf(p, sizeof p, "%s/saves", sess_dir);
        mkdirs(p);
        set_env("GBWII_NAND_ROOT", p);
    }
    // the same values on every peer: the host sent them in the start message
    for (int k = 0; k < st.players; k++) {
        settings.coop_char[k] = start_chars[k];
        printf("netplay: P%d rookie %d%s\n", k + 1, start_chars[k], k == st.player ? " (you)" : "");
    }
    // one hero per player: more would spawn heroes that no peer drives
    settings.coop_players = st.players >= 2 ? st.players : settings.coop_players < 2 ? settings.coop_players : 2;
    const char *e;
    if ((e = getenv("GBWII_NET_HASH_EVERY")) && atoi(e) > 0) hash_every = (uint32_t)atoi(e);
    if ((e = getenv("GBWII_NET_CORRUPT_AT"))) corrupt_at = (uint32_t)atoi(e);
    mp_det = 1;
    mp_det_init();
    settings.local_coop = 0;
    mp_two_players = 1;
    uint32_t all = (1u << st.players) - 1;
    mp_input_set_need(all);
    mp_input_set_present(all);
    mp_input_set_local(1u << st.player);
    mp_input_set_delay((uint32_t)st.delay);
    mp_net_input_base((uint32_t)st.delay);
    for (int i = 0; i < MP_NET_PEERS; i++) relay_next[i] = (uint32_t)st.delay + 1;
    mp_input_wait = wait_input;
    mp_input_on_local = on_local;
    mp_input_on_tick = on_tick;
    snprintf(p, sizeof p, "%s/inputs.bin", sess_dir);
    mp_input_log_to(p);
    lhash_f = open_hash_file("local.hash");
    rhash_f = open_hash_file("remote.hash");
    set_state(MS_RUNNING);
    st_msg("game starts: you are P%d of %d, input delay %d ticks, ping %d ms", st.player + 1, st.players, st.delay, st.rtt_ms);
}

// ---- public ----

int mp_session_arg(int argc, char **argv, int *i)
{
    const char *a = argv[*i];
    if (!strcmp(a, "--host")) {
        cli_port = MP_DEFAULT_PORT;
        if (*i + 1 < argc && argv[*i + 1][0] >= '0' && argv[*i + 1][0] <= '9') cli_port = atoi(argv[++*i]);
        return 1;
    }
    if (!strcmp(a, "--lobby")) { cli_lobby = 1; return 1; }
    if (*i + 1 >= argc) return 0;
    if (!strcmp(a, "--join")) { snprintf(cli_join, sizeof cli_join, "%s", argv[++*i]); return 1; }
    if (!strcmp(a, "--name")) { snprintf(st.name, sizeof st.name, "%s", argv[++*i]); return 1; }
    if (!strcmp(a, "--players")) { cli_players = atoi(argv[++*i]); return 1; }
    return 0;
}

int mp_local_player(void) { return st.state >= MS_RUNNING && st.state <= MS_DESYNC ? st.player : -1; }
int mp_session_lobby_open(void) { return lobby_open; }

void mp_session_get(mp_session_status *s)
{
    pthread_mutex_lock(&smx);
    st.max_players = max_players();
    *s = st;
    pthread_mutex_unlock(&smx);
}

static void reset_lobby(void)
{
    for (int i = 0; i < MP_NET_PEERS; i++) {
        if (lk[i].src) fclose(lk[i].src);
        memset(&lk[i], 0, sizeof lk[i]);
    }
    st.ready_peer = st.files_done = st.files_total = 0;
    st.players = 1;
    memset(st.names, 0, sizeof st.names);
    st.peer_name[0] = st.peer_addr[0] = 0;
    n_in_set = 0;
}

void mp_session_host(int port)
{
    char err[160];
    pthread_mutex_lock(&smx);
    reset_lobby();
    st.player = 0;
    if (!n_files) { char root[1100]; walk(nand_root(root, sizeof root), ""); }
    if (!n_out_set) collect_settings();
    if (mp_net_host((uint16_t)port, MP_NET_PEERS, err, sizeof err)) { set_state(MS_FAILED); st_msg("%s", err); }
    else {
        set_state(MS_HOSTING);
        st_msg("hosting on UDP port %d, waiting for players (up to %d in all)", port, max_players());
        roster();
    }
    pthread_mutex_unlock(&smx);
    ensure_thread();
}

void mp_session_join(const char *addr)
{
    char host[96], err[160];
    int port = MP_DEFAULT_PORT;
    snprintf(host, sizeof host, "%s", addr);
    char *c = strrchr(host, ':');
    if (c) { *c = 0; port = atoi(c + 1); }
    pthread_mutex_lock(&smx);
    reset_lobby();
    snprintf(cli_join, sizeof cli_join, "%s", addr);
    st.player = 1;
    if (mp_net_join(host, (uint16_t)port, err, sizeof err)) { set_state(MS_FAILED); st_msg("%s", err); }
    else { set_state(MS_JOINING); st_msg("joining %s:%d", host, port); send_hello(); }
    pthread_mutex_unlock(&smx);
    ensure_thread();
}

void mp_session_set_ready(int on)
{
    pthread_mutex_lock(&smx);
    st.ready_local = on != 0;
    if (st.state == MS_LOBBY && !is_host()) send_u32(0, M_READY, (uint32_t)st.ready_local);
    if (is_host() && st.state >= MS_HOSTING && st.state <= MS_LOBBY) roster();
    pthread_mutex_unlock(&smx);
}

void mp_session_set_character(int c)
{
    if (c < COOP_CHAR_AUTO || c > COOP_CHAR_FEMALE) return;
    pthread_mutex_lock(&smx);
    settings.net_character = c;
    if (!started && st.state >= MS_SYNC && st.state <= MS_LOBBY) {
        if (is_host()) roster();
        else mp_net_send(0, (uint8_t[2]){ M_CHAR, (uint8_t)c }, 2);
    }
    pthread_mutex_unlock(&smx);
}

void mp_session_start(void) { start_req = 1; }
void mp_session_solo(void) { want_solo = 1; }
void mp_session_set_name(const char *name) { snprintf(st.name, sizeof st.name, "%s", name); }

void mp_session_leave(void)
{
    mp_net_close("left the session");
    pthread_mutex_lock(&smx);
    if (st.state == MS_RUNNING) { set_state(MS_ENDED); st_msg("you left the session; the other players stand still"); }
    else if (st.state != MS_OFF) { set_state(MS_OFF); st_msg("left the session"); }
    pthread_mutex_unlock(&smx);
}

int mp_session_recent(char (*addrs)[64], int max)
{
    char p[1100], line[128];
    int n = 0;
    snprintf(p, sizeof p, "%s/netplay_hosts.txt", exe_dir);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    while (n < max && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0]) snprintf(addrs[n++], 64, "%.63s", line);
    }
    fclose(f);
    return n;
}

void mp_session_quit(void)
{
    if (st.state == MS_RUNNING || (st.state >= MS_HOSTING && st.state <= MS_LOBBY)) mp_net_bye("quit");
}

static void at_exit(void) { mp_session_quit(); }

int mp_session_lobby(void (*frame)(void))
{
    if (cli_port < 0 && !cli_join[0] && !cli_lobby) return 1;
    if (rt_exe_dir(exe_dir, sizeof exe_dir)) snprintf(exe_dir, sizeof exe_dir, ".");
    // Not the OS user name: the other players see this.
    if (!st.name[0]) snprintf(st.name, sizeof st.name, "Player");
    present = frame;
    ids();
    atexit(at_exit);
    int cli = cli_port >= 0 || cli_join[0];
    auto_ready = auto_start = cli && !cli_lobby;
    st.ready_local = auto_ready;
    lobby_open = 1;
    if (cli_port >= 0) mp_session_host(cli_port);
    else if (cli_join[0]) mp_session_join(cli_join);
    for (;;) {
        if (started) break;
        if (want_solo) { mp_session_leave(); lobby_open = 0; return 1; }
        if (st.state == MS_FAILED && auto_ready) { lobby_open = 0; fprintf(stderr, "netplay: %s\n", st.msg); return -1; }
        if (frame) frame();
        host_sleep_ms(16);
    }
    pthread_mutex_lock(&smx);
    begin_game();
    pthread_mutex_unlock(&smx);
    lobby_open = 0;
    return 0;
}
