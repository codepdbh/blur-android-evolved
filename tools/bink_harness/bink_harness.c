/*
 * bink_harness.c - decode the same Bink movie with the LIFTED binkw32
 * (recomp/gen_bink) and with the player's own binkw32.dll on an x86 Windows
 * host, frame by frame, and compare the decoded planes.
 *
 *   bink_harness <binkw32.analysis.dll> <binkw32.dll> <movie.bik> [frames]
 *
 * Both run the frame-buffer API the game uses: BinkOpen with the "no frame
 * buffers" flag, BinkGetFrameBuffersInfo, buffers allocated here,
 * BinkRegisterFrameBuffers, then BinkDoFrame / BinkNextFrame. The info
 * structure is compared as raw bytes; its plane pointers and pitches are read
 * from the documented layout (six DWORDs, then two sets of four planes of
 * {Allocate, Buffer, BufferPitch}). Diagnostic tool only; nothing of the
 * game is committed.
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native32.h"

recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }
void recomp_unresolved(const char *kind, uint32_t va, uint32_t from) {
    printf("UNRESOLVED %s %08X from %08X\n", kind, va, from); fflush(stdout); exit(3);
}
void recomp_unimpl(uint32_t va, const char *what) {
    printf("UNIMPL %08X: %s (in %08X)\n", va, what, g_cur_func); fflush(stdout); exit(3);
}

#define BINK_BASE 0x02400000u
#define BINKNOFRAMEBUFFERS 0x00000400u   /* the game supplies the frame buffers */
#define INFO_BYTES 128                    /* 6 DWORDs + 2 x 4 planes x 3 DWORDs = 120 */

static uint32_t export_va(uint32_t base, const char *name) {
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(uintptr_t)(base + ((IMAGE_DOS_HEADER *)(uintptr_t)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    IMAGE_EXPORT_DIRECTORY *e = (IMAGE_EXPORT_DIRECTORY *)(uintptr_t)(base + d.VirtualAddress);
    uint32_t *names = (uint32_t *)(uintptr_t)(base + e->AddressOfNames);
    uint16_t *ords = (uint16_t *)(uintptr_t)(base + e->AddressOfNameOrdinals);
    uint32_t *funcs = (uint32_t *)(uintptr_t)(base + e->AddressOfFunctions);
    for (uint32_t i = 0; i < e->NumberOfNames; i++)
        if (!strcmp((const char *)(uintptr_t)(base + names[i]), name)) return base + funcs[ords[i]];
    return 0;
}
static uint32_t lifted(uint32_t va, int n, const uint32_t *args) { native32_call_guest(va, n, args); return g_eax; }

typedef struct {
    uint32_t (__stdcall *open)(const char *, uint32_t);
    void (__stdcall *getinfo)(uint32_t, void *);
    void (__stdcall *reg)(uint32_t, void *);
    int (__stdcall *doframe)(uint32_t);
    void (__stdcall *next)(uint32_t);
    void (__stdcall *close)(uint32_t);
} api_t;

typedef struct { uint32_t open, getinfo, reg, doframe, next, close; } lapi_t;

static uint32_t fnv(const uint8_t *p, uint32_t w, uint32_t h, uint32_t pitch) {
    uint32_t x = 2166136261u;
    for (uint32_t r = 0; r < h; r++) for (uint32_t c = 0; c < w; c++) x = (x ^ p[r * pitch + c]) * 16777619u;
    return x;
}

/* Fill the plane pointers of a frame-buffer info block with buffers we own. */
static void allocate_planes(uint32_t *info) {
    uint32_t yw = info[1], yh = info[2], cw = info[3], ch = info[4];
    for (int set = 0; set < 2; set++)
        for (int plane = 0; plane < 4; plane++) {
            uint32_t *p = info + 6 + set * 12 + plane * 3;      /* {Allocate, Buffer, BufferPitch} */
            uint32_t w = plane == 0 || plane == 3 ? yw : cw, h = plane == 0 || plane == 3 ? yh : ch;
            if (!p[0] || !w || !h) { p[1] = 0; continue; }
            p[1] = (uint32_t)(uintptr_t)VirtualAlloc(NULL, w * h + 64, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            p[2] = w;
        }
}
/* Spread of a plane (min/max byte): a chroma plane stuck at 128 means a grey movie. */
static void plane_range(const uint32_t *info, int frame_set, int plane, int *lo, int *hi) {
    const uint32_t *p = info + 6 + frame_set * 12 + plane * 3;
    uint32_t w = plane == 0 ? info[1] : info[3], h = plane == 0 ? info[2] : info[4];
    *lo = 255; *hi = 0;
    if (!p[1]) { *lo = *hi = -1; return; }
    for (uint32_t r = 0; r < h; r++) for (uint32_t c = 0; c < w; c++) {
        int v = ((const uint8_t *)(uintptr_t)p[1])[r * p[2] + c];
        if (v < *lo) *lo = v;
        if (v > *hi) *hi = v;
    }
}
/* BINK_DUMP=<frame>: write that native frame as a BT.601 RGB PPM (bink_frame.ppm). */
static void dump_frame(const uint32_t *info, int frame_set) {
    const uint32_t *y = info + 6 + frame_set * 12, *u = y + 3, *v = y + 6;
    uint32_t w = info[1], h = info[2];
    FILE *f = fopen("bink_frame.ppm", "wb");
    if (!f) return;
    fprintf(f, "P6 %u %u 255 ", w, h);
    for (uint32_t r = 0; r < h; r++) for (uint32_t c = 0; c < w; c++) {
        double Y = ((const uint8_t *)(uintptr_t)y[1])[r * y[2] + c] - 16.0;
        double Cr = ((const uint8_t *)(uintptr_t)u[1])[(r / 2) * u[2] + c / 2] - 128.0;
        double Cb = ((const uint8_t *)(uintptr_t)v[1])[(r / 2) * v[2] + c / 2] - 128.0;
        double rgb[3] = { 1.164 * Y + 1.596 * Cr, 1.164 * Y - 0.813 * Cr - 0.391 * Cb, 1.164 * Y + 2.018 * Cb };
        for (int k = 0; k < 3; k++) fputc(rgb[k] < 0 ? 0 : rgb[k] > 255 ? 255 : (int)rgb[k], f);
    }
    fclose(f);
}
static void plane_hashes(const uint32_t *info, int frame_set, uint32_t out[3]) {
    for (int plane = 0; plane < 3; plane++) {
        const uint32_t *p = info + 6 + frame_set * 12 + plane * 3;
        uint32_t w = plane == 0 ? info[1] : info[3], h = plane == 0 ? info[2] : info[4];
        out[plane] = p[1] ? fnv((const uint8_t *)(uintptr_t)p[1], w, h, p[2]) : 0;
    }
}

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: bink_harness <binkw32.analysis.dll> <binkw32.dll> <movie.bik> [frames]\n"); return 2; }
    int frames = argc > 4 ? atoi(argv[4]) : 30;
    setvbuf(stdout, NULL, _IONBF, 0);
    native32_init();
    mach_enter();
    if (!native32_map(argv[1], BINK_BASE)) { fprintf(stderr, "cannot map %s\n", argv[1]); return 2; }
    native32_bind(BINK_BASE, NULL, 0);
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(uintptr_t)(BINK_BASE + ((IMAGE_DOS_HEADER *)(uintptr_t)BINK_BASE)->e_lfanew);
    uint32_t a[4] = { BINK_BASE, 1, 0 };
    printf("lifted DllMain -> %u\n", lifted(BINK_BASE + nt->OptionalHeader.AddressOfEntryPoint, 3, a));
    lapi_t L = { export_va(BINK_BASE, "_BinkOpen@8"), export_va(BINK_BASE, "_BinkGetFrameBuffersInfo@8"),
                 export_va(BINK_BASE, "_BinkRegisterFrameBuffers@8"), export_va(BINK_BASE, "_BinkDoFrame@4"),
                 export_va(BINK_BASE, "_BinkNextFrame@4"), export_va(BINK_BASE, "_BinkClose@4") };
    HMODULE real = LoadLibraryA(argv[2]);
    if (!real) { fprintf(stderr, "cannot load %s (%lu)\n", argv[2], GetLastError()); return 2; }
    api_t N = { (void *)GetProcAddress(real, "_BinkOpen@8"), (void *)GetProcAddress(real, "_BinkGetFrameBuffersInfo@8"),
                (void *)GetProcAddress(real, "_BinkRegisterFrameBuffers@8"), (void *)GetProcAddress(real, "_BinkDoFrame@4"),
                (void *)GetProcAddress(real, "_BinkNextFrame@4"), (void *)GetProcAddress(real, "_BinkClose@4") };

    uint32_t nb = N.open(argv[3], BINKNOFRAMEBUFFERS);
    a[0] = (uint32_t)(uintptr_t)argv[3]; a[1] = BINKNOFRAMEBUFFERS;
    uint32_t lb = lifted(L.open, 2, a);
    printf("BinkOpen native %08X lifted %08X\n", nb, lb);
    if (!nb || !lb) return 3;
    printf("HBINK header native: %u x %u, %u frames | lifted: %u x %u, %u frames\n",
           ((uint32_t *)(uintptr_t)nb)[0], ((uint32_t *)(uintptr_t)nb)[1], ((uint32_t *)(uintptr_t)nb)[2],
           ((uint32_t *)(uintptr_t)lb)[0], ((uint32_t *)(uintptr_t)lb)[1], ((uint32_t *)(uintptr_t)lb)[2]);

    static uint32_t ninfo[INFO_BYTES / 4], linfo[INFO_BYTES / 4];
    N.getinfo(nb, ninfo);
    a[0] = lb; a[1] = (uint32_t)(uintptr_t)linfo; lifted(L.getinfo, 2, a);
    printf("FrameBuffersInfo native: total %d Y %ux%u C %ux%u alloc Y%u cR%u cB%u A%u\n", (int)ninfo[0], ninfo[1], ninfo[2],
           ninfo[3], ninfo[4], ninfo[6], ninfo[9], ninfo[12], ninfo[15]);
    printf("FrameBuffersInfo lifted: total %d Y %ux%u C %ux%u alloc Y%u cR%u cB%u A%u\n", (int)linfo[0], linfo[1], linfo[2],
           linfo[3], linfo[4], linfo[6], linfo[9], linfo[12], linfo[15]);
    allocate_planes(ninfo); allocate_planes(linfo);
    N.reg(nb, ninfo);
    a[0] = lb; a[1] = (uint32_t)(uintptr_t)linfo; lifted(L.reg, 2, a);

    int mismatches = 0;
    for (int f = 0; f < frames; f++) {
        N.doframe(nb);
        a[0] = lb; lifted(L.doframe, 1, a);
        uint32_t nh[3], lh[3];
        int nset = (int)((uint32_t *)ninfo)[5], lset = (int)((uint32_t *)linfo)[5];
        plane_hashes(ninfo, nset & 1, nh); plane_hashes(linfo, lset & 1, lh);
        int same = !memcmp(nh, lh, sizeof nh);
        if (!same) mismatches++;
        printf("frame %3d  native set %d Y %08X cR %08X cB %08X | lifted set %d Y %08X cR %08X cB %08X %s\n",
               f, nset, nh[0], nh[1], nh[2], lset, lh[0], lh[1], lh[2], same ? "ok" : "DIFF");
        if (getenv("BINK_DUMP") && atoi(getenv("BINK_DUMP")) == f) dump_frame(ninfo, nset & 1);
        int rlo, rhi, blo, bhi;
        plane_range(ninfo, nset & 1, 1, &rlo, &rhi); plane_range(ninfo, nset & 1, 2, &blo, &bhi);
        printf("           native chroma range cR %d..%d cB %d..%d\n", rlo, rhi, blo, bhi);
        N.next(nb);
        a[0] = lb; lifted(L.next, 1, a);
    }
    printf("%d of %d frames differ\n", mismatches, frames);
    N.close(nb);
    a[0] = lb; lifted(L.close, 1, a);
    mach_leave();
    return mismatches ? 1 : 0;
}
