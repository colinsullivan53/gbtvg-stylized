// game_tweaks.c: mirror of the game's tweak registry (vartable.cpp) and the user's overrides of it
// SPDX-License-Identifier: GPL-3.0-or-later
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "rt.h"
#include "settings.h"
#include "game_tweaks.h"

// Entry layout from the add function 0x8011EFD8: +0 category char*, +4 name (String = char*), +8 type,
// +0xC variable (0 = free slot), +0x10 min, +0x14 max, +0x18 last value set with "remember", +0x1C step, +0x21 file flag.
#define TABLE 0x805F4B80u
#define NSLOT 0x400
#define ESIZE 0x24

typedef struct { char cat[48], name[64]; float v; int user, forced; float fv; int slot; uint32_t applied; } ovr_t;

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static tweak_info mir[NSLOT];
static uint8_t live[NSLOT];
static int nlive, booted;
static ovr_t *ovr;
static int novr, capovr;
static volatile uint32_t gen;
static uint8_t restore[NSLOT];     // write the default back at the next frame
static char sim_names[NSLOT][112];

static int gp(uint32_t a) { return (a >= 0x80000000u && a < 0x81800000u) || (a >= 0x90000000u && a < 0x94000000u); }

static void gstr(uint32_t a, char *out, int n)
{
    int i = 0;
    if (gp(a))
        for (; i < n - 1; i++) {
            char c = (char)rd8(a + (uint32_t)i);
            if (!c) break;
            out[i] = c >= 32 && c < 127 ? c : '?';
        }
    out[i] = 0;
}

// Presentation only: they change what one peer sees, never what the game decides.
static const char *const view_only[][2] = {
    {"Rendering", 0}, {"PostProcessFx", 0}, {"Force Feedback", 0}, {"AI Debug", 0},
    {"__Debug", "FX Bounds"}, {"__Debug", "Render Debug Output"}, {"Profile", "Render performance meters"},
    {"Profile", "Frame rate spike mode"}, {"Debug", "Cam Man Debug"}, {"GB Controls", "SF Dead Zone Draw"},
    {"Ghost Movement", "SF Dead Zone Draw"}, {"Gestures", "Draw X Accel"}, {"Gestures", "Draw Y Accel"},
    {"Gestures", "Draw X + Y Accel"}, {"Gestures", "Draw controller"},
};
// Variables that a runtime setting writes: Frame rate cap and Aim assist.
static const char *const locked[][2] = {
    {"Profile", "Render with 30Hz lock"}, {"GB Controls", "Snap Beam Enabled"},
};

int tweaks_is_sim(const char *cat, const char *name)
{
    for (unsigned i = 0; i < sizeof view_only / sizeof view_only[0]; i++)
        if (!strcmp(cat, view_only[i][0]) && (!view_only[i][1] || !strcmp(name, view_only[i][1]))) return 0;
    return 1;
}

static int is_locked(const char *cat, const char *name)
{
    for (unsigned i = 0; i < sizeof locked / sizeof locked[0]; i++)
        if (!strcmp(cat, locked[i][0]) && !strcmp(name, locked[i][1])) return 1;
    return 0;
}

// ---- guest values, in the game's own conversions (set 0x8011F438) ----

static float read_var(int type, uint32_t var)
{
    if (type == TWK_INT) return (float)(int32_t)rd32(var);
    if (type == TWK_FLOAT) return ppc_u2f(rd32(var));
    return (float)rd8(var);
}

static void write_var(int type, uint32_t var, float v)
{
    if (type == TWK_FLOAT) wr32(var, ppc_f2u(v));
    else if (type == TWK_INT) wr32(var, (uint32_t)(int32_t)v);   // fctiwz: toward zero
    else wr8(var, v != 0.0f);
}

static int same(int type, float a, float b)
{
    if (type == TWK_FLOAT) return ppc_f2u(a) == ppc_f2u(b);
    if (type == TWK_INT) return (int32_t)a == (int32_t)b;
    return (a != 0) == (b != 0);
}

// ---- overrides ----

static ovr_t *find_ovr(const char *cat, const char *name)
{
    for (int i = 0; i < novr; i++)
        if (!strcmp(ovr[i].cat, cat) && !strcmp(ovr[i].name, name)) return &ovr[i];
    return 0;
}

static ovr_t *add_ovr(const char *cat, const char *name)
{
    ovr_t *o = find_ovr(cat, name);
    if (o) return o;
    if (novr == capovr) ovr = realloc(ovr, (capovr = capovr ? capovr * 2 : 64) * sizeof *ovr);
    o = &ovr[novr++];
    memset(o, 0, sizeof *o);
    snprintf(o->cat, sizeof o->cat, "%s", cat);
    snprintf(o->name, sizeof o->name, "%s", name);
    o->slot = -1;
    return o;
}

static void drop_unused(void)
{
    int j = 0;
    for (int i = 0; i < novr; i++)
        if (ovr[i].user || ovr[i].forced) ovr[j++] = ovr[i];
    novr = j;
}

static const char *ini_path(void)
{
    static char p[1100];
    if (p[0]) return p;
    if (settings_path) {
        const char *s = strrchr(settings_path, '/'), *b = strrchr(settings_path, '\\');
        if (b > s) s = b;
        if (s) snprintf(p, sizeof p, "%.*s/gbwii_tweaks.ini", (int)(s - settings_path), settings_path);
        else snprintf(p, sizeof p, "gbwii_tweaks.ini");
    } else {
        char d[1024];
        if (rt_exe_dir(d, sizeof d)) snprintf(p, sizeof p, "gbwii_tweaks.ini");
        else snprintf(p, sizeof p, "%s/gbwii_tweaks.ini", d);
    }
    return p;
}

static void trim(char *s)
{
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    char *b = s;
    while (*b == ' ' || *b == '\t') b++;
    if (b != s) memmove(s, b, strlen(b) + 1);
}

// Caller holds mx. Same shape as tweak.txt: [Category], then "Name = value". Names may hold '#' and '?'.
static void load_ini(void)
{
    FILE *f = fopen(ini_path(), "r");
    if (!f) return;
    char line[256], cat[48] = "";
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        trim(line);
        if (!line[0] || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            char *e = strrchr(line, ']');
            if (e) *e = 0;
            snprintf(cat, sizeof cat, "%.47s", line + 1);
            continue;
        }
        char *eq = strrchr(line, '=');
        if (!eq || !cat[0]) continue;
        *eq = 0;
        trim(line);
        ovr_t *o = add_ovr(cat, line);
        o->v = (float)atof(eq + 1);
        o->user = 1;
        n++;
    }
    fclose(f);
    printf("tweaks: %d overrides from %s\n", n, ini_path());
}

void tweaks_save(void)
{
    pthread_mutex_lock(&mx);
    FILE *f = fopen(ini_path(), "w");
    if (!f) { pthread_mutex_unlock(&mx); fprintf(stderr, "tweaks: cannot write %s\n", ini_path()); return; }
    fprintf(f, "# gbwii_tweaks.ini: overrides of the game's tweak variables, written by the PC Settings screen\n");
    for (int i = 0; i < novr; i++) {
        if (!ovr[i].user) continue;
        int first = 1;
        for (int k = 0; k < i; k++) first &= !(ovr[k].user && !strcmp(ovr[k].cat, ovr[i].cat));
        if (!first) continue;
        fprintf(f, "\n[%s]\n", ovr[i].cat);
        for (int k = i; k < novr; k++)
            if (ovr[k].user && !strcmp(ovr[k].cat, ovr[i].cat)) fprintf(f, "%s = %.9g\n", ovr[k].name, (double)ovr[k].v);
    }
    fclose(f);
    pthread_mutex_unlock(&mx);
}

// ---- guest side ----

// Caller holds mx. Reads the table, keeps the defaults of known entries, writes due overrides.
static void scan(void)
{
    int n = 0;
    for (int s = 0; s < NSLOT; s++) {
        uint32_t e = TABLE + ESIZE * (uint32_t)s, var = rd32(e + 0xC);
        int type = (int)rd32(e + 8);
        if (!var || !gp(var) || type < TWK_INT || type > TWK_BOOL) {
            if (live[s]) gen++;
            live[s] = 0;
            continue;
        }
        tweak_info *t = &mir[s];
        if (!live[s] || t->var != var || t->type != type) {
            char cat[48], name[64];
            gstr(rd32(e), cat, sizeof cat);
            gstr(rd32(e + 4), name, sizeof name);
            // a re-registered object member keeps its default unless the slot changed owner
            int same_owner = live[s] && !strcmp(cat, t->cat) && !strcmp(name, t->name);
            float keep = t->def;
            memset(t, 0, sizeof *t);
            snprintf(t->cat, sizeof t->cat, "%s", cat);
            snprintf(t->name, sizeof t->name, "%s", name);
            t->type = type;
            t->var = var;
            t->min = ppc_u2f(rd32(e + 0x10));
            t->max = ppc_u2f(rd32(e + 0x14));
            t->step = ppc_u2f(rd32(e + 0x1C));
            t->flags = (rd8(e + 0x21) ? TWK_F_FILE : 0) | (tweaks_is_sim(cat, name) ? TWK_F_SIM : 0) | (is_locked(cat, name) ? TWK_F_LOCKED : 0);
            t->def = same_owner ? keep : read_var(type, var);
            live[s] = 1;
            gen++;
        }
        float c = read_var(type, var);
        if (!same(type, c, t->cur)) gen++;
        t->cur = c;
        n++;
    }
    nlive = n;
    for (int i = 0; i < novr; i++) {
        ovr_t *o = &ovr[i];
        int s = o->slot;
        if (s < 0 || !live[s] || strcmp(mir[s].cat, o->cat) || strcmp(mir[s].name, o->name)) {
            for (s = 0; s < NSLOT; s++)
                if (live[s] && !strcmp(mir[s].cat, o->cat) && !strcmp(mir[s].name, o->name)) break;
            if (s == NSLOT) { o->slot = -1; continue; }
            o->slot = s;
            o->applied = 0;
        }
        tweak_info *t = &mir[s];
        if (t->flags & TWK_F_LOCKED) continue;
        float v = o->forced ? o->fv : o->v;
        // once per change or per new variable: the game may write the variable itself later
        if (o->applied == t->var && same(t->type, t->want, v)) continue;
        t->want = v;
        write_var(t->type, t->var, v);
        t->cur = read_var(t->type, t->var);
        o->applied = t->var;
        gen++;
        printf("tweaks: [%s] %s = %g (var %08x, retrace %u)\n", o->cat, o->name, (double)t->cur, t->var, vi_retrace_count);
    }
    for (int s = 0; s < NSLOT; s++) {
        if (!live[s]) { restore[s] = 0; continue; }
        mir[s].flags &= ~(TWK_F_USER | TWK_F_FORCED);
        if (!restore[s]) continue;
        restore[s] = 0;
        write_var(mir[s].type, mir[s].var, mir[s].def);
        mir[s].cur = read_var(mir[s].type, mir[s].var);
        gen++;
        printf("tweaks: [%s] %s back to %g (retrace %u)\n", mir[s].cat, mir[s].name, (double)mir[s].cur, vi_retrace_count);
    }
    for (int i = 0; i < novr; i++) {
        if (ovr[i].slot < 0) continue;
        tweak_info *t = &mir[ovr[i].slot];
        t->flags |= (ovr[i].user ? TWK_F_USER : 0) | (ovr[i].forced ? TWK_F_FORCED : 0);
        t->want = ovr[i].forced ? ovr[i].fv : ovr[i].v;
    }
}

static int dump_once(void)
{
    const char *e = getenv("GBWII_TWEAKS_DUMP");
    return e && *e && *e != '0';
}

void tweaks_boot(void)
{
    pthread_mutex_lock(&mx);
    if (!booted) load_ini();
    booted = 1;
    scan();
    printf("tweaks: %d registry entries after tweak.txt (retrace %u)\n", nlive, vi_retrace_count);
    if (dump_once())
        for (int s = 0; s < NSLOT; s++)
            if (live[s])
                printf("tweaks: slot %3d [%s] %s type %d var %08x min %g max %g step %g file %d value %g\n", s, mir[s].cat, mir[s].name,
                       mir[s].type, mir[s].var, (double)mir[s].min, (double)mir[s].max, (double)mir[s].step,
                       (mir[s].flags & TWK_F_FILE) != 0, (double)mir[s].cur);
    pthread_mutex_unlock(&mx);
}

// Test override: GBWII_TWEAKS_AT="RETRACE Category/Name=VALUE; ...", "=reset" gives the game value back. Not saved.
static void test_script(void)
{
    static const char *p;
    static int init;
    if (!init++) p = getenv("GBWII_TWEAKS_AT");
    while (p && *p) {
        unsigned at;
        char cn[128], val[32];
        int n = 0;
        if (sscanf(p, " %u %127[^=]=%31[^;]%n", &at, cn, val, &n) != 3 || !n) { p = 0; break; }
        if (vi_retrace_count < at) break;
        p += n;
        if (*p == ';') p++;
        char *sl = strchr(cn, '/');
        if (!sl) continue;
        *sl = 0;
        trim(val);
        printf("tweaks: test retrace %u: [%s] %s = %s\n", vi_retrace_count, cn, sl + 1, val);
        if (!strcmp(val, "reset")) tweaks_reset(cn, sl + 1);
        else tweaks_set(cn, sl + 1, (float)atof(val));
    }
}

void tweaks_tick(void)
{
    if (!booted) tweaks_boot();
    test_script();
    pthread_mutex_lock(&mx);
    scan();
    pthread_mutex_unlock(&mx);
}

// ---- any thread ----

int tweaks_snapshot(tweak_info *out, int max)
{
    int n = 0;
    pthread_mutex_lock(&mx);
    for (int s = 0; s < NSLOT && n < max; s++)
        if (live[s]) out[n++] = mir[s];
    pthread_mutex_unlock(&mx);
    return n;
}

uint32_t tweaks_generation(void) { return gen; }

void tweaks_set(const char *cat, const char *name, float v)
{
    pthread_mutex_lock(&mx);
    if (is_locked(cat, name)) { pthread_mutex_unlock(&mx); return; }
    ovr_t *o = add_ovr(cat, name);
    o->v = v;
    o->user = 1;
    o->applied = 0;
    // the screen shows the new value before the guest frame writes it
    for (int s = 0; s < NSLOT; s++)
        if (live[s] && !strcmp(mir[s].cat, cat) && !strcmp(mir[s].name, name)) {
            mir[s].flags |= TWK_F_USER;
            if (!(mir[s].flags & TWK_F_FORCED)) mir[s].want = v;
        }
    gen++;
    pthread_mutex_unlock(&mx);
}

// Caller holds mx. The guest thread writes the default at the next frame.
static void give_back(const char *cat, const char *name)
{
    for (int s = 0; s < NSLOT; s++)
        if (live[s] && !strcmp(mir[s].cat, cat) && !strcmp(mir[s].name, name)) restore[s] = 1;
}

// Caller holds mx. The flag goes at once, so the screen does not wait for a guest frame.
static void unmark(const char *cat, const char *name, int flag)
{
    for (int s = 0; s < NSLOT; s++)
        if (live[s] && !strcmp(mir[s].cat, cat) && !strcmp(mir[s].name, name)) mir[s].flags &= ~flag;
}

void tweaks_reset(const char *cat, const char *name)
{
    pthread_mutex_lock(&mx);
    ovr_t *o = find_ovr(cat, name);
    if (o) {
        o->user = 0;
        unmark(cat, name, TWK_F_USER);
        if (!o->forced) give_back(cat, name);
        else o->applied = 0;
        drop_unused();
    }
    gen++;
    pthread_mutex_unlock(&mx);
    tweaks_save();
}

void tweaks_reset_all(void)
{
    pthread_mutex_lock(&mx);
    for (int i = 0; i < novr; i++) {
        if (!ovr[i].user) continue;
        ovr[i].user = 0;
        unmark(ovr[i].cat, ovr[i].name, TWK_F_USER);
        if (!ovr[i].forced) give_back(ovr[i].cat, ovr[i].name);
        else ovr[i].applied = 0;
    }
    drop_unused();
    gen++;
    pthread_mutex_unlock(&mx);
    tweaks_save();
}

int tweaks_user_count(void)
{
    int n = 0;
    pthread_mutex_lock(&mx);
    for (int i = 0; i < novr; i++) n += ovr[i].user;
    pthread_mutex_unlock(&mx);
    return n;
}

void tweaks_force(const char *cat, const char *name, int on, float v)
{
    pthread_mutex_lock(&mx);
    ovr_t *o = on ? add_ovr(cat, name) : find_ovr(cat, name);
    if (o && on && (!o->forced || o->fv != v)) { o->forced = 1; o->fv = v; o->applied = 0; gen++; }
    else if (o && !on && o->forced) {
        o->forced = 0;
        unmark(cat, name, TWK_F_FORCED);
        if (o->user) o->applied = 0;
        else give_back(cat, name);
        drop_unused();
        gen++;
    }
    pthread_mutex_unlock(&mx);
}

int tweaks_get(const char *cat, const char *name, float *v)
{
    int r = 0;
    pthread_mutex_lock(&mx);
    for (int s = 0; s < NSLOT && !r; s++)
        if (live[s] && !strcmp(mir[s].cat, cat) && !strcmp(mir[s].name, name)) *v = mir[s].cur, r = 1;
    pthread_mutex_unlock(&mx);
    return r;
}

// Caller holds mx. Indexes of the sim overrides, in override order.
static int sim_list(int *idx, int max)
{
    int n = 0;
    for (int i = 0; i < novr && n < max; i++)
        if ((ovr[i].user || ovr[i].forced) && tweaks_is_sim(ovr[i].cat, ovr[i].name) && !is_locked(ovr[i].cat, ovr[i].name)) idx[n++] = i;
    return n;
}

int tweaks_count_sim_overrides(void)
{
    static int idx[NSLOT];
    pthread_mutex_lock(&mx);
    int n = sim_list(idx, NSLOT);
    pthread_mutex_unlock(&mx);
    return n;
}

int tweaks_sim_override(int i, tweak_override *out)
{
    static int idx[NSLOT];
    pthread_mutex_lock(&mx);
    int n = sim_list(idx, NSLOT), r = i >= 0 && i < n;
    if (r) {
        ovr_t *o = &ovr[idx[i]];
        // copies, so a later realloc of the list does not move them
        snprintf(sim_names[i], 48, "%s", o->cat);
        snprintf(sim_names[i] + 48, 64, "%s", o->name);
        out->cat = sim_names[i];
        out->name = sim_names[i] + 48;
        out->value = o->forced ? o->fv : o->v;
        out->forced = o->forced;
    }
    pthread_mutex_unlock(&mx);
    return r;
}
