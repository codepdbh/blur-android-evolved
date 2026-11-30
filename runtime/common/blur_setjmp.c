/*
 * blur_setjmp.c - guest setjmp/longjmp for the lifted Blur.exe (Lua 5.1 error
 * handling). Shared by the Windows validation host and the Android runtime.
 *
 * A call to MSVCR90!_setjmp3 is lifted in place (scripts/blur_lifter.py): the
 * lifted function calls blur_setjmp_prepare() and then the host setjmp on the
 * buffer it returns. The guest `longjmp` import is answered here: restore the
 * guest callee-saved registers, stack and SEH head recorded for that guest
 * jmp_buf, and host-longjmp back into the lifted frame.
 */
#include <stdint.h>
#include <string.h>
#include <setjmp.h>
#include "recomp_types.h"

#if defined(_MSC_VER)
#define BLUR_TLS __declspec(thread)
#else
#define BLUR_TLS _Thread_local
#endif

#define BLUR_JMP_RECORDS 128

typedef struct {
    uint32_t guest_jb;     /* guest jmp_buf address: the key */
    uint32_t ebx, esi, edi, ebp, esp, seh;
    jmp_buf host;
} blur_jmp_record_t;

static BLUR_TLS blur_jmp_record_t g_records[BLUR_JMP_RECORDS];
static BLUR_TLS uint32_t g_nrecords;
static BLUR_TLS uint32_t g_value;

extern uint32_t g_fs_base;
void blur_fatal(const char *why, uint32_t a, uint32_t b);

static blur_jmp_record_t *find(uint32_t jb) {
    for (uint32_t i = 0; i < g_nrecords; i++)
        if (g_records[i].guest_jb == jb) return &g_records[i];
    return 0;
}

void *blur_setjmp_prepare(uint32_t guest_jb, uint32_t guest_esp) {
    blur_jmp_record_t *r = find(guest_jb);
    if (!r) {
        if (g_nrecords == BLUR_JMP_RECORDS) {
            /* Buffers are stack slots of dead frames by now: recycle the oldest. */
            memmove(&g_records[0], &g_records[1], sizeof g_records[0] * (BLUR_JMP_RECORDS - 1));
            g_nrecords--;
        }
        r = &g_records[g_nrecords++];
        r->guest_jb = guest_jb;
    }
    r->ebx = g_ebx; r->esi = g_esi; r->edi = g_edi; r->ebp = g_ebp;
    r->esp = guest_esp;
    r->seh = MEM32(g_fs_base);
    return &r->host;
}

uint32_t blur_setjmp_value(void) { return g_value; }

/* cdecl void longjmp(jmp_buf env, int value): never returns to the caller. */
void blur_guest_longjmp(void) {
    uint32_t jb = MEM32(g_esp + 4), value = MEM32(g_esp + 8);
    blur_jmp_record_t *r = find(jb);
    if (!r) { blur_fatal("guest longjmp to a buffer no lifted setjmp recorded", jb, value); return; }
    g_ebx = r->ebx; g_esi = r->esi; g_edi = r->edi; g_ebp = r->ebp;
    g_esp = r->esp;
    MEM32(g_fs_base) = r->seh;
    g_value = value ? value : 1;
    longjmp(r->host, 1);
}
