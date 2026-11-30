/*
 * blur_shims.c - Blur-specific import bodies for the Windows validation host.
 * They run inside the lifted model: arguments at g_esp+4.., a stdcall shim
 * pops its arguments, a cdecl shim pops only the return address.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include "recomp_types.h"
#include "native32.h"
#include "nfs_runtime.h"
#include "nfs_log.h"

#define ARG(i) (*(uint32_t *)(uintptr_t)(g_esp + 4 + 4 * (i)))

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

native32_shim_t g_blur_shims[] = {
    { "RaiseException", shim_RaiseException, 0 },
    { "longjmp", shim_longjmp, 0 },
};
int g_blur_nshims = sizeof g_blur_shims / sizeof g_blur_shims[0];
