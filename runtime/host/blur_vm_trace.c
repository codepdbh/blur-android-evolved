/*
 * blur_vm_trace.c - DIAGNOSTIC ONLY (Windows host, BLUR_VM_TRACE=<dir>).
 *
 * Records the sequence of SecuROM-VM handlers that the first VM invocation
 * runs, so the recompiled VM can be compared with the original code running
 * natively (BLUR_NATIVE=1, the oracle). Not used by the port itself.
 *
 *   lifted : every dispatch lookup of a handler address is logged, with the
 *            guest registers of the last register spill.
 *   native : an int3 on the dispatcher entry (0x01FC9100) starts single-step
 *            tracing; every step that lands on a handler entry is logged with
 *            the real registers. API calls leaving the image are stepped over
 *            with an int3 on the return address. Tracing ends when execution
 *            returns below the wrapper section.
 *
 * Output: <BLUR_VM_TRACE dir>/vmtrace_<native|lifted>.txt.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#define VM_TABLE   0x01FCA100u
#define VM_DISP    0x01FC9100u
#define IMG_LO     0x00400000u
#define IMG_HI     0x020CE000u
#define WRAP_LO    0x0125B000u
#define MAX_LINES  20000

static uint32_t g_handlers[1024];
static int g_nhandlers;
static FILE *g_out;
static int g_lines, g_active, g_done;

static int is_handler(uint32_t va) {
    for (int i = 0; i < g_nhandlers; i++)
        if (g_handlers[i] == va) return 1;
    return va == 0x01FCB12Cu || va == VM_DISP;
}

/* Native side: an int3 on every handler entry and on the dispatcher. On a
 * hit the original byte is put back, one instruction is single-stepped and
 * the int3 re-armed. A second int3 on the first invocation's return address
 * ends the trace. TF is only ever set for that one instruction. */
static uint8_t g_orig[1024];
static uint32_t g_rearm, g_exit_bp;
static uint8_t g_exit_orig;

static void poke(uint32_t va, uint8_t b) {
    *(volatile uint8_t *)(uintptr_t)va = b;
    FlushInstructionCache(GetCurrentProcess(), (void *)(uintptr_t)va, 1);
}

static int handler_index(uint32_t va) {
    for (int i = 0; i < g_nhandlers; i++)
        if (g_handlers[i] == va) return i;
    return -1;
}

static LONG CALLBACK vm_trace_veh(EXCEPTION_POINTERS *ep) {
    CONTEXT *c = ep->ContextRecord;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == 0x4000001Fu) code = EXCEPTION_BREAKPOINT;      /* STATUS_WX86_BREAKPOINT */
    if (code == 0x4000001Eu) code = EXCEPTION_SINGLE_STEP;     /* STATUS_WX86_SINGLE_STEP */
    if (code == EXCEPTION_SINGLE_STEP) {
        if (g_rearm) { poke(g_rearm, 0xCC); g_rearm = 0; }
        c->EFlags &= ~0x100u;     /* also swallows a TF the guest popfd'd back */
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code != EXCEPTION_BREAKPOINT) return EXCEPTION_CONTINUE_SEARCH;
    uint32_t at = (uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    if (g_exit_bp && at == g_exit_bp) {
        poke(at, g_exit_orig);
        fprintf(g_out, "EXIT %08X eax=%08X ecx=%08X edx=%08X esp=%08X\n", at, c->Eax, c->Ecx, c->Edx, c->Esp);
        for (int i = 0; i < g_nhandlers; i++) poke(g_handlers[i], g_orig[i]);
        g_done = 1; g_rearm = 0;
        fclose(g_out); g_out = NULL;
        c->Eip = at;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    int i = handler_index(at);
    if (i < 0 || g_done) return EXCEPTION_CONTINUE_SEARCH;
    if (at == VM_DISP) {
        uint32_t ret = *(uint32_t *)(uintptr_t)c->Esp;
        fprintf(g_out, "ENTER %08X ret=%08X\n", at, ret);
        if (!g_active) {
            g_active = 1;
            g_exit_bp = ret; g_exit_orig = *(uint8_t *)(uintptr_t)ret; poke(ret, 0xCC);
        }
    } else if (g_lines++ < MAX_LINES) {
        fprintf(g_out, "H %08X eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X ebp=%08X esp=%08X\n",
                at, c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
    }
    fflush(g_out);
    poke(at, g_orig[i]);
    g_rearm = at;
    c->Eip = at;
    c->EFlags |= 0x100u;
    return EXCEPTION_CONTINUE_EXECUTION;
}

void blur_vm_trace_init(int native) {
    if (!getenv("BLUR_VM_TRACE")) return;
    for (uint32_t p = VM_TABLE; *(uint32_t *)(uintptr_t)p && g_nhandlers < 1023; p += 4)
        g_handlers[g_nhandlers++] = *(uint32_t *)(uintptr_t)p;
    /* BLUR_VM_TRACE names the output directory (never the game folder). */
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s/%s", getenv("BLUR_VM_TRACE"),
             native ? "vmtrace_native.txt" : "vmtrace_lifted.txt");
    g_out = fopen(path, "w");
    if (!g_out) return;
    fprintf(g_out, "# %d handlers\n", g_nhandlers);
    if (native) {
        g_handlers[g_nhandlers++] = VM_DISP;
        AddVectoredExceptionHandler(1, vm_trace_veh);
        for (int i = 0; i < g_nhandlers; i++) {
            g_orig[i] = *(uint8_t *)(uintptr_t)g_handlers[i];
            poke(g_handlers[i], 0xCC);
        }
    }
}

/* Lifted side: called from recomp_lookup_manual for every dispatch. */
void blur_vm_trace_lifted(uint32_t va) {
    extern uint32_t g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_ebp, g_esp;
    if (!g_out || g_done) return;
    if (va == VM_DISP && !g_active) {
        g_active = 1;
        fprintf(g_out, "ENTER %08X\n", va);
    }
    if (!g_active) return;
    if (va < WRAP_LO && va >= IMG_LO) {
        fprintf(g_out, "EXIT %08X eax=%08X\n", va, g_eax);
        fclose(g_out); g_done = 1;
        return;
    }
    if (is_handler(va) && g_lines++ < MAX_LINES)
        fprintf(g_out, "H %08X eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X ebp=%08X esp=%08X (stale)\n",
                va, g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_ebp, g_esp);
    else if (g_lines < MAX_LINES)
        fprintf(g_out, "D %08X\n", va);
    fflush(g_out);
}
