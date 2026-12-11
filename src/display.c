/* SPDX-License-Identifier: MPL-2.0 AND MIT */
/* Derived from psprecomp, Copyright (c) 2026 sp00nznet, under the MIT licence in
 * LICENSE-psprecomp. */
/* psprecomp — sceDisplay.
 *
 * The PSP's display is a framebuffer address plus a pixel format, scanned out
 * at ~59.94 Hz. There is no blitting and no compositing: a game writes pixels
 * (usually via the GE) and tells sceDisplay where they are.
 *
 * That makes this small but pivotal — it is the first point in bring-up where
 * a recompiled game produces something you can *look at*. psp_display_capture()
 * exists for exactly that: dump whatever the game currently considers the
 * front buffer, and compare it against the same frame from an emulator.
 */

#include "psprecomp/ge.h"
#include "psprecomp/mem.h"
#include "psprecomp/render.h"
#include "atomic64.h"

#include <stdio.h>
#include <string.h>

#define PSP_SCREEN_W 480
#define PSP_SCREEN_H 272

/* Pixel formats, as passed to sceDisplaySetFrameBuf. */
#define PSP_DISPLAY_PIXEL_FORMAT_565  0
#define PSP_DISPLAY_PIXEL_FORMAT_5551 1
#define PSP_DISPLAY_PIXEL_FORMAT_4444 2
#define PSP_DISPLAY_PIXEL_FORMAT_8888 3

/* The front buffer as one word, so a window's thread reading it never pairs one
 * call's address with another's stride or format: addr | stride << 32 | format << 48.
 * The stride is in pixels, usually 512. */
static volatile uint64_t g_fb;
static uint32_t g_mode, g_mode_w, g_mode_h;
static volatile uint64_t g_vblank_count;

static uint64_t fb_pack(uint32_t addr, uint32_t stride, uint32_t fmt) {
    return addr | (uint64_t)(stride & 0xFFFF) << 32 | (uint64_t)(fmt & 0xFF) << 48;
}

/* The host's side (ge.h), here for display.c's vblank wait and ge.c's
 * callbacks. */
psp_gfx_host psp_gfx_host_now;

void psp_gfx_init(const psp_gfx_host *host) {
    if (host) psp_gfx_host_now = *host;
    else memset(&psp_gfx_host_now, 0, sizeof psp_gfx_host_now);
    psp_ge_reset();
    psp_display_reset();
}

void psp_ctrl_set(uint32_t buttons, uint8_t ax, uint8_t ay) {
    if (psp_gfx_host_now.ctrl) psp_gfx_host_now.ctrl(psp_gfx_host_now.user, buttons, ax, ay);
}

void psp_display_reset(void) {
    a64_store(&g_fb, fb_pack(0, 512, PSP_DISPLAY_PIXEL_FORMAT_8888));
    g_mode = 0;
    g_mode_w = PSP_SCREEN_W;
    g_mode_h = PSP_SCREEN_H;
    a64_store(&g_vblank_count, 0);
}

uint64_t psp_display_vblanks(void) { return a64_load(&g_vblank_count); }
uint32_t psp_display_framebuffer(void) { return (uint32_t)a64_load(&g_fb); }

/* Write the current framebuffer as a binary PPM. Returns 0 on success, -1 if
 * no framebuffer has been set yet (which is itself worth knowing during
 * bring-up: the game never got as far as showing anything). */
int psp_display_capture(const char *path) {
    static uint32_t px[PSP_SCREEN_W * PSP_SCREEN_H];
    if (psp_display_read(px) != 0) return -1;

    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f, "P6\n%d %d\n255\n", PSP_SCREEN_W, PSP_SCREEN_H);
    for (int i = 0; i < PSP_SCREEN_W * PSP_SCREEN_H; i++) {
        const uint32_t c = px[i];
        uint8_t rgb[3] = { (uint8_t)c, (uint8_t)(c >> 8), (uint8_t)(c >> 16) };
        fwrite(rgb, 1, 3, f);            /* PPM is RGB; alpha is dropped */
    }
    fclose(f);
    return 0;
}

/* The front buffer, converted, for a window or a capture. Read while the game
 * runs: a frame being drawn into the *back* buffer is never seen, which is the
 * point of the game double-buffering. */
int psp_display_read(uint32_t *out) {
    const uint64_t fb = a64_load(&g_fb);
    const uint32_t addr = (uint32_t)fb, stride = (uint32_t)(fb >> 32) & 0xFFFF, fmt = (uint32_t)(fb >> 48) & 0xFF;
    if (!addr) return -1;
    const int bpp = (fmt == PSP_DISPLAY_PIXEL_FORMAT_8888) ? 4 : 2;
    psp_mem_vram_quiet(+1);              /* scanout, not the game's CPU */
    for (int y = 0; y < PSP_SCREEN_H; y++) {
        for (int x = 0; x < PSP_SCREEN_W; x++) {
            uint32_t at = addr + (uint32_t)(y * (int)stride + x) * (uint32_t)bpp;
            uint32_t px = (bpp == 4) ? psp_read32(at) : psp_read16(at);
            out[y * PSP_SCREEN_W + x] = psp_color_expand(px, (int)fmt);
        }
    }
    psp_mem_vram_quiet(-1);
    return 0;
}

/* ---- the calls ----------------------------------------------------------- */

uint32_t psp_display_set_mode(uint32_t mode, uint32_t width, uint32_t height) {
    g_mode   = mode;
    g_mode_w = width;
    g_mode_h = height;
    return 0;
}

uint32_t psp_display_set_frame_buf(uint32_t addr, uint32_t width, uint32_t fmt, uint32_t sync) {
    (void)sync;
    if (!width) width = 512;
    a64_store(&g_fb, fb_pack(addr, width, fmt));
    psp_ge_vram_flip(addr, width, fmt);
    psp_render_current()->present(addr, width, (int)fmt);
    return 0;
}

/* There is no scanout, so a vblank wait does not wait for one: the host
 * decides what passing a vblank means (pacing, other guest threads) and the
 * counter moves by what it reports. A game's main loop is usually
 * `render(); WaitVblank();`, which makes this counter the frame number -- the
 * most useful single number during bring-up, because it tells whether the
 * game is looping or stuck. */
uint32_t psp_display_wait_vblank(void) {
    a64_add(&g_vblank_count, psp_gfx_host_now.wait_vblank ? psp_gfx_host_now.wait_vblank(psp_gfx_host_now.user) : 1);
    return 0;
}
