/*
 * blur_shims.c - Blur-specific import bodies for the Windows validation host.
 * They run inside the lifted model: arguments at g_esp+4.., a stdcall shim
 * pops its arguments, a cdecl shim pops only the return address.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp_types.h"
#include "native32.h"
#include "nfs_runtime.h"
#include "nfs_log.h"
#include "blur_vpad.h"
uint32_t nfs_d3d9_frames(void);   /* d3d9_trace.c */

#define ARG(i) (*(uint32_t *)(uintptr_t)(g_esp + 4 + 4 * (i)))
#define RET(v, nargs) do { g_eax = (uint32_t)(v); g_esp += 4 + 4 * (nargs); } while (0)

void blur_guest_longjmp(void);   /* runtime/common/blur_setjmp.c */

/* The guest's SEH chain lives in the simulated TIB, so a real RaiseException
 * never reaches the guest's __try handlers. 0x406D1388 is the MSVC
 * "SetThreadName" convention: raised only for an attached debugger and
 * handled by the raiser's own __except. Without a debugger it has no effect,
 * so returning is exactly what the original observes. Anything else is
 * reported as fatal until guest SEH dispatch is implemented. */
static void shim_RaiseException(void) {
    uint32_t code = ARG(0);
    if (code == 0x406D1388u) {
        g_esp += 4 + 16;   /* stdcall, 4 arguments */
        return;
    }
    char why[160];
    snprintf(why, sizeof why, "guest RaiseException(0x%08X) needs guest SEH dispatch", code);
    nfs_report(why, NULL);
    TerminateProcess(GetCurrentProcess(), 5);
}

/* cdecl longjmp: restores the record of the setjmp lifted in place. */
static void shim_longjmp(void) { blur_guest_longjmp(); }

void blur_fatal(const char *why, uint32_t a, uint32_t b) {
    char line[256];
    snprintf(line, sizeof line, "%s (0x%08X, 0x%08X)", why, a, b);
    nfs_report(line, NULL);
    TerminateProcess(GetCurrentProcess(), 6);
}

/* ---- file reads (FILE log), pass-through ----
 * The game reads its .pak archives with these; the log shows which reads
 * happen, from which thread, and whether any fail. Capped so a long run does
 * not flood the log: the first READ_LOG_MAX calls, then every failure. */
#define READ_LOG_MAX 400
static volatile LONG g_reads;

/* BOOL ReadFile(h, buf, n, *read, overlapped) */
static void shim_ReadFile(void) {
    DWORD *got = (DWORD *)(uintptr_t)ARG(3);
    BOOL ok = ReadFile((HANDLE)(uintptr_t)ARG(0), (void *)(uintptr_t)ARG(1), ARG(2), got,
                       (LPOVERLAPPED)(uintptr_t)ARG(4));
    DWORD err = GetLastError();
    LONG n = InterlockedIncrement(&g_reads);
    if (n <= 400) {   /* same line as the Android runtime's, for a byte-for-byte comparison */
        const OVERLAPPED *ov = (const OVERLAPPED *)(uintptr_t)ARG(4);
        unsigned long long off = ov ? ((unsigned long long)ov->OffsetHigh << 32 | ov->Offset) : 0;
        DWORD bytes = got ? *got : 0;
        uint32_t h = 2166136261u;
        const uint8_t *p = (const uint8_t *)(uintptr_t)ARG(1);
        for (DWORD i = 0; ok && i < bytes; i++) h = (h ^ p[i]) * 16777619u;
        char name[MAX_PATH] = "?";
        DWORD len = GetFinalPathNameByHandleA((HANDLE)(uintptr_t)ARG(0), name, sizeof name, 0);
        const char *base = len ? strrchr(name, '\\') : NULL;
        NFS_LOG(FILE, "READ %s @%llu n=%u got=%u fnv=%08x", base ? base + 1 : name, off, ARG(2), (unsigned)bytes, h);
    }
    if (n <= READ_LOG_MAX || !ok)
        NFS_LOG(FILE, "t%lu ReadFile(%08X, %08X, %u, ovl %08X) -> %d read %u%s err %lu", GetCurrentThreadId(),
                ARG(0), ARG(1), ARG(2), ARG(4), ok, got ? *got : 0, n == READ_LOG_MAX ? " (log cap)" : "",
                ok ? 0 : err);
    SetLastError(err);
    RET(ok, 5);
}

/* HANDLE CreateFileMappingA(h, sa, protect, sizehi, sizelo, name) */
static void shim_CreateFileMappingA(void) {
    HANDLE m = CreateFileMappingA((HANDLE)(uintptr_t)ARG(0), (LPSECURITY_ATTRIBUTES)(uintptr_t)ARG(1), ARG(2),
                                  ARG(3), ARG(4), (const char *)(uintptr_t)ARG(5));
    DWORD err = GetLastError();
    NFS_LOG(FILE, "CreateFileMappingA(%08X, prot %X, size %X:%X, \"%s\") -> %p err %lu", ARG(0), ARG(2),
            ARG(3), ARG(4), ARG(5) ? (const char *)(uintptr_t)ARG(5) : "", m, m ? 0 : err);
    SetLastError(err);
    RET((uint32_t)(uintptr_t)m, 6);
}

/* void *MapViewOfFile(m, access, offhi, offlo, n) */
static void shim_MapViewOfFile(void) {
    void *p = MapViewOfFile((HANDLE)(uintptr_t)ARG(0), ARG(1), ARG(2), ARG(3), ARG(4));
    DWORD err = GetLastError();
    NFS_LOG(FILE, "MapViewOfFile(%08X, %X, off %X:%X, %X) -> %p err %lu", ARG(0), ARG(1), ARG(2), ARG(3),
            ARG(4), p, p ? 0 : err);
    SetLastError(err);
    RET((uint32_t)(uintptr_t)p, 5);
}

/* ---- wide-char file system and special folders (FILE log), pass-through ----
 * The save system uses these (profiles, autosave); CreateFileA alone did
 * not show it. Each call is logged with its result and the error. */
static void log_w(const char *what, const wchar_t *path, uint32_t r, DWORD err) {
    char p[300];
    WideCharToMultiByte(CP_UTF8, 0, path ? path : L"(null)", -1, p, sizeof p, NULL, NULL);
    NFS_LOG(FILE, "%s(\"%s\") -> %08X err %lu", what, p, r, err);
}

/* HANDLE CreateFileW(name, access, share, sa, disp, flags, template) */
static void shim_CreateFileW(void) {
    const wchar_t *n = (const wchar_t *)(uintptr_t)ARG(0);
    HANDLE h = CreateFileW(n, ARG(1), ARG(2), (LPSECURITY_ATTRIBUTES)(uintptr_t)ARG(3), ARG(4), ARG(5),
                           (HANDLE)(uintptr_t)ARG(6));
    DWORD err = GetLastError();
    char what[64];
    snprintf(what, sizeof what, "CreateFileW[acc %08X disp %u]", ARG(1), ARG(4));
    log_w(what, n, (uint32_t)(uintptr_t)h, h == INVALID_HANDLE_VALUE ? err : 0);
    SetLastError(err);
    RET((uint32_t)(uintptr_t)h, 7);
}

/* HANDLE FindFirstFileW(pattern, WIN32_FIND_DATAW *) */
static void shim_FindFirstFileW(void) {
    const wchar_t *n = (const wchar_t *)(uintptr_t)ARG(0);
    HANDLE h = FindFirstFileW(n, (LPWIN32_FIND_DATAW)(uintptr_t)ARG(1));
    DWORD err = GetLastError();
    log_w("FindFirstFileW", n, (uint32_t)(uintptr_t)h, h == INVALID_HANDLE_VALUE ? err : 0);
    SetLastError(err);
    RET((uint32_t)(uintptr_t)h, 2);
}

/* BOOL CreateDirectoryW(path, sa) */
static void shim_CreateDirectoryW(void) {
    const wchar_t *n = (const wchar_t *)(uintptr_t)ARG(0);
    BOOL ok = CreateDirectoryW(n, (LPSECURITY_ATTRIBUTES)(uintptr_t)ARG(1));
    DWORD err = GetLastError();
    log_w("CreateDirectoryW", n, ok, ok ? 0 : err);
    SetLastError(err);
    RET(ok, 2);
}

/* DWORD GetFileAttributesW(path) */
static void shim_GetFileAttributesW(void) {
    const wchar_t *n = (const wchar_t *)(uintptr_t)ARG(0);
    DWORD a = GetFileAttributesW(n);
    DWORD err = GetLastError();
    log_w("GetFileAttributesW", n, a, a == INVALID_FILE_ATTRIBUTES ? err : 0);
    SetLastError(err);
    RET(a, 1);
}

/* BOOL SHGetSpecialFolderPathW(hwnd, out, csidl, create) */
static void shim_SHGetSpecialFolderPathW(void) {
    typedef BOOL (WINAPI *fn_t)(HWND, LPWSTR, int, BOOL);
    static fn_t real;
    if (!real) real = (fn_t)GetProcAddress(LoadLibraryA("SHELL32.dll"), "SHGetSpecialFolderPathW");
    wchar_t *out = (wchar_t *)(uintptr_t)ARG(1);
    BOOL ok = real ? real((HWND)(uintptr_t)ARG(0), out, (int)ARG(2), ARG(3)) : FALSE;
    char what[64];
    snprintf(what, sizeof what, "SHGetSpecialFolderPathW[csidl %u]", ARG(2));
    log_w(what, ok ? out : NULL, ok, 0);
    RET(ok, 4);
}

/* ---- process exit, logged with who asked (BOOT log), pass-through ---- */
static void log_exit_caller(const char *what, uint32_t code) {
    const uint32_t *sp = (const uint32_t *)(uintptr_t)g_esp;
    NFS_LOG(BOOT, "%s(%u) t%lu from sub_%08X, ret %08X; stack %08X %08X %08X %08X %08X %08X %08X %08X",
            what, code, GetCurrentThreadId(), g_cur_func, sp[0], sp[2], sp[3], sp[4], sp[5], sp[6], sp[7],
            sp[8], sp[9]);
}

/* void ExitProcess(code) */
static void shim_ExitProcess(void) {
    log_exit_caller("ExitProcess", ARG(0));
    ExitProcess(ARG(0));
}

/* BOOL TerminateProcess(h, code) */
static void shim_TerminateProcess(void) {
    HANDLE h = (HANDLE)(uintptr_t)ARG(0);
    if (h == GetCurrentProcess() || GetProcessId(h) == GetCurrentProcessId())
        log_exit_caller("TerminateProcess", ARG(1));
    RET(TerminateProcess(h, ARG(1)), 2);
}

/* cdecl void exit(code) / _exit(code) (MSVCR90): logged, then the real CRT
 * call, which runs the CRT's atexit table as the original does. */
static void shim_exit(void) {
    typedef void (__cdecl *exit_t)(int);
    static exit_t real;
    log_exit_caller("exit", ARG(0));
    if (!real) real = (exit_t)GetProcAddress(GetModuleHandleA("MSVCR90.dll"), "exit");
    real ? real((int)ARG(0)) : ExitProcess(ARG(0));
}
static void shim__exit(void) {
    log_exit_caller("_exit", ARG(0));
    ExitProcess(ARG(0));
}

/* HRESULT D3DXGetShaderConstantTable(code, table): logged as size + FNV-1a
 * hash of the bytecode (same format as the Android boot log), then the real
 * d3dx9_42. Diagnostic for the lifted-d3dx fault on Android. */
static uint32_t shader_tokens(const uint32_t *code) {
    for (uint32_t i = 1; i < 65536;) {
        uint32_t t = code[i];
        if (t == 0x0000FFFFu) return i + 1;
        if ((t & 0xFFFFu) == 0xFFFEu) { i += 1 + (t >> 16); continue; }
        ++i;
    }
    return 0;
}
static void shim_D3DXGetShaderConstantTable(void) {
    typedef long (__stdcall *fn_t)(const void *, void **);
    static fn_t real;
    static volatile LONG count;
    if (!real) real = (fn_t)GetProcAddress(GetModuleHandleA("d3dx9_42.dll"), "D3DXGetShaderConstantTable");
    const uint32_t *code = (const uint32_t *)(uintptr_t)ARG(0);
    void **table = (void **)(uintptr_t)ARG(1);
    uint32_t tokens = code ? shader_tokens(code) : 0, h = 2166136261u;
    for (uint32_t i = 0; i < tokens * 4; i++) h = (h ^ ((const uint8_t *)code)[i]) * 16777619u;
    long r = real ? real(code, table) : (long)0x80004005;
    LONG n = InterlockedIncrement(&count);
    const char *dump = getenv("BLUR_SHADER_DUMP");   /* absolute directory */
    if (dump && n <= 8 && tokens) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\shader_%02ld_%08x.bin", dump, n, h);
        FILE *f = fopen(path, "wb");
        if (f) { fwrite(code, 4, tokens, f); fclose(f); }
    }
    if (n <= 40)
        NFS_LOG(BOOT, "SHADER #%ld ver %08x tokens %u fnv %08x -> %08lx table %08x", n, code ? code[0] : 0, tokens, h,
                (unsigned long)r, table ? (uint32_t)(uintptr_t)*table : 0);
    RET(r, 2);
}

/* ---- single-instance mutex, optional test tag ----
 * Blur refuses to start (WinMain returns 0) while a mutex "BlurMutex"
 * exists. A test process that hangs in kernel teardown keeps it alive until
 * the OS reaps it. BLUR_INSTANCE_TAG=<x> (test harness only, off by default)
 * makes this host use "BlurMutex.<x>" so later test runs are not blocked;
 * every other name, and the default behaviour, are untouched. */
static const char *instance_mutex_name(const char *name, char *buf, size_t n) {
    const char *tag = getenv("BLUR_INSTANCE_TAG");
    if (!name || !tag || !*tag || strcmp(name, "BlurMutex")) return name;
    snprintf(buf, n, "BlurMutex.%s", tag);
    return buf;
}

/* HANDLE CreateMutexA(sa, initial_owner, name) */
static void shim_CreateMutexA(void) {
    char buf[96];
    const char *name = instance_mutex_name((const char *)(uintptr_t)ARG(2), buf, sizeof buf);
    HANDLE h = CreateMutexA((LPSECURITY_ATTRIBUTES)(uintptr_t)ARG(0), ARG(1), name);
    DWORD err = GetLastError();
    if (name) NFS_LOG(BOOT, "CreateMutexA(\"%s\") -> %p%s", name, h, err == ERROR_ALREADY_EXISTS ? " (already exists)" : "");
    SetLastError(err);
    RET((uint32_t)(uintptr_t)h, 3);
}

/* HANDLE OpenMutexA(access, inherit, name) */
static void shim_OpenMutexA(void) {
    char buf[96];
    const char *name = instance_mutex_name((const char *)(uintptr_t)ARG(2), buf, sizeof buf);
    HANDLE h = OpenMutexA(ARG(0), ARG(1), name);
    DWORD err = GetLastError();
    if (name) NFS_LOG(BOOT, "OpenMutexA(\"%s\") -> %p", name, h);
    SetLastError(err);
    RET((uint32_t)(uintptr_t)h, 3);
}

/* ---- XInput: virtual pad 0 (runtime/common/blur_vpad.c) ----
 * Off by default: every call goes to the real xinput1_3. BLUR_PAD=<script>
 * (test harness) makes pad 0 virtual and scripted, so menus can be driven
 * without focus and without touching the user's keyboard or pad. */
typedef DWORD (WINAPI *xinput_fn)(DWORD, void *);
static xinput_fn real_xinput(int ord) {
    static HMODULE h;
    if (!h) h = LoadLibraryA("XINPUT1_3.dll");
    return h ? (xinput_fn)GetProcAddress(h, (LPCSTR)(uintptr_t)ord) : NULL;
}
static DWORD g_pad_t0;
static void pad_init(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *s = getenv("BLUR_PAD");
    if (s && *s) {
        int n = blur_vpad_script_load(s);
        g_pad_t0 = GetTickCount();
        NFS_LOG(WIN32, "BLUR_PAD: %d scripted steps on virtual pad 0%s", n, n < 0 ? " (syntax error)" : "");
    }
}

/* DWORD XInputGetState(index, XINPUT_STATE *) */
static void shim_XInputGetState(void) {
    pad_init();
    DWORD idx = ARG(0);
    uint8_t *st = (uint8_t *)(uintptr_t)ARG(1);
    if (idx == 0 && blur_vpad_enabled() && st) {
        blur_vpad_state s;
        blur_vpad_script_tick(GetTickCount() - g_pad_t0, nfs_d3d9_frames());
        uint32_t packet = blur_vpad_get(&s);
        static uint16_t s_last;
        if (s.buttons != s_last) {
            NFS_LOG(WIN32, "virtual pad 0: buttons %04X lt %u rt %u lx %d ly %d at %lu ms", s.buttons, s.lt, s.rt,
                    s.lx, s.ly, GetTickCount() - g_pad_t0);
            s_last = s.buttons;
        }
        memcpy(st, &packet, 4);
        memcpy(st + 4, &s.buttons, 2);
        st[6] = s.lt; st[7] = s.rt;
        memcpy(st + 8, &s.lx, 2); memcpy(st + 10, &s.ly, 2);
        memcpy(st + 12, &s.rx, 2); memcpy(st + 14, &s.ry, 2);
        RET(ERROR_SUCCESS, 2);
        return;
    }
    xinput_fn f = real_xinput(2);
    RET(f ? f(idx, st) : ERROR_DEVICE_NOT_CONNECTED, 2);
}

/* DWORD XInputSetState(index, XINPUT_VIBRATION *) */
static void shim_XInputSetState(void) {
    pad_init();
    DWORD idx = ARG(0);
    if (idx == 0 && blur_vpad_enabled()) { RET(ERROR_SUCCESS, 2); return; }
    xinput_fn f = real_xinput(3);
    RET(f ? f(idx, (void *)(uintptr_t)ARG(1)) : ERROR_DEVICE_NOT_CONNECTED, 2);
}

native32_shim_t g_blur_shims[] = {
    { "XINPUT1_3.dll#2", shim_XInputGetState, 0 },
    { "XINPUT1_3.dll#3", shim_XInputSetState, 0 },
    { "D3DXGetShaderConstantTable", shim_D3DXGetShaderConstantTable, 0 },
    { "CreateMutexA", shim_CreateMutexA, 0 },
    { "OpenMutexA", shim_OpenMutexA, 0 },
    { "exit", shim_exit, 0 },
    { "_exit", shim__exit, 0 },
    { "ExitProcess", shim_ExitProcess, 0 },
    { "TerminateProcess", shim_TerminateProcess, 0 },
    { "RaiseException", shim_RaiseException, 0 },
    { "longjmp", shim_longjmp, 0 },
    { "ReadFile", shim_ReadFile, 0 },
    { "CreateFileMappingA", shim_CreateFileMappingA, 0 },
    { "MapViewOfFile", shim_MapViewOfFile, 0 },
    { "CreateFileW", shim_CreateFileW, 0 },
    { "FindFirstFileW", shim_FindFirstFileW, 0 },
    { "CreateDirectoryW", shim_CreateDirectoryW, 0 },
    { "GetFileAttributesW", shim_GetFileAttributesW, 0 },
    { "SHGetSpecialFolderPathW", shim_SHGetSpecialFolderPathW, 0 },
};
int g_blur_nshims = sizeof g_blur_shims / sizeof g_blur_shims[0];
