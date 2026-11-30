/*
 * blur_widescreen.c - Blur's implementation of the shared nfs_widescreen.h
 * host interface (the NFS ports patch their games' HUD/FOV globals here).
 *
 * Blur renders natively at the device resolution it is given and its PC
 * build already supports 16:9 and 16:10 with Hor+ projection, so no memory
 * patch is applied yet. Ultrawide HUD/FOV corrections are to be derived from
 * Blur.exe itself (never from leaked source) and added here with evidence.
 */
#include "nfs_widescreen.h"
#include "nfs_runtime.h"

static float g_aspect;
static unsigned g_width = 1280, g_height = 720;

void nfs_widescreen_init(const char *game_root) { (void)game_root; }
void nfs_widescreen_set_display_aspect(float aspect) { g_aspect = aspect; }
void nfs_widescreen_set_resolution(unsigned width, unsigned height) { g_width = width; g_height = height; }
void nfs_frontend_cursor_units(int on) { (void)on; }
float nfs_widescreen_hud_pos_x(void) { return 320.0f; }
int nfs_widescreen_hud_entries(void) { return 0; }
void nfs_widescreen_set_minimap_offset(float dy) { (void)dy; }
/* Blur has its own fixed-step simulation and frame limiter; the host frame
 * pacer handles the presentation cap. */
void nfs_widescreen_set_frame_rate(unsigned fps) { (void)fps; }
void nfs_widescreen_apply_frame_rate(void) {}

/* Manual overrides: every entry must be justified by assembly. The only one
 * so far is the CPUID stub the SecuROM-VM dispatcher writes into its
 * contexts at run time (runtime/common/blur_securom_vm.c). */
nfs_override_fn blur_securom_vm_lookup(uint32_t va);
nfs_override_fn nfs_override_lookup(uint32_t va) { return blur_securom_vm_lookup(va); }
int nfs_override_count(void) { return 1; }
