// lcore.c: portable launcher logic (ini text edit, gbwii.exe argument builder, host list)
// SPDX-License-Identifier: GPL-3.0-or-later
#include "lcore.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

// One ini line: section name when it is a header, key and value when it is an entry.
static int parse_line(const char *s, size_t len, char *sec, char *key, char *val)
{
    char buf[256];
    if (len >= sizeof buf) len = sizeof buf - 1;
    memcpy(buf, s, len);
    buf[len] = 0;
    char *h = strpbrk(buf, "#;");
    if (h) *h = 0;
    char *p = buf;
    while (isspace((unsigned char)*p)) p++;
    if (*p == '[') {
        char *e = strchr(p, ']');
        if (!e) return 0;
        *e = 0;
        snprintf(sec, 64, "%.63s", p + 1);
        return 1;
    }
    char *eq = strchr(p, '=');
    if (!eq) return 0;
    *eq = 0;
    char *k = p + strlen(p);
    while (k > p && isspace((unsigned char)k[-1])) *--k = 0;
    char *v = eq + 1;
    while (isspace((unsigned char)*v)) v++;
    char *ve = v + strlen(v);
    while (ve > v && isspace((unsigned char)ve[-1])) *--ve = 0;
    snprintf(key, 64, "%.63s", p);
    snprintf(val, 64, "%.63s", v);
    return 2;
}

int lc_ini_get(const char *text, const char *sec, const char *key, char *out, size_t n)
{
    char cur[64] = "", k[64], v[64];
    int found = 0;
    for (const char *s = text; *s;) {
        size_t len = strcspn(s, "\n");
        int t = parse_line(s, len, cur, k, v);
        if (t == 2 && !strcasecmp(cur, sec) && !strcasecmp(k, key)) {
            snprintf(out, n, "%s", v);
            found = 1;   // the game keeps the last match
        }
        s += len + (s[len] ? 1 : 0);
    }
    return found;
}

int lc_ini_set(const char *text, const char *sec, const char *key, const char *val, char *out, size_t n)
{
    size_t o = 0;
    char cur[64] = "", k[64], v[64], line[160];
    int done = 0, in_sec = 0;
    size_t sec_end = 0;   // out offset just after the last line of the section
    int sec_seen = 0;
#define PUT(p, l) do { if (o + (l) + 1 >= n) return -1; memcpy(out + o, (p), (l)); o += (l); } while (0)
    for (const char *s = text; *s;) {
        size_t len = strcspn(s, "\n");
        size_t full = len + (s[len] ? 1 : 0);
        int t = parse_line(s, len, cur, k, v);
        if (t == 1) {
            in_sec = !strcasecmp(cur, sec);
            if (in_sec) sec_seen = 1;
        }
        if (t == 2 && in_sec && !strcasecmp(k, key)) {
            size_t l = (size_t)snprintf(line, sizeof line, "%s = %s\n", key, val);
            if (!done) PUT(line, l);   // a repeat of the key is dropped
            done = 1;
            sec_end = o;
        } else {
            PUT(s, len);
            if (s[len]) PUT("\n", 1);
            else if (len) PUT("\n", 1);
            if (in_sec && (t == 2 || (t == 0 && len > 0 && s[0] != '#' && s[0] != ';'))) sec_end = o;
            if (t == 1 && in_sec) sec_end = o;
        }
        s += full;
    }
    if (!done) {
        char ins[200];
        size_t l;
        if (sec_seen) {
            l = (size_t)snprintf(ins, sizeof ins, "%s = %s\n", key, val);
            if (o + l + 1 >= n) return -1;
            memmove(out + sec_end + l, out + sec_end, o - sec_end);
            memcpy(out + sec_end, ins, l);
            o += l;
        } else {
            l = (size_t)snprintf(ins, sizeof ins, "%s[%s]\n%s = %s\n", o ? "\n" : "", sec, key, val);
            PUT(ins, l);
        }
    }
    out[o] = 0;
    return (int)o;
#undef PUT
}

const char *lc_check_port(const char *s, int *port)
{
    if (!*s || strspn(s, "0123456789") != strlen(s) || strlen(s) > 5 || atoi(s) < 1 || atoi(s) > 65535)
        return "The port must be a number from 1 to 65535.";
    if (port) *port = atoi(s);
    return NULL;
}

const char *lc_check_addr(const char *s)
{
    if (!*s || strlen(s) > 90 ||
        strspn(s, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-:") != strlen(s))
        return "Type the address of the host, for example 203.0.113.5 or 203.0.113.5:27015.";
    return NULL;
}

const char *lc_check_name(const char *s)
{
    if (strlen(s) > 31 ||
        strspn(s, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ _.-") != strlen(s))
        return "The name can have letters, digits, space, dot, dash and underscore, up to 31 characters.";
    return NULL;
}

const char *lc_log_name(int mode)
{
    static const char *const names[] = { "gbwii.log", "gbwii_host.log", "gbwii_join.log", "gbwii_local.log" };
    return mode >= 0 && mode <= LC_LOCAL ? names[mode] : names[0];
}

const char *lc_args(const lc_run *r, char *out, size_t n)
{
    const char *e;
    char tmp[512], nm[96] = "";
    int len;
    if (strchr(r->root, '"')) return "The folder name has a quote character.";
    if ((e = lc_check_name(r->name))) return e;
    if (r->name[0]) snprintf(nm, sizeof nm, " --name \"%s\"", r->name);
    switch (r->mode) {
    case LC_HOST:
        if (r->port < 1 || r->port > 65535) return "The port must be a number from 1 to 65535.";
        snprintf(tmp, sizeof tmp, " --lobby --host %d%s", r->port, nm);
        break;
    case LC_JOIN:
        if ((e = lc_check_addr(r->addr))) return e;
        if (strchr(r->addr, ':')) snprintf(tmp, sizeof tmp, " --lobby --join %s%s", r->addr, nm);
        else snprintf(tmp, sizeof tmp, " --lobby --join %s:%d%s", r->addr, r->port, nm);
        break;
    case LC_LOCAL: snprintf(tmp, sizeof tmp, " --local-coop"); break;
    default: tmp[0] = 0; break;
    }
    len = snprintf(out, n, "--root \"%s\"%s", r->root, tmp);
    return len < 0 || (size_t)len >= n ? "The command line is too long." : NULL;
}

int lc_hosts_line(const char *text, int k, char *out, size_t n)
{
    for (const char *s = text; *s;) {
        size_t len = strcspn(s, "\r\n");
        if (len) {
            if (k-- == 0) {
                snprintf(out, n, "%.*s", (int)len, s);
                return 1;
            }
        }
        s += len;
        s += strspn(s, "\r\n");
    }
    return 0;
}
