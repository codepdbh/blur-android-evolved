/*
 * blur_vpad.c - virtual XInput pad 0 (state + optional test script).
 *
 * Script syntax (BLUR_PAD on the host):
 *     <button>[+<button>...]@<ms>[:<hold ms>][,...]
 *   e.g. "A@60000,START@65000:300,LT=255@70000:2000,LX=-32000@72000:500"
 * Buttons: A B X Y START BACK LB RB LS RS UP DOWN LEFT RIGHT; analog
 * LT/RT/LX/LY/RX/RY take "=<value>". Times are ms since the script loaded,
 * or presented frames when written "f<n>" ("A@f4200:f30" holds A for 30
 * frames from frame 4200): frame times keep a script on the game's own
 * progress when its speed changes. Default hold 150 ms (or 5 frames).
 * Entries may overlap; the state is their union.
 */
#include "blur_vpad.h"
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static CRITICAL_SECTION g_lock;
static volatile LONG g_lock_init;
static void lock(void) {
    if (InterlockedCompareExchange(&g_lock_init, 1, 0) == 0) { InitializeCriticalSection(&g_lock); g_lock_init = 2; }
    while (g_lock_init != 2) Sleep(0);
    EnterCriticalSection(&g_lock);
}
static void unlock(void) { LeaveCriticalSection(&g_lock); }
#else
#include <pthread.h>
static pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&g_mutex); }
static void unlock(void) { pthread_mutex_unlock(&g_mutex); }
#endif

static int g_enabled;
static blur_vpad_state g_state;
static uint32_t g_packet;

int blur_vpad_enabled(void) { return g_enabled; }
void blur_vpad_enable(int on) { g_enabled = on; }

void blur_vpad_set(const blur_vpad_state *s) {
    lock();
    if (memcmp(&g_state, s, sizeof *s)) { g_state = *s; g_packet++; }
    unlock();
}

uint32_t blur_vpad_get(blur_vpad_state *out) {
    lock();
    *out = g_state;
    uint32_t p = g_packet;
    unlock();
    return p;
}

/* ---- test script ---- */
#define SCRIPT_MAX 64
enum { AX_NONE, AX_LT, AX_RT, AX_LX, AX_LY, AX_RX, AX_RY };
typedef struct { uint16_t buttons; int axis; int value; uint32_t at, hold; int by_frame; } step_t;
static step_t g_steps[SCRIPT_MAX];
static int g_nsteps;

static const struct { const char *name; uint16_t bit; } k_buttons[] = {
    { "A", VPAD_A }, { "B", VPAD_B }, { "X", VPAD_X }, { "Y", VPAD_Y },
    { "START", VPAD_START }, { "BACK", VPAD_BACK }, { "LB", VPAD_LB }, { "RB", VPAD_RB },
    { "LS", VPAD_LS }, { "RS", VPAD_RS }, { "UP", VPAD_UP }, { "DOWN", VPAD_DOWN },
    { "LEFT", VPAD_LEFT }, { "RIGHT", VPAD_RIGHT },
};
static const char *k_axes[] = { "", "LT", "RT", "LX", "LY", "RX", "RY" };

static int parse_term(const char *t, size_t n, step_t *s) {
    const char *eq = memchr(t, '=', n);
    size_t name_n = eq ? (size_t)(eq - t) : n;
    for (size_t i = 0; i < sizeof k_buttons / sizeof k_buttons[0]; i++)
        if (!eq && strlen(k_buttons[i].name) == name_n && !strncmp(k_buttons[i].name, t, name_n)) {
            s->buttons |= k_buttons[i].bit;
            return 1;
        }
    for (int a = AX_LT; eq && a <= AX_RY; a++)
        if (strlen(k_axes[a]) == name_n && !strncmp(k_axes[a], t, name_n)) {
            s->axis = a;
            s->value = atoi(eq + 1);
            return 1;
        }
    return 0;
}

int blur_vpad_script_load(const char *script) {
    g_nsteps = 0;
    const char *p = script;
    while (p && *p && g_nsteps < SCRIPT_MAX) {
        step_t s = { 0, AX_NONE, 0, 0, 150, 0 };
        const char *at = strchr(p, '@');
        if (!at) break;
        for (const char *t = p; t < at;) {          /* terms joined by '+' */
            const char *plus = memchr(t, '+', (size_t)(at - t));
            const char *e = plus ? plus : at;
            if (!parse_term(t, (size_t)(e - t), &s)) return -1;
            t = plus ? plus + 1 : at;
        }
        char *end;
        const char *t = at + 1;
        if (*t == 'f') { s.by_frame = 1; s.hold = 5; t++; }
        s.at = (uint32_t)strtoul(t, &end, 10);
        if (*end == ':') {
            t = end + 1;
            if (*t == 'f') t++;
            s.hold = (uint32_t)strtoul(t, &end, 10);
        }
        g_steps[g_nsteps++] = s;
        p = *end == ',' ? end + 1 : NULL;
    }
    if (g_nsteps) g_enabled = 1;
    return g_nsteps;
}

void blur_vpad_script_tick(uint32_t ms, uint32_t frame) {
    if (!g_nsteps) return;
    blur_vpad_state s;
    memset(&s, 0, sizeof s);
    for (int i = 0; i < g_nsteps; i++) {
        const step_t *st = &g_steps[i];
        uint32_t now = st->by_frame ? frame : ms;
        if (now < st->at || now >= st->at + st->hold) continue;
        s.buttons |= st->buttons;
        switch (st->axis) {
        case AX_LT: s.lt = (uint8_t)st->value; break;
        case AX_RT: s.rt = (uint8_t)st->value; break;
        case AX_LX: s.lx = (int16_t)st->value; break;
        case AX_LY: s.ly = (int16_t)st->value; break;
        case AX_RX: s.rx = (int16_t)st->value; break;
        case AX_RY: s.ry = (int16_t)st->value; break;
        }
    }
    blur_vpad_set(&s);
}
