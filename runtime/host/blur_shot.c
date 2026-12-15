/*
 * blur_shot.c - DIAGNOSTIC frame capture for the Windows validation host.
 *
 *   BLUR_SHOT_DIR=<absolute dir>  BLUR_SHOT_FRAMES=600,1200,...
 *
 * Just before the Present of each listed frame, the device's render target 0
 * is copied to system memory (GetRenderTargetData) and written as
 * <dir>/frame_<n>.bmp. Nothing is captured from the desktop, and nothing is
 * written into the game directory (the host chdirs there, so the directory
 * must be absolute). Off unless both variables are set.
 *
 * Chained in front of the D3D9 tracer's native32 hooks: the post hook learns
 * the device and its Present entry from the tracer's frame counter, the pre
 * hook captures before the next Present.
 *
 *   BLUR_SCREEN=<w>x<h>
 *
 * Reports that desktop mode to the game (EnumDisplaySettingsA and the first
 * D3D9 adapter mode), so phone aspect ratios can be checked on a PC. Every
 * distinct viewport the game sets is logged once.
 *
 *   BLUR_POKE=<hex va>:<float>[,...]
 *
 * Overwrites floats of the game once, at its first D3D9 call or after frame
 * BLUR_POKE_FRAME, to find out which one drives something on screen.
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native32.h"
#include "nfs_log.h"

uint32_t nfs_d3d9_frames(void);   /* d3d9_trace.c */

#define SHOT_MAX 32
static uint32_t g_shot[SHOT_MAX];
static int g_nshot;
static char g_dir[MAX_PATH];
static native32_pre_hook_t g_prev_pre;
static native32_post_hook_t g_prev_post;
static uint32_t g_present_fn, g_device, g_seen_frames;

/* ---- BLUR_SCREEN ---- */
static uint32_t g_screen_w, g_screen_h, g_enum_fn;

static int in_d3d9(uint32_t fn) {
    static uint32_t lo, hi;
    if (!lo) {
        HMODULE m = GetModuleHandleA("d3d9.dll");
        if (!m) return 0;
        const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)m;
        const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)((const char *)m + dos->e_lfanew);
        lo = (uint32_t)(uintptr_t)m; hi = lo + nt->OptionalHeader.SizeOfImage;
    }
    return fn - lo < hi - lo;
}

static void screen_post(uint32_t fn, const uint32_t *args) {
    if (!args) return;
    if (fn == g_enum_fn) {             /* EnumDisplaySettingsA(device, mode, DEVMODEA *) */
        DEVMODEA *dm = (DEVMODEA *)(uintptr_t)args[2];
        if (args[1] >= 0xFFFFFFFEu || args[1] == 0) { dm->dmPelsWidth = g_screen_w; dm->dmPelsHeight = g_screen_h; dm->dmBitsPerPel = 32; }
        return;
    }
    if (!in_d3d9(fn) || args[0] < 0x10000u) return;
    const uint32_t *vt = *(const uint32_t *const *)(uintptr_t)args[0];
    D3DDISPLAYMODE *mode = NULL;       /* IDirect3D9: adapter 0 in args[1] tells it from a device */
    if (fn == vt[7] && args[1] == 0 && args[3] == 0) mode = (D3DDISPLAYMODE *)(uintptr_t)args[4];
    else if (fn == vt[8] && args[1] == 0) mode = (D3DDISPLAYMODE *)(uintptr_t)args[2];
    if (mode) { mode->Width = g_screen_w; mode->Height = g_screen_h; }
}

static void apply_pokes(void) {
    const char *s = getenv("BLUR_POKE");
    uint32_t va; float value; int used;
    while (s && sscanf(s, "%x:%f%n", &va, &value, &used) == 2) {
        DWORD old;
        float *at = (float *)(uintptr_t)va;
        if (VirtualProtect(at, sizeof *at, PAGE_EXECUTE_READWRITE, &old)) {
            NFS_LOG(D3D9, "poke %08X: %g -> %g", va, *at, value);
            *at = value;
        } else NFS_LOG(D3D9, "poke %08X: not mapped", va);
        s += used;
        if (*s++ != ',') break;
    }
}

static void log_viewport(uint32_t fn, const uint32_t *args) {
    static D3DVIEWPORT9 seen[64];
    static int n;
    if (!g_device || !args || args[0] != g_device || fn != (*(uint32_t **)(uintptr_t)g_device)[47]) return;
    const D3DVIEWPORT9 *v = (const D3DVIEWPORT9 *)(uintptr_t)args[1];
    for (int i = 0; i < n; i++) if (!memcmp(&seen[i], v, 16)) return;
    if (n == 64) return;
    seen[n++] = *v;
    NFS_LOG(D3D9, "viewport %lux%lu at %lu,%lu (frame %u)", v->Width, v->Height, v->X, v->Y, nfs_d3d9_frames());
}

static int wanted(uint32_t frame) {
    for (int i = 0; i < g_nshot; i++) if (g_shot[i] == frame) return 1;
    return 0;
}

static void write_bmp(const char *path, const uint8_t *bits, int pitch, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    BITMAPFILEHEADER fh = { 0 };
    BITMAPINFOHEADER ih = { 0 };
    ih.biSize = sizeof ih; ih.biWidth = w; ih.biHeight = -h; ih.biPlanes = 1; ih.biBitCount = 32;
    ih.biCompression = BI_RGB; ih.biSizeImage = (DWORD)w * h * 4;
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + ih.biSizeImage;
    fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f);
    for (int y = 0; y < h; y++) fwrite(bits + (size_t)y * pitch, 4, (size_t)w, f);
    fclose(f);
}

static void capture(IDirect3DDevice9 *dev, uint32_t frame) {
    IDirect3DSurface9 *rt = NULL, *sys = NULL;
    D3DSURFACE_DESC d;
    HRESULT hr = IDirect3DDevice9_GetRenderTarget(dev, 0, &rt);
    if (FAILED(hr)) { NFS_LOG(D3D9, "shot frame %u: GetRenderTarget %08lX", frame, hr); return; }
    IDirect3DSurface9_GetDesc(rt, &d);
    if (d.Format != D3DFMT_X8R8G8B8 && d.Format != D3DFMT_A8R8G8B8) {
        NFS_LOG(D3D9, "shot frame %u: render target format %u not captured", frame, d.Format);
        IDirect3DSurface9_Release(rt);
        return;
    }
    hr = IDirect3DDevice9_CreateOffscreenPlainSurface(dev, d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, NULL);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_GetRenderTargetData(dev, rt, sys);
    if (SUCCEEDED(hr)) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) {
            char path[MAX_PATH + 32];
            snprintf(path, sizeof path, "%s\\frame_%05u.bmp", g_dir, frame);
            write_bmp(path, (const uint8_t *)lr.pBits, lr.Pitch, (int)d.Width, (int)d.Height);
            IDirect3DSurface9_UnlockRect(sys);
            NFS_LOG(D3D9, "shot frame %u: %ux%u -> %s", frame, d.Width, d.Height, path);
        }
    } else {
        NFS_LOG(D3D9, "shot frame %u: copy failed %08lX", frame, hr);
    }
    if (sys) IDirect3DSurface9_Release(sys);
    IDirect3DSurface9_Release(rt);
}

static void shot_pre(uint32_t fn, uint32_t *args) {
    static int poked;
    if (!poked && in_d3d9(fn)) {
        const char *frame = getenv("BLUR_POKE_FRAME");
        if (!frame || nfs_d3d9_frames() >= strtoul(frame, NULL, 10)) { poked = 1; apply_pokes(); }
    }
    log_viewport(fn, args);
    if (g_present_fn && fn == g_present_fn && args && args[0] == g_device) {
        uint32_t next = nfs_d3d9_frames() + 1;
        if (wanted(next)) capture((IDirect3DDevice9 *)(uintptr_t)g_device, next);
    }
    if (g_prev_pre) g_prev_pre(fn, args);
}

static void shot_post(uint32_t fn, const uint32_t *args, uint32_t ret) {
    if (g_prev_post) g_prev_post(fn, args, ret);
    if (g_screen_w) screen_post(fn, args);
    uint32_t n = nfs_d3d9_frames();
    if (n != g_seen_frames) {          /* that call was Present */
        g_seen_frames = n;
        if (!g_present_fn && args) { g_present_fn = fn; g_device = args[0]; }
    }
}

void blur_shot_init(void) {
    const char *dir = getenv("BLUR_SHOT_DIR"), *frames = getenv("BLUR_SHOT_FRAMES");
    if (!dir || !*dir || !frames || !*frames) return;
    if (!(dir[0] && dir[1] == ':') && !(dir[0] == '\\' && dir[1] == '\\')) {
        NFS_LOG(D3D9, "BLUR_SHOT_DIR must be absolute (the host runs inside the game directory): %s", dir);
        return;
    }
    snprintf(g_dir, sizeof g_dir, "%s", dir);
    CreateDirectoryA(g_dir, NULL);
    for (const char *s = frames; *s && g_nshot < SHOT_MAX;) {
        char *end;
        unsigned long v = strtoul(s, &end, 10);
        if (end == s) break;
        g_shot[g_nshot++] = (uint32_t)v;
        s = *end == ',' ? end + 1 : end;
    }
    const char *screen = getenv("BLUR_SCREEN");
    if (screen && sscanf(screen, "%ux%u", &g_screen_w, &g_screen_h) == 2)
        g_enum_fn = (uint32_t)(uintptr_t)GetProcAddress(GetModuleHandleA("user32.dll"), "EnumDisplaySettingsA");
    else g_screen_w = 0;
    g_prev_pre = native32_pre_hook; native32_pre_hook = shot_pre;
    g_prev_post = native32_post_hook; native32_post_hook = shot_post;
    NFS_LOG(D3D9, "frame capture: %d frames into %s", g_nshot, g_dir);
}
