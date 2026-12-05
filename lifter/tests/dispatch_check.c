// dispatch_check.c: checks that the dispatch table resolves every inventory entry and switch target
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ppc_ctx.h"

extern const unsigned ppc_dispatch_count;

static int bad;

static void need(uint32_t a, const char *what, int *ok, int *n)
{
    (*n)++;
    if (ppc_lookup(a)) (*ok)++;
    else if (bad++ < 10) printf("  unresolved %s %08x\n", what, a);
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s functions.tsv jumptables.tsv\n", argv[0]); return 2; }
    char line[65536];
    int fok = 0, fn = 0, dropped = 0, sok = 0, sn = 0, tables = 0;
    FILE *fp = fopen(argv[1], "r");
    if (!fp) { perror(argv[1]); return 2; }
    while (fgets(line, sizeof line, fp)) {
        uint32_t a;
        if (sscanf(line, "%8x\t", &a) != 1 || !strncmp(line, "start", 5)) continue;
        if (strstr(line, "data_in_text")) { dropped++; if (ppc_lookup(a)) { printf("  data row resolves %08x\n", a); bad++; } continue; }
        need(a, "function", &fok, &fn);
    }
    fclose(fp);
    fp = fopen(argv[2], "r");
    if (!fp) { perror(argv[2]); return 2; }
    while (fgets(line, sizeof line, fp)) {
        char *f[8]; int k = 0;
        for (char *t = strtok(line, "\t\n"); t && k < 8; t = strtok(NULL, "\t\n")) f[k++] = t;
        if (k < 6 || strcmp(f[2], "switch")) continue;
        tables++;
        for (char *t = strtok(f[5], ","); t; t = strtok(NULL, ",")) need((uint32_t)strtoul(t, NULL, 16), "switch target", &sok, &sn);
    }
    fclose(fp);
    int pok = 0, pn = 0;
    fp = argc > 3 ? fopen(argv[3], "r") : NULL;
    while (fp && fgets(line, sizeof line, fp)) {
        uint32_t d, v;
        char sec[16];
        if (sscanf(line, "%8x\t%15s\t%8x\t", &d, sec, &v) == 3) need(v, "data pointer", &pok, &pn);
    }
    if (fp) fclose(fp);
    // Negative cases: misaligned, data section, below text, the data string in T0.
    uint32_t no[] = { 0x80004002u, 0x80500000u, 0x80003ff0u, 0x80004380u, 0x8043e960u };
    int nok = 0;
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) nok += ppc_lookup(no[i]) == 0;
    printf("dispatch entries %u\n", ppc_dispatch_count);
    printf("functions.tsv: %d of %d resolve (%d data rows dropped, none resolve)\n", fok, fn, dropped);
    printf("switch targets: %d of %d resolve in %d tables\n", sok, sn, tables);
    if (pn) printf("pointers_to_code.tsv: %d of %d resolve\n", pok, pn);
    printf("non-code addresses: %d of %d return no function\n", nok, (int)(sizeof no / sizeof no[0]));
    int fail = bad || fok != fn || sok != sn || pok != pn || nok != (int)(sizeof no / sizeof no[0]);
    printf("%s\n", fail ? "FAIL" : "PASS");
    return fail;
}
