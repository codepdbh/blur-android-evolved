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

    /* DIAGNOSTIC: BLUR_CRASH_DUMP=[*..]<hex va>:<hex len>[,...] adds guest
     * memory; each leading '*' first replaces va with the dword stored there. */
    for (const char *s = getenv("BLUR_CRASH_DUMP"); s && *s;) {
        char *e;
        int deref = 0;
        while (*s == '*') { deref++; s++; }
        uint32_t va = (uint32_t)strtoul(s, &e, 16), len = 0x40;
        if (e == s) break;
        while (deref-- > 0 && readable(va, 4)) va = *(uint32_t *)(uintptr_t)va;
        if (*e == ':') len = (uint32_t)strtoul(e + 1, &e, 16);
        out(f, "guest memory %08X+%X:", va, len);
        for (uint32_t o = 0; o < len; o += 16) {
            if (!readable(va + o, 16)) { out(f, "  %08X  <unreadable>", va + o); break; }
            const uint32_t *w = (const uint32_t *)(uintptr_t)(va + o);
            out(f, "  %08X  %08X %08X %08X %08X", va + o, w[0], w[1], w[2], w[3]);
        }
        s = (*e == ',') ? e + 1 : e;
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
/* DIAGNOSTIC: BLUR_WATCH_ICALL=<hex va>[,<hex va>...] (up to 4) logs every
 * indirect call/jump to one of those guest addresses. The lookup hands back
 * a thunk that runs after the call site spilled its registers, so the logged
 * ecx and stack words (esp+4.. are a call's arguments) are current. */
#define WATCH_N 4
static uint32_t g_watch[WATCH_N];
static int g_nwatch = -1;

static void watch_log(int i) {
    extern uint32_t g_esp, g_ecx;
    const uint32_t *sp = (const uint32_t *)(uintptr_t)g_esp;
    fprintf(stderr, "[BLUR:WATCH] t%lu icall %08X from sub_%08X ecx=%08X args %08X %08X %08X %08X\n",
            GetCurrentThreadId(), g_watch[i], g_cur_func, g_ecx, sp[1], sp[2], sp[3], sp[4]);
    /* first argument as text, when it is a readable printable string */
    const char *a0 = (const char *)(uintptr_t)sp[1];
    if (sp[1] >= 0x10000u && readable(sp[1], 8) && a0[0] >= 0x20 && a0[0] < 0x7F)
        fprintf(stderr, "[BLUR:WATCH]   arg0 \"%.120s\"\n", a0);
    else if (sp[1] >= 0x10000u && readable(sp[1], 16)) {
        const uint8_t *b = (const uint8_t *)a0;
        fprintf(stderr, "[BLUR:WATCH]   arg0 bytes %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X\n",
                b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    }
    fflush(stderr);
    recomp_func_t fn = recomp_lookup(g_watch[i]);
    if (!fn) { extern void blur_fatal(const char *, uint32_t, uint32_t); blur_fatal("BLUR_WATCH_ICALL target is not a lifted function", g_watch[i], 0); }
    uint32_t va = g_watch[i];
    fn();
    fprintf(stderr, "[BLUR:WATCH]   %08X returned eax=%08X\n", va, g_eax);
    fflush(stderr);
}
static void watch_t0(void) { watch_log(0); }
static void watch_t1(void) { watch_log(1); }
static void watch_t2(void) { watch_log(2); }
static void watch_t3(void) { watch_log(3); }
static recomp_func_t const g_watch_thunk[WATCH_N] = { watch_t0, watch_t1, watch_t2, watch_t3 };

/* DIAGNOSTIC: direct-call tracer. Only generated files built through the
 * BLUR_CALLTRACE_GEN CMake option call this (their RECOMP_CALL is redefined,
 * see runtime/host/blur_calltrace.h); everything else is untouched. At run
 * time BLUR_CALLTRACE=<lo>-<hi> logs, for each direct call made BY a function
 * in [lo, hi), the callee, its first four stack arguments and the eax it
 * returned. Capped at CALLTRACE_MAX lines. */
#define CALLTRACE_MAX 40000
void blur_calltrace(uint32_t caller, const char *callee, uint32_t sp_before) {
    static uint32_t lo = 1, hi = 0;
    static volatile LONG lines;
    if (lo > hi) {
        const char *e = getenv("BLUR_CALLTRACE");
        char *end;
        lo = 0; hi = 0;
        if (e && *e) { lo = strtoul(e, &end, 16); hi = *end == '-' ? strtoul(end + 1, NULL, 16) : 0; }
    }
    if (caller - lo >= hi - lo) return;
    if (InterlockedIncrement(&lines) > CALLTRACE_MAX) return;
    const uint32_t *a = (const uint32_t *)(uintptr_t)sp_before;
    fprintf(stderr, "[BLUR:CALL] t%lu %08X -> %s(%08X %08X %08X %08X) ecx=%08X eax=%08X\n", GetCurrentThreadId(),
            caller, callee, a[0], a[1], a[2], a[3], g_ecx, g_eax);
}
void blur_calltrace_va(uint32_t caller, uint32_t va, uint32_t sp_before) {
    char name[24];
    snprintf(name, sizeof name, "icall_%08X", va);
    blur_calltrace(caller, name, sp_before);
}

static recomp_func_t watch_icall(uint32_t va) {
    if (g_nwatch < 0) {
        g_nwatch = 0;
        const char *s = getenv("BLUR_WATCH_ICALL");
        while (s && *s && g_nwatch < WATCH_N) {
            char *end;
            uint32_t v = (uint32_t)strtoul(s, &end, 16);
            if (end == s) break;
            g_watch[g_nwatch++] = v;
            s = (*end == ',') ? end + 1 : end;
        }
    }
    for (int i = 0; i < g_nwatch; i++)
        if (g_watch[i] == va) return g_watch_thunk[i];
    return 0;
}

/* DIAGNOSTIC (BLUR_NATIVE_RANGE bisection only): lifted code reaching a guest
 * address that has no lifted entry (SecuROM splits functions: a lifted chunk
 * jumps back into the middle of a function that runs natively) runs that
 * address as the original code. Off unless a native range is set. */
static __declspec(thread) uint32_t t_native_target;
static void native_target_thunk(void) {
    extern void recomp_run_native(uint32_t va);
    recomp_run_native(t_native_target);
}
static recomp_func_t native_range_unlifted(uint32_t va) {
    extern uint32_t g_native_lo, g_native_hi;
    if (g_native_hi <= g_native_lo || va < 0x00401000u || va >= 0x020CE000u) return 0;
    if (recomp_lookup(va)) return 0;
    t_native_target = va;
    return native_target_thunk;
}

recomp_func_t recomp_lookup_manual(uint32_t va) {
    { extern void blur_vm_trace_lifted(uint32_t); blur_vm_trace_lifted(va); }
    if (g_nwatch) { recomp_func_t w = watch_icall(va); if (w) return w; }
    recomp_func_t o = (recomp_func_t)nfs_override_lookup(va);
    return o ? o : native_range_unlifted(va);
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

/* DIAGNOSTIC (BLUR_NATIVE_RANGE bisection only): native code in the range
 * may jump to guest code that has no lifted entry (an atexit thunk, the middle
 * of a function split by SecuROM). native32 can only redirect execute faults
 * to lifted entries, so such a page is made executable and runs as the
 * original code too. Every page widened this way is logged: the bisection
 * result covers the range plus those pages. */
static LONG CALLBACK native_range_widen_veh(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    uint32_t pc = (uint32_t)(uintptr_t)er->ExceptionAddress;
    if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || er->ExceptionInformation[0] != 8)
        return EXCEPTION_CONTINUE_SEARCH;
    if (pc < 0x00401000u || pc >= 0x020CE000u || recomp_lookup(pc))
        return EXCEPTION_CONTINUE_SEARCH;
    DWORD old;
    if (!VirtualProtect((void *)(uintptr_t)(pc & ~0xFFFu), 0x1000, PAGE_EXECUTE_READWRITE, &old))
        return EXCEPTION_CONTINUE_SEARCH;
    NFS_LOG(BOOT, "BLUR_NATIVE_RANGE: unlifted target %08X, page %08X now runs natively too", pc, pc & ~0xFFFu);
    return EXCEPTION_CONTINUE_EXECUTION;
}

void blur_native_range_widen_init(void) {
    extern uint32_t g_native_lo, g_native_hi;
    if (g_native_hi > g_native_lo)
        AddVectoredExceptionHandler(1, native_range_widen_veh);
}
