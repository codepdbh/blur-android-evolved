/*
 * blur_widescreen.c - Blur's implementation of the shared nfs_widescreen.h
 * host interface (the NFS ports patch their games' HUD/FOV globals here).
 *
 * Blur renders natively at the device resolution it is given and its PC
 * build already supports 16:9 and 16:10 with Hor+ projection: the world
 * camera (0x00587CF0) and the 2D layer (0x00799710, 480 units tall) adapt to
 * any aspect. The menus are the exception: both of their 3D layers are laid
 * out to fill the width, so on displays wider than 16:9 (phones) the top bar
 * fell off the screen and the panels outgrew it.
 *
 *  - Layers drawn with the menu cameras (0x00797E20) use the default vertical
 *    field of view, the float 1.025 at 0x00E8C2A0; tan(1.025 / 2) = 9/16.
 *    Widening it by aspect / (16/9) makes them fit the height instead.
 *  - Layers attached to the world camera (0x00C35C70) are multiplied by the
 *    scale the menu scripts pass to the binding 0x00D60650, which is
 *    aspect / (16/9) itself; wider than 16:9 it is put back to 1.
 *  - Full-screen 2D veils (fades, the garage vignette, loading
 *    backgrounds, the wipe into a race) are quads fixed at ~857x482, a 16:9 screen plus a margin.
 *    Wider than that they left the sides uncovered, so they are stretched
 *    when a UI layer is about to be drawn (lifter hook at 0x00755370).
 *
 * At 16:9 and narrower nothing changes (the game letterboxes its menus).
 */
#include <math.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include "nfs_widescreen.h"
#include "nfs_runtime.h"
#include "recomp_types.h"

static float g_aspect;
static unsigned g_width = 1280, g_height = 720;

void nfs_widescreen_init(const char *game_root) { (void)game_root; }
void nfs_widescreen_set_display_aspect(float aspect) { g_aspect = aspect; }
#define MENU_FOV_VA     0x00E8C2A0u
#define MENU_FOV        1.025f
#define MENU_CAMERAS_VA 0x01166A30u   /* two of 0x168 bytes, scale at +0x164 */
static const float k_designed = 16.0f / 9.0f;

float blur_widescreen_menu_fov(float aspect) {
    if (!(aspect > k_designed)) return MENU_FOV;
    return 2.0f * atanf(tanf(MENU_FOV * 0.5f) * aspect / k_designed);
}

/* Lua: SetCameraScale(is 3D, camera, scale[, scale y]). */
void sub_00D60650(void);
static void menu_camera_scale(void) {
    sub_00D60650();
    if (!(g_aspect > k_designed)) return;
    for (uint32_t i = 0; i < 2; i++) {
        const uint32_t at = MENU_CAMERAS_VA + i * 0x168u + 0x164u;
        if (fabsf(MEMF(at) - g_aspect / k_designed) < 0.01f) MEMF(at) = 1.0f;
    }
}
/* UI manager: quad queue at +0xD4 (count +0xE0), 128 bytes each: x, y, z, w, h;
 * transform index +0x72, flags +0x74 with the anchor in bits 0-3 (1 and 4 are
 * centred in x, 6 hangs from the left). Transforms at +0x568: 3 axes and an
 * origin, 48 bytes. */
#define UI_LAYER_DRAW_VA 0x00755370u   /* thiscall(manager, layer) */
static void stretch_veils(uint32_t manager) {
    const float left = 320.0f - 240.0f * g_aspect;
    const uint32_t quads = MEM32(manager + 0xD4), count = MEM32(manager + 0xE0), transforms = MEM32(manager + 0x568);
    if (!quads || !transforms) return;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t q = quads + i * 128u;
        const float w = MEMF(q + 12);
        if (!(w > 853.0f && w < 862.0f)) continue;
        const uint32_t t = transforms + MEM16(q + 0x72) * 48u, anchor = MEM16(q + 0x74) & 15;
        if (fabsf(MEMF(t) - 1.0f) > 0.001f) continue;
        const float x = MEMF(q) + MEMF(t + 36), wide = w * g_aspect / k_designed;
        if (anchor == 1 || anchor == 4) {
            if (fabsf(x - w * 0.5f - left) < 1.0f) MEMF(q) += (wide - w) * 0.5f;
            else if (fabsf(x - 320.0f) > 1.0f) continue;
        } else if (fabsf(x - left) > 1.0f) continue;
        MEMF(q + 12) = wide;
    }
}
void recomp_hook(uint32_t va) {
    if (va == UI_LAYER_DRAW_VA && g_aspect > k_designed * 1.01f) stretch_veils(g_ecx);
}
nfs_override_fn blur_widescreen_lookup(uint32_t va) { return va == 0x00D60650u ? menu_camera_scale : 0; }

void nfs_widescreen_set_resolution(unsigned width, unsigned height) {
    g_width = width; g_height = height;
#ifdef _WIN32   /* validation host: the guest image sits at its own addresses, .rdata read-only */
    DWORD old;
    float *fov = (float *)(uintptr_t)MENU_FOV_VA;
    if (height && VirtualProtect(fov, sizeof *fov, PAGE_EXECUTE_READWRITE, &old)) {
        g_aspect = (float)width / (float)height;
        *fov = blur_widescreen_menu_fov(g_aspect);
        VirtualProtect(fov, sizeof *fov, old, &old);
    }
#endif
}
void nfs_frontend_cursor_units(int on) { (void)on; }
float nfs_widescreen_hud_pos_x(void) { return 320.0f; }
int nfs_widescreen_hud_entries(void) { return 0; }
void nfs_widescreen_set_minimap_offset(float dy) { (void)dy; }
/* Blur has its own fixed-step simulation and frame limiter; the host frame
 * pacer handles the presentation cap. */
void nfs_widescreen_set_frame_rate(unsigned fps) { (void)fps; }
void nfs_widescreen_apply_frame_rate(void) {}

/* Manual overrides: every entry must be justified by assembly. They are the
 * menu camera scale above and the CPUID stub the SecuROM-VM dispatcher writes
 * into its contexts at run time (runtime/common/blur_securom_vm.c). */
nfs_override_fn blur_securom_vm_lookup(uint32_t va);
nfs_override_fn nfs_override_lookup(uint32_t va) {
    nfs_override_fn fn = blur_widescreen_lookup(va);
    return fn ? fn : blur_securom_vm_lookup(va);
}
int nfs_override_count(void) { return 2; }
