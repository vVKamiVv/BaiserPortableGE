/* SPDX-License-Identifier: MPL-2.0 */
/* BaiserPortableGE -- the PSP's graphics calls, for any recomp runtime.
 *
 * The GE (display lists, state, vertices, the software rasterizer behind
 * render.h) and sceDisplay, lifted out of psprecomp with no CPU, thread or
 * NID table of their own. A host runtime does three things:
 *
 *   1. Points psp_mem at its own RAM, VRAM and scratchpad (mem.h), or lets
 *      psp_mem_init() allocate them.
 *   2. Fills a psp_gfx_host with what only it can do -- run game code at an
 *      address, wait for a vblank, take input -- and passes it to
 *      psp_gfx_init().
 *   3. Forwards each sceGe and sceDisplay import its HLE dispatch receives to
 *      the function of the same name below, with the call's $a0-$a3, and puts
 *      the result in $v0.
 *
 * A render backend (render.h: psp_render_use) such as BaiserPortableRenderer
 * then draws the primitives; without one, the software rasterizer draws them
 * into VRAM.
 */
#ifndef PSPRECOMP_GE_H
#define PSPRECOMP_GE_H

#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What the library asks of the host. Every member may be NULL. */
typedef struct {
    /* Runs the game function at `func` with $a0-$a2 set to a0-a2 and returns
     * when it does, leaving the caller's registers as they were: how the GE's
     * signal and finish callbacks (sceGeSetCallback) reach game code. NULL:
     * the callbacks are counted and dropped. */
    void (*call)(void *user, uint32_t func, uint32_t a0, uint32_t a1, uint32_t a2);

    /* sceDisplayWaitVblank*: let the vblank pass (pace the frame, run other
     * guest threads) and return how many passed, usually 1. NULL counts one. */
    unsigned (*wait_vblank)(void *user);

    /* Input from a window that reads it, such as BaiserPortableRenderer's
     * (psp_ctrl_set): PSP_CTRL_* buttons and the analog stick, 128 centred.
     * Called on the window's thread. */
    void (*ctrl)(void *user, uint32_t buttons, uint8_t ax, uint8_t ay);

    void *user;     /* passed back to each of the above */
} psp_gfx_host;

/* Copies `host` (NULL: none) and resets the GE and the display. Call after
 * psp_mem points at the host's memory and before the game's first sceGe
 * call, and before starting a window thread that calls psp_ctrl_set. */
void psp_gfx_init(const psp_gfx_host *host);

/* Input for the game, as BaiserPortableRenderer's window reports it: goes to
 * the host's ctrl. */
void psp_ctrl_set(uint32_t buttons, uint8_t ax, uint8_t ay);

/* ---- sceGe_user ------------------------------------------------------------
 * Each returns what the call returns in $v0. A list runs to its END, FINISH
 * or stall address before the call returns, so the syncs report it done. */
uint32_t psp_ge_list_enqueue(uint32_t list, uint32_t stall, int32_t cbid, uint32_t arg);       /* 0xAB49E76A */
uint32_t psp_ge_list_enqueue_head(uint32_t list, uint32_t stall, int32_t cbid, uint32_t arg);  /* 0x1C0D95A6 */
uint32_t psp_ge_list_update_stall_addr(uint32_t id, uint32_t stall);                           /* 0xE0D68148 */
uint32_t psp_ge_list_sync(uint32_t id, uint32_t mode);                                         /* 0x03444EB4 */
uint32_t psp_ge_draw_sync(uint32_t mode);                                                      /* 0xB287BD61 */
uint32_t psp_ge_break(uint32_t mode, uint32_t param);                                          /* 0xB448EC0D */
uint32_t psp_ge_continue(void);                                                                /* 0x4C06E472 */
/* `data`: a PspGeCallbackData in guest memory (signal func, arg, finish func, arg). */
uint32_t psp_ge_set_callback(uint32_t data);                                                   /* 0xA4FC06A4 */
uint32_t psp_ge_unset_callback(uint32_t id);                                                   /* 0x05DB22CE */
uint32_t psp_ge_edram_get_addr(void);                                                          /* 0xE47E40E4 */
uint32_t psp_ge_edram_get_size(void);                                                          /* 0x1F6752AD */

/* Runs the signal and finish callbacks the lists raised since the last call,
 * through the host's call. On the PSP they are interrupts: call this where the
 * host delivers interrupts, or, with none, after each sceGe call returns. A
 * call made from inside a callback returns at once; the outer one runs what
 * the callback raised. */
void psp_ge_callbacks(void);

/* ---- sceDisplay ------------------------------------------------------------ */
uint32_t psp_display_set_mode(uint32_t mode, uint32_t width, uint32_t height);                 /* 0x0E20F177 */
/* Shows the framebuffer at `addr` (`width` pixels a row, format 0-3): the
 * render backend presents it. */
uint32_t psp_display_set_frame_buf(uint32_t addr, uint32_t width, uint32_t fmt, uint32_t sync); /* 0x289D82FE */
/* sceDisplayWaitVblank, WaitVblankStart and their CB forms (0x36CDFADE,
 * 0x984C27E7, 0x46F186C3, 0x8EB9EC49). */
uint32_t psp_display_wait_vblank(void);

/* The front buffer as 480x272 pixels of 0xAABBGGRR; -1 before the game has
 * set a framebuffer. */
int      psp_display_read(uint32_t *out);
/* The front buffer as a binary PPM; -1 if none is set or the file fails. */
int      psp_display_capture(const char *path);
uint64_t psp_display_vblanks(void);
uint32_t psp_display_framebuffer(void);
void     psp_display_reset(void);

/* ---- state and statistics -------------------------------------------------- */
void     psp_ge_reset(void);
void     psp_ge_dump_stats(FILE *out);   /* what the game asked for, undecoded commands included */
void     psp_ge_vram_flip(uint32_t addr, uint32_t width, uint32_t fmt);   /* PSPRECOMP_VRAM_LOG */
uint64_t psp_ge_command_count(void);
uint64_t psp_ge_vertex_count(void);
uint64_t psp_ge_pixels(void);
extern uint64_t psp_ge_cycles;   /* the GE's work in CPU cycles at 222 MHz, for PSP-speed timing */
/* Nonzero: log GE commands and primitives to stderr, as PSPRECOMP_TRACE_GE
 * does for one vblank, for as long as the host keeps it set. */
extern int psp_ge_trace_now;

#ifdef __cplusplus
}
#endif

#endif
