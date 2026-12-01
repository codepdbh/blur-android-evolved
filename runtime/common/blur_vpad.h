/*
 * blur_vpad.h - virtual XInput pad 0.
 *
 * One place where the state of a virtual Xbox 360 pad lives. The game reads
 * it through its XInputGetState import (pad 0) when the pad is enabled. On
 * Android the touch controls and physical gamepads write it; on the Windows
 * host a test script does (BLUR_PAD, see blur_vpad.c).
 */
#ifndef BLUR_VPAD_H
#define BLUR_VPAD_H
#include <stdint.h>

/* XINPUT_GAMEPAD button bits */
#define VPAD_UP     0x0001
#define VPAD_DOWN   0x0002
#define VPAD_LEFT   0x0004
#define VPAD_RIGHT  0x0008
#define VPAD_START  0x0010
#define VPAD_BACK   0x0020
#define VPAD_LS     0x0040
#define VPAD_RS     0x0080
#define VPAD_LB     0x0100
#define VPAD_RB     0x0200
#define VPAD_A      0x1000
#define VPAD_B      0x2000
#define VPAD_X      0x4000
#define VPAD_Y      0x8000

typedef struct {
    uint16_t buttons;
    uint8_t lt, rt;                 /* 0..255 */
    int16_t lx, ly, rx, ry;         /* -32768..32767 */
} blur_vpad_state;

/* 1 when pad 0 is virtual (then the real pad 0 is not read). */
int blur_vpad_enabled(void);
void blur_vpad_enable(int on);
/* Replace the whole state (thread-safe; bumps the packet number on change). */
void blur_vpad_set(const blur_vpad_state *s);
/* Current state and packet number. */
uint32_t blur_vpad_get(blur_vpad_state *out);
/* Host test script: advance to `ms` since start and presented frame `frame`
 * (no-op without a script). */
void blur_vpad_script_tick(uint32_t ms, uint32_t frame);
/* Parse BLUR_PAD (host) or an equivalent script string; enables the pad. */
int blur_vpad_script_load(const char *script);

#endif
