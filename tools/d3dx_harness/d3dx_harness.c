/*
 * d3dx_harness.c - run the LIFTED d3dx9_42 (recomp/gen_d3dx) next to the real
 * one on an x86 Windows host and compare what they say about a shader.
 *
 *   d3dx_harness <d3dx9_42.analysis.dll> <shader.bin> [...]
 *
 * The analysis copy is the player's d3dx9_42.dll relocated to 0x02200000
 * (scripts/prepare_module.py); it is mapped there through native32, its
 * imports bind to the real system DLLs, and its lifted DllMain runs. Then for
 * each shader: D3DXGetShaderConstantTable, GetDesc, and every constant's
 * GetConstant + GetConstantDesc, through the lifted code and through the
 * system d3dx9_42.dll, printed side by side. Diagnostic tool; built by
 * tools/d3dx_harness/build.cmd, nothing of the game is committed.
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native32.h"

recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }

/* A lifted path the harness cannot follow: say where, and stop. */
void recomp_unresolved(const char *kind, uint32_t va, uint32_t from) {
    printf("UNRESOLVED %s %08X from %08X\n", kind, va, from);
    fflush(stdout);
    exit(3);
}
void recomp_unimpl(uint32_t va, const char *what) {
    printf("UNIMPL %08X: %s (in %08X)\n", va, what, g_cur_func);
    fflush(stdout);
    exit(3);
}

#define D3DX_BASE 0x02200000u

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

/* One stdcall call into lifted code; returns eax. */
static uint32_t lifted(uint32_t va, int n, const uint32_t *args) {
    native32_call_guest(va, n, args);
    return g_eax;
}

static void hexdump(const char *tag, uint32_t addr, uint32_t n) {
    const uint32_t *w = (const uint32_t *)(uintptr_t)addr;
    printf("  %s %08X:", tag, addr);
    for (uint32_t i = 0; i < n / 4; i++) printf("%s%08X", i % 8 ? " " : "\n    ", w[i]);
    printf("\n");
}
static void dump_object(const char *who, uint32_t table) {
    char tag[32];
    snprintf(tag, sizeof tag, "%s object", who); hexdump(tag, table, 0x40);
    uint32_t arr = *(uint32_t *)(uintptr_t)(table + 0x18), cnt = *(uint32_t *)(uintptr_t)(table + 0x1c);
    if (arr && cnt < 64) { snprintf(tag, sizeof tag, "%s array", who); hexdump(tag, arr, cnt * 4); }
    if (arr && cnt) { snprintf(tag, sizeof tag, "%s entry0", who); hexdump(tag, *(uint32_t *)(uintptr_t)arr, 0x40); }
}
typedef struct { uint32_t name, regset, regindex, regcount, cls, type, rows, cols, elems, members, bytes, def; } cdesc_t;

static void dump_lifted(uint32_t getct, const uint32_t *code) {
    uint32_t table = 0;
    uint32_t a[4] = { (uint32_t)(uintptr_t)code, (uint32_t)(uintptr_t)&table };
    uint32_t hr = lifted(getct, 2, a);
    printf("  lifted: D3DXGetShaderConstantTable -> %08X table %08X\n", hr, table);
    if (hr || !table) return;
    uint32_t *vt = (uint32_t *)(uintptr_t)*(uint32_t *)(uintptr_t)table;
    dump_object("lifted", table);
    printf("  lifted: vtable %08X GetDesc %08X GetConstantDesc %08X GetConstant %08X\n",
           *(uint32_t *)(uintptr_t)table, vt[5], vt[6], vt[8]);
    uint32_t desc[3] = { 0 };
    a[0] = table; a[1] = (uint32_t)(uintptr_t)desc;
    hr = lifted(vt[5], 2, a);                                    /* GetDesc */
    printf("  lifted: GetDesc -> %08X creator \"%s\" version %08X constants %u\n", hr,
           desc[0] ? (const char *)(uintptr_t)desc[0] : "", desc[1], desc[2]);
    for (uint32_t i = 0; i < desc[2] && i < 64; i++) {
        a[0] = table; a[1] = 0; a[2] = i;
        uint32_t h = lifted(vt[8], 3, a);                        /* GetConstant(NULL, i) */
        cdesc_t cd; memset(&cd, 0, sizeof cd); uint32_t count = 1;
        a[0] = table; a[1] = h; a[2] = (uint32_t)(uintptr_t)&cd; a[3] = (uint32_t)(uintptr_t)&count;
        printf("  lifted: [%u] handle %08X ", i, h); fflush(stdout);
        hr = lifted(vt[6], 4, a);                                /* GetConstantDesc */
        printf("-> %08X \"%s\" set %u reg %u cnt %u class %u type %u %ux%u bytes %u\n", hr,
               cd.name ? (const char *)(uintptr_t)cd.name : "", cd.regset, cd.regindex, cd.regcount,
               cd.cls, cd.type, cd.rows, cd.cols, cd.bytes);
    }
}

typedef long (__stdcall *getct_t)(const void *, void **);
static void dump_native(getct_t getct, const uint32_t *code) {
    void *table = NULL;
    long hr = getct(code, &table);
    printf("  native: D3DXGetShaderConstantTable -> %08lX table %p\n", (unsigned long)hr, table);
    if (hr || !table) return;
    dump_object("native", (uint32_t)(uintptr_t)table);
    void **vt = *(void ***)table;
    uint32_t desc[3] = { 0 };
    hr = ((long (__stdcall *)(void *, void *))vt[5])(table, desc);
    printf("  native: GetDesc -> %08lX creator \"%s\" version %08X constants %u\n", (unsigned long)hr,
           desc[0] ? (const char *)(uintptr_t)desc[0] : "", desc[1], desc[2]);
    for (uint32_t i = 0; i < desc[2] && i < 64; i++) {
        void *h = ((void *(__stdcall *)(void *, void *, uint32_t))vt[8])(table, NULL, i);
        cdesc_t cd; memset(&cd, 0, sizeof cd); uint32_t count = 1;
        hr = ((long (__stdcall *)(void *, void *, void *, uint32_t *))vt[6])(table, h, &cd, &count);
        printf("  native: [%u] handle %p -> %08lX \"%s\" set %u reg %u cnt %u class %u type %u %ux%u bytes %u\n", i, h,
               (unsigned long)hr, cd.name ? (const char *)(uintptr_t)cd.name : "", cd.regset, cd.regindex,
               cd.regcount, cd.cls, cd.type, cd.rows, cd.cols, cd.bytes);
    }
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: d3dx_harness <d3dx9_42.analysis.dll> <shader.bin>...\n"); return 2; }
    native32_init();
    mach_enter();
    uint32_t span = native32_map(argv[1], D3DX_BASE);
    if (!span) { fprintf(stderr, "cannot map %s at %08X\n", argv[1], D3DX_BASE); return 2; }
    native32_bind(D3DX_BASE, NULL, 0);
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(uintptr_t)(D3DX_BASE + ((IMAGE_DOS_HEADER *)(uintptr_t)D3DX_BASE)->e_lfanew);
    uint32_t entry = D3DX_BASE + nt->OptionalHeader.AddressOfEntryPoint;
    uint32_t a[3] = { D3DX_BASE, 1, 0 };
    printf("lifted DllMain -> %u\n", lifted(entry, 3, a));
    uint32_t getct = export_va(D3DX_BASE, "D3DXGetShaderConstantTable");
    HMODULE real = LoadLibraryA("d3dx9_42.dll");
    getct_t rgetct = real ? (getct_t)GetProcAddress(real, "D3DXGetShaderConstantTable") : NULL;
    printf("lifted D3DXGetShaderConstantTable at %08X, native at %p\n", getct, (void *)rgetct);
    for (int f = 2; f < argc; f++) {
        FILE *fp = fopen(argv[f], "rb");
        if (!fp) { printf("cannot read %s\n", argv[f]); continue; }
        static uint32_t code[65536];
        size_t n = fread(code, 1, sizeof code, fp); fclose(fp);
        printf("== %s (%u bytes)\n", argv[f], (unsigned)n);
        if (rgetct) dump_native(rgetct, code);
        dump_lifted(getct, code);
    }
    mach_leave();
    return 0;
}
