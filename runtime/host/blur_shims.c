/*
 * blur_shims.c - Blur-specific import bodies for the Windows validation host.
 * They run inside the lifted model: arguments at g_esp+4.., the shim pops its
 * own stdcall arguments (cdecl shims pop only the return address).
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include "recomp_types.h"
#include "native32.h"
#include "nfs_runtime.h"
#include "nfs_log.h"

native32_shim_t g_blur_shims[] = {
    { 0, 0, 0 }
};
int g_blur_nshims = 0;
