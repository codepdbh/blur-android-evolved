/*
 * blur_profile.c - sampling profiler for the Windows host (opt-in).
 *
 *   BLUR_PROFILE=<absolute file>
 *
 * A thread samples, about once per millisecond, which lifted function owns
 * the machine (g_cur_func) or, when the newest native-call record is still
 * open, which import is running. Every 20 s the 60 hottest entries are
 * written to the file (rewritten each time, so a run killed by a timeout
 * still leaves a report). Racy reads; diagnostics only.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp_types.h"
#include "native32.h"

#define SLOTS 65536u
typedef struct { uint32_t key; uint32_t hits; } slot_t;
static slot_t g_func[SLOTS];      /* key: guest VA */
static slot_t g_nat[SLOTS];       /* key: native target VA */
static uint32_t g_total, g_in_native;
static char g_path[MAX_PATH];

static void bump(slot_t *t, uint32_t key) {
    uint32_t h = (key * 2654435761u) & (SLOTS - 1);
    for (uint32_t n = 0; n < SLOTS; n++, h = (h + 1) & (SLOTS - 1)) {
        if (t[h].key == key) { t[h].hits++; return; }
        if (t[h].key == 0) { t[h].key = key; t[h].hits = 1; return; }
    }
}

static int by_hits(const void *a, const void *b) {
    const slot_t *x = a, *y = b;
    return (y->hits > x->hits) - (y->hits < x->hits);
}

static void dump(void) {
    static slot_t tmp[SLOTS];
    FILE *f = fopen(g_path, "w");
    if (!f) return;
    fprintf(f, "samples %u, in native %u (%.1f%%)\n\n== lifted functions ==\n",
            g_total, g_in_native, g_total ? 100.0 * g_in_native / g_total : 0.0);
    memcpy(tmp, g_func, sizeof tmp);
    qsort(tmp, SLOTS, sizeof *tmp, by_hits);
    for (int i = 0; i < 60 && tmp[i].hits; i++)
        fprintf(f, "%6.2f%%  %7u  sub_%08X\n", 100.0 * tmp[i].hits / g_total, tmp[i].hits, tmp[i].key);
    fprintf(f, "\n== native calls ==\n");
    memcpy(tmp, g_nat, sizeof tmp);
    qsort(tmp, SLOTS, sizeof *tmp, by_hits);
    for (int i = 0; i < 40 && tmp[i].hits; i++) {
        const char *n = native32_name(tmp[i].key);
        fprintf(f, "%6.2f%%  %7u  %s @%08X\n", 100.0 * tmp[i].hits / g_total, tmp[i].hits, n ? n : "?", tmp[i].key);
    }
    fclose(f);
}

static DWORD WINAPI sampler(void *p) {
    (void)p;
    DWORD last = GetTickCount();
    for (;;) {
        Sleep(1);
        uint32_t idx = g_native_ring_idx;
        const native32_call_rec_t *r = &g_native_ring[(idx - 1) & (NATIVE32_RING - 1)];
        g_total++;
        if (idx && !r->done) { g_in_native++; bump(g_nat, r->target ? r->target : 1); }
        else bump(g_func, g_cur_func ? g_cur_func : 1);
        if (GetTickCount() - last >= 20000) { dump(); last = GetTickCount(); }
    }
}

void blur_profile_init(void) {
    const char *p = getenv("BLUR_PROFILE");
    if (!p || !*p) return;
    if (!(p[1] == ':' || (p[0] == '\\' && p[1] == '\\'))) {
        fprintf(stderr, "[profile] BLUR_PROFILE must be an absolute path\n");
        return;
    }
    snprintf(g_path, sizeof g_path, "%s", p);
    HANDLE h = CreateThread(NULL, 0, sampler, NULL, 0, NULL);
    if (h) { SetThreadPriority(h, THREAD_PRIORITY_ABOVE_NORMAL); CloseHandle(h); }
}
