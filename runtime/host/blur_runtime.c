/*
 * blur_runtime.c (from nfsmwpc-recompiled nfs_runtime.c) - runtime pieces the lifted Blur.exe links against that are
 * specific to this project: SSE state, the loud-failure hooks, and the crash
 * report. The machine itself (registers, dispatch, bridge) is pcrecomp's
 * native32.
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "recomp_types.h"
#include "recomp_trace.h"
#include "native32.h"
#include "nfs_runtime.h"
#include "nfs_log.h"

/* The SSE register file (g_xmm, g_mxcsr) is defined by native32 with the
 * rest of the register file. */

/* ---- names ---- */
const char *nfs_native_name(uint32_t va) { return native32_name(va); }

/* ---- the report ---- */
static volatile LONG g_reporting;

static void out(FILE *f, const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    nfs_log(NFS_CRASH, "%s", line);
    if (f) { fputs(line, f); fputc('\n', f); }
}

static int readable(uint32_t va, uint32_t n) {
    MEMORY_BASIC_INFORMATION mbi;
    if (va < 0x10000) return 0;
    if (!VirtualQuery((void *)(uintptr_t)va, &mbi, sizeof mbi)) return 0;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
    return va + n <= (uint32_t)(uintptr_t)mbi.BaseAddress + (uint32_t)mbi.RegionSize;
}

void nfs_report(const char *why, const void *host_ctx) {
    if (InterlockedExchange(&g_reporting, 1)) return;   /* one report per process */
    char path[700];
    snprintf(path, sizeof path, "%s/crash_%s.txt", nfs_log_dir(), nfs_log_stamp());
    FILE *f = fopen(path, "w");
    out(f, "==== Blur recomp crash report ====");
    out(f, "reason      : %s", why);
    out(f, "thread      : %lu", GetCurrentThreadId());
    out(f, "guest func  : sub_%08X (the lifted function running)", g_cur_func);
    out(f, "last import : %s", g_cur_import ? g_cur_import : "(none)");
    if (host_ctx) {
        const CONTEXT *c = (const CONTEXT *)host_ctx;
        HMODULE m = NULL;
        char mod[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)(uintptr_t)c->Eip, &m))
            GetModuleFileNameA(m, mod, sizeof mod);
        out(f, "host EIP    : %08X in %s (+0x%X)", c->Eip, mod,
            m ? c->Eip - (DWORD)(uintptr_t)m : 0);
        out(f, "host regs   : EAX=%08X EBX=%08X ECX=%08X EDX=%08X ESI=%08X EDI=%08X EBP=%08X ESP=%08X",
            c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
        for (int i = -8; i < 24; i++) {
            uint32_t a = c->Esp + 4u * i;
            if (!readable(a, 4)) continue;
            uint32_t v = *(uint32_t *)(uintptr_t)a;
            char vm[MAX_PATH] = "";
            HMODULE vmod = NULL;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   (LPCSTR)(uintptr_t)v, &vmod) && vmod) {
                GetModuleFileNameA(vmod, vm, sizeof vm);
            }
            out(f, "  host %s%08X  %08X %s", i == 0 ? ">" : " ", a, v, vm);
        }
    }
    out(f, "guest regs  : EAX=%08X EBX=%08X ECX=%08X EDX=%08X", g_eax, g_ebx, g_ecx, g_edx);
    out(f, "              ESI=%08X EDI=%08X EBP=%08X ESP=%08X", g_esi, g_edi, g_ebp, g_esp);
    out(f, "guest flags : kind=%u a=%08X b=%08X cf=%u   FS base=%08X", g_flag_k, g_flag_a,
        g_flag_b, g_flag_cf, g_fs_base);
    out(f, "x87         : top=%d cw=%04X st0=%g st1=%g", g_fp_top, g_fpu_cw, g_st[0], g_st[1]);

    out(f, "guest stack (ESP upward; values inside .text marked '<- code'):");
    for (int i = 0; i < 48; i++) {
        uint32_t a = g_esp + 4u * i;
        if (!readable(a, 4)) { out(f, "  %08X  <unreadable>", a); break; }
        uint32_t v = *(uint32_t *)(uintptr_t)a;
        int code = (v >= 0x00401000u && v < 0x00E53000u) || (v >= 0x0125B000u && v < 0x020CE000u);
        out(f, "  %08X  %08X%s", a, v, code ? "  <- code" : "");
    }

    out(f, "last indirect calls (newest first; %u total):", g_icall_count);
    for (uint32_t i = 1; i <= 32 && i <= g_icall_trace_idx; i++) {
        uint32_t k = (g_icall_trace_idx - i) & (ICALL_TRACE_SIZE - 1);
        const char *n = native32_name(g_icall_trace[k]);
        out(f, "  -> %08X from sub_%08X %s", g_icall_trace[k], g_icall_from[k], n ? n : "");
    }

    out(f, "last native calls (newest first):");
    for (uint32_t i = 1; i <= 32 && i <= g_native_ring_idx; i++) {
        native32_call_rec_t *r = &g_native_ring[(g_native_ring_idx - i) & (NATIVE32_RING - 1)];
        const char *n = native32_name(r->target);
        out(f, "  [t%lu] %-36s from sub_%08X (%08X %08X %08X) -> %s%08X", (unsigned long)r->tid,
            n ? n : "?", r->from, r->a0, r->a1, r->a2, r->done ? "" : "(running) ", r->ret);
    }
    recomp_dump_trace(why);
    recomp_trace_flush();
    out(f, "==== end (written to %s) ====", f ? path : "(no file)");
    if (f) fclose(f);
    nfs_log_flush();
}

/* ---- loud failures from generated code ---- */
void recomp_unimpl(uint32_t va, const char *what) {
    char why[300];
    snprintf(why, sizeof why, "RECOMP_UNIMPL at guest 0x%08X: %s", va, what);
    nfs_report(why, NULL);
    TerminateProcess(GetCurrentProcess(), 3);
}

void recomp_unresolved(const char *kind, uint32_t va, uint32_t from) {
    char why[300];
    const char *n = native32_name(va);
    snprintf(why, sizeof why, "%s to unlifted guest address 0x%08X from sub_%08X %s",
             kind, va, from, n ? n : "");
    if (va >= 0x01FCB100u && va < 0x01FCDCC0u) {
        /* Inside a SecuROM-VM context (10 x 0x460 bytes): dump the context so
         * the code the VM generated there can be studied. */
        uint32_t ctx = 0x01FCB100u + (va - 0x01FCB100u) / 0x460u * 0x460u;
        const uint8_t *b = (const uint8_t *)(uintptr_t)ctx;
        for (uint32_t o = 0; o < 0x100; o += 16) {
            char line[80]; int k = snprintf(line, sizeof line, "VMCTX %08X:", ctx + o);
            for (int j = 0; j < 16; j++) k += snprintf(line + k, sizeof line - k, " %02X", b[o + j]);
            fprintf(stderr, "%s\n", line);
        }
    }
    nfs_report(why, NULL);
    TerminateProcess(GetCurrentProcess(), 4);
}

/* ---- manual overrides ---- */
recomp_func_t recomp_lookup_manual(uint32_t va) {
    { extern void blur_vm_trace_lifted(uint32_t); blur_vm_trace_lifted(va); }
    return (recomp_func_t)nfs_override_lookup(va);
}

/* ---- host exceptions ----
 *
 * Only faults raised in OUR code (the host exe: lifted bodies and runtime) or
 * at a guest address are reported. Native libraries and drivers raise and
 * handle their own exceptions all the time, and C++ throws pass through here
 * too; reporting those would bury the real crash. */
static uint32_t g_host_lo, g_host_hi;

static LONG CALLBACK crash_veh(EXCEPTION_POINTERS *ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    uint32_t pc = (uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    int fatal = code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
                code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_STACK_OVERFLOW ||
                code == EXCEPTION_PRIV_INSTRUCTION || code == STATUS_HEAP_CORRUPTION;
    static int report_all = -1;
    if (report_all < 0) report_all = getenv("BLUR_REPORT_ALL") != NULL;
    int ours = (pc >= g_host_lo && pc < g_host_hi) || native32_in_guest(pc) || report_all;
    if (fatal && ours) {
        char why[256];
        if (code == EXCEPTION_ACCESS_VIOLATION)
            snprintf(why, sizeof why, "host exception %08lX (%s of %08lX)", code,
                     ep->ExceptionRecord->ExceptionInformation[0] == 0 ? "read" :
                     ep->ExceptionRecord->ExceptionInformation[0] == 1 ? "write" : "execute",
                     (unsigned long)ep->ExceptionRecord->ExceptionInformation[1]);
        else
            snprintf(why, sizeof why, "host exception %08lX", code);
        nfs_report(why, ep->ContextRecord);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void nfs_install_crash_handler(void) {
    HMODULE self = GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((BYTE *)self + ((IMAGE_DOS_HEADER *)self)->e_lfanew);
    g_host_lo = (uint32_t)(uintptr_t)self;
    g_host_hi = g_host_lo + nt->OptionalHeader.SizeOfImage;
    AddVectoredExceptionHandler(0, crash_veh);
}

/* ---- guest static TLS ----
 * Blur uses __declspec(thread) (MSVC implicit TLS): code reads the TLS array
 * at fs:[2Ch], indexes it with the image's _tls_index, and uses the block.
 * The Windows loader builds that for the image it loaded (the host), not for
 * Blur.exe, so every guest TIB gets its own block here: a copy of the .tls
 * template plus zero fill, at index 0 (the value _tls_index already holds). */
static uint32_t g_tls_start, g_tls_size, g_tls_zero, g_tls_index_va;

static void guest_tib_tls(uint32_t *tib) {
    if (!g_tls_size && !g_tls_zero) return;
    uint32_t n = g_tls_size + g_tls_zero;
    uint8_t *block = (uint8_t *)VirtualAlloc(NULL, n + 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    uint32_t *array = (uint32_t *)(block + ((n + 15) & ~15u));
    memcpy(block, (const void *)(uintptr_t)g_tls_start, g_tls_size);   /* zero fill: VirtualAlloc */
    array[*(uint32_t *)(uintptr_t)g_tls_index_va] = (uint32_t)(uintptr_t)block;
    tib[0x2C / 4] = (uint32_t)(uintptr_t)array;
}

void blur_guest_tls_init(void) {
    extern void (*native32_tib_hook)(uint32_t *tib);
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(uintptr_t)(NFS_GUEST_BASE +
        ((IMAGE_DOS_HEADER *)(uintptr_t)NFS_GUEST_BASE)->e_lfanew);
    IMAGE_DATA_DIRECTORY d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    if (!d.VirtualAddress) return;
    IMAGE_TLS_DIRECTORY32 *t = (IMAGE_TLS_DIRECTORY32 *)(uintptr_t)(NFS_GUEST_BASE + d.VirtualAddress);
    g_tls_start = t->StartAddressOfRawData;
    g_tls_size = t->EndAddressOfRawData - t->StartAddressOfRawData;
    g_tls_zero = t->SizeOfZeroFill;
    g_tls_index_va = t->AddressOfIndex;
    /* Blur has no TLS callbacks (AddressOfCallBacks lists none); refuse
     * silently-wrong behaviour if a different image had some. */
    if (t->AddressOfCallBacks && *(uint32_t *)(uintptr_t)t->AddressOfCallBacks)
        { extern void blur_fatal(const char *, uint32_t, uint32_t); blur_fatal("guest image has TLS callbacks, which the host does not run", t->AddressOfCallBacks, 0); }
    native32_tib_hook = guest_tib_tls;
    NFS_LOG(BOOT, "guest static TLS: template %08X+%u, zero fill %u, index at %08X",
            g_tls_start, g_tls_size, g_tls_zero, g_tls_index_va);
}
