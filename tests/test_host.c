/* SPDX-License-Identifier: MPL-2.0 */
/* The host interface: a fake runtime that keeps its own memory, as a recomp
 * runtime does (a std::vector each, say), hands it to the library, and drives
 * a display list through the plain sceGe and sceDisplay entry points.
 *
 * Every guest write here goes straight into the host's own buffers, not
 * through psp_write*, so the test also shows the library reading the host's
 * memory rather than a copy of its own. */

#include "psprecomp/ge.h"
#include "psprecomp/mem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        if (!(cond)) {                                                      \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                     \
            printf(__VA_ARGS__);                                            \
            printf("\n");                                                   \
            failures++;                                                     \
        }                                                                   \
    } while (0)

#define FB     0x04000000u
#define LIST   0x08800000u
#define VERTS  0x08810000u
#define CBDATA 0x08820000u
#define LIST2  0x08801000u
#define LIST3  0x08802000u
#define GAME_CB 0x08900000u     /* where the game's callback would be */
#define GAME_SIG 0x08900100u    /* and its signal callback */
#define STRIDE 512

/* ---- the fake host ---------------------------------------------------------- */

static struct {
    uint8_t *ram, *vram, *scratch;
    int calls;
    uint32_t func, a0, a1, a2;
    int vblank_waits;
    uint32_t buttons;
    uint8_t ax, ay;
    int user_ok;
    int reenter, depth, max_depth;     /* the callback makes sceGe calls itself */
    int32_t reenter_cbid;
    uint32_t tokens[8], funcs[8];
} host_state;

static uint8_t *host_ptr(uint32_t addr) {       /* the host's own translation */
    const uint32_t a = addr & 0x3FFFFFFFu;
    if (a >= PSP_RAM_BASE && a < PSP_RAM_BASE + PSP_RAM_SIZE) return host_state.ram + (a - PSP_RAM_BASE);
    if (a >= PSP_VRAM_BASE && a < PSP_VRAM_BASE + PSP_VRAM_SIZE) return host_state.vram + (a - PSP_VRAM_BASE);
    return NULL;
}
static void w32(uint32_t addr, uint32_t v) { memcpy(host_ptr(addr), &v, 4); }
static void w16(uint32_t addr, uint16_t v) { memcpy(host_ptr(addr), &v, 2); }
static uint32_t r32(uint32_t addr) { uint32_t v; memcpy(&v, host_ptr(addr), 4); return v; }

static void host_call(void *user, uint32_t func, uint32_t a0, uint32_t a1, uint32_t a2) {
    host_state.user_ok = user == &host_state;
    if (host_state.calls < 8) { host_state.tokens[host_state.calls] = a0; host_state.funcs[host_state.calls] = func; }
    host_state.calls++;
    host_state.func = func;
    host_state.a0 = a0; host_state.a1 = a1; host_state.a2 = a2;
    if (host_state.reenter) {
        if (++host_state.depth > host_state.max_depth) host_state.max_depth = host_state.depth;
        if (a0 == 0x55)             /* the signal's callback starts another list */
            psp_ge_list_enqueue(LIST2, 0, host_state.reenter_cbid, 0);
        psp_ge_draw_sync(0);
        psp_ge_callbacks();         /* as a host's dispatch does after each sceGe call */
        host_state.depth--;
    }
}
static unsigned host_wait_vblank(void *user) { (void)user; host_state.vblank_waits++; return 2; }
static void host_ctrl(void *user, uint32_t buttons, uint8_t ax, uint8_t ay) {
    (void)user;
    host_state.buttons = buttons; host_state.ax = ax; host_state.ay = ay;
}

/* ---- the list ---------------------------------------------------------------- */

static uint32_t g_pc;
static void cmd(uint8_t op, uint32_t arg) { w32(LIST + g_pc, ((uint32_t)op << 24) | (arg & 0xFFFFFFu)); g_pc += 4; }

static void vertex(int i, int x, int y, uint32_t rgba) {   /* 8888 colour, 16-bit position */
    const uint32_t a = VERTS + (uint32_t)i * 12;
    w32(a, rgba);
    w16(a + 4, (uint16_t)x); w16(a + 6, (uint16_t)y); w16(a + 8, 0);
}

static uint32_t pixel(int x, int y) { return r32(FB + (uint32_t)(y * STRIDE + x) * 4); }

/* A red sprite from (10, 10) to (20, 20), then FINISH with token 9. Returns
 * the address after the FINISH's END. */
static uint32_t build_list(void) {
    g_pc = 0;
    cmd(0x10, (VERTS >> 8) & 0xFF0000);                    /* BASE */
    cmd(0x9C, FB & 0xFFFFFF);                              /* FBP */
    cmd(0x9D, ((FB >> 8) & 0xFF0000) | STRIDE);            /* FBW */
    cmd(0x12, (7u << 2) | (2u << 7) | (1u << 23));         /* VTYPE: 8888, 16-bit, through */
    cmd(0x01, VERTS & 0xFFFFFF);                           /* VADDR */
    vertex(0, 10, 10, 0xFF0000FFu);
    vertex(1, 20, 20, 0xFF0000FFu);
    cmd(0x04, (6u << 16) | 2);                             /* PRIM sprites */
    cmd(0x0F, 9);                                          /* FINISH */
    cmd(0x0C, 0);                                          /* END */
    return LIST + g_pc;
}

int main(void) {
    host_state.ram = calloc(1, PSP_RAM_SIZE);
    host_state.vram = calloc(1, PSP_VRAM_SIZE);
    host_state.scratch = calloc(1, PSP_SCRATCH_SIZE);
    if (!host_state.ram || !host_state.vram || !host_state.scratch) { printf("out of memory\n"); return 1; }

    psp_mem.ram = host_state.ram;
    psp_mem.vram = host_state.vram;
    psp_mem.scratch = host_state.scratch;
    const psp_gfx_host host = { host_call, host_wait_vblank, host_ctrl, &host_state };
    psp_gfx_init(&host);

    CHECK(psp_ge_edram_get_addr() == 0x04000000u && psp_ge_edram_get_size() == 0x00200000u,
          "eDRAM: %08X, %08X", psp_ge_edram_get_addr(), psp_ge_edram_get_size());
    CHECK(psp_display_read(NULL) == -1, "no framebuffer before SetFrameBuf");

    /* sceGeSetCallback reads PspGeCallbackData from the host's RAM. */
    w32(CBDATA, 0); w32(CBDATA + 4, 0);                    /* no signal callback */
    w32(CBDATA + 8, GAME_CB); w32(CBDATA + 12, 0x1234);    /* finish */
    const uint32_t cbid = psp_ge_set_callback(CBDATA);
    CHECK(cbid == 0, "the first callback id: %08X", cbid);

    /* Enqueued with the stall at the list's start: nothing runs yet. */
    const uint32_t end = build_list();
    const uint32_t id = psp_ge_list_enqueue(LIST, LIST, (int32_t)cbid, 0);
    CHECK(id >= 0x00080000u && id < 0x80000000u, "a list id, not an error: %08X", id);
    CHECK(pixel(15, 15) == 0, "stalled: nothing drawn yet: %08X", pixel(15, 15));

    /* Moving the stall past the END runs the rest, into the host's VRAM. */
    CHECK(psp_ge_list_update_stall_addr(id, end) == 0, "stall moved");
    /* Red, with the framebuffer's alpha (the stencil) kept: 0 in a zeroed VRAM. */
    CHECK(pixel(15, 15) == 0x000000FFu, "the sprite, in the host's VRAM: %08X", pixel(15, 15));
    CHECK(pixel(20, 20) == 0 && pixel(9, 15) == 0, "and only the sprite");
    CHECK(psp_ge_list_sync(id, 0) == 0 && psp_ge_draw_sync(0) == 0, "the syncs report done");

    /* The FINISH's callback waits for the host to deliver it, then reaches
     * the game's function through the host's call. */
    CHECK(host_state.calls == 0, "no callback before delivery: %d", host_state.calls);
    psp_ge_callbacks();
    CHECK(host_state.calls == 1 && host_state.func == GAME_CB, "finish callback: %d to %08X",
          host_state.calls, host_state.func);
    CHECK(host_state.a0 == 9 && host_state.a1 == 0x1234 && host_state.a2 == end,
          "finish(token 9, arg 0x1234, after END): %X %X %08X", host_state.a0, host_state.a1, host_state.a2);
    CHECK(host_state.user_ok, "the host's user pointer comes back");
    psp_ge_callbacks();
    CHECK(host_state.calls == 1, "delivered once: %d", host_state.calls);
    CHECK(psp_ge_unset_callback(cbid) == 0 && psp_ge_unset_callback(16) == 0x80000100u, "unset");

    /* A callback that makes sceGe calls of its own brings the host back to
     * psp_ge_callbacks, which returns at once; what the callback raised (here
     * a second list's FINISH) runs after it, in the outer call. The signal
     * callback goes through the host like the finish one. */
    w32(CBDATA, GAME_SIG); w32(CBDATA + 4, 0x77);
    host_state.reenter_cbid = (int32_t)psp_ge_set_callback(CBDATA);
    w32(LIST3,      (0x0Eu << 24) | (0x02u << 16) | 0x55);  /* SIGNAL CONTINUE, token 0x55 */
    w32(LIST3 + 4,   0x0Cu << 24);                          /* END */
    w32(LIST3 + 8,  (0x0Fu << 24) | 11);                    /* FINISH, token 11 */
    w32(LIST3 + 12,  0x0Cu << 24);
    w32(LIST2,      (0x0Fu << 24) | 10);                    /* the second list: FINISH, token 10 */
    w32(LIST2 + 4,   0x0Cu << 24);
    host_state.calls = 0;
    host_state.reenter = 1;
    psp_ge_list_enqueue(LIST3, 0, host_state.reenter_cbid, 0);
    psp_ge_callbacks();
    host_state.reenter = 0;
    CHECK(host_state.calls == 3 && host_state.max_depth == 1, "three callbacks, none nested: %d, depth %d",
          host_state.calls, host_state.max_depth);
    CHECK(host_state.tokens[0] == 0x55 && host_state.funcs[0] == GAME_SIG &&
          host_state.tokens[1] == 11 && host_state.funcs[1] == GAME_CB &&
          host_state.tokens[2] == 10 && host_state.funcs[2] == GAME_CB,
          "signal 0x55, finish 11, then the second list's finish 10: %X %X %X",
          host_state.tokens[0], host_state.tokens[1], host_state.tokens[2]);
    psp_ge_unset_callback((uint32_t)host_state.reenter_cbid);

    /* A size that would wrap the bounds check past the region's end. */
    CHECK(psp_mem_ptr(LIST, 0xFFFFFFF0u) == NULL && psp_mem_ptr(FB + 16, 0xFFFFFFF0u) == NULL,
          "a huge size is out of range, not wrapped");

    /* sceDisplay: the front buffer is read from the host's VRAM. */
    CHECK(psp_display_set_frame_buf(FB, STRIDE, 3, 1) == 0, "SetFrameBuf");
    CHECK(psp_display_framebuffer() == FB, "framebuffer %08X", psp_display_framebuffer());
    static uint32_t shown[480 * 272];
    CHECK(psp_display_read(shown) == 0 && shown[15 * 480 + 15] == 0x000000FFu && shown[0] == 0,
          "display read: %08X %08X", shown[15 * 480 + 15], shown[0]);

    /* The vblank wait is the host's, and counts what it reports. */
    psp_display_wait_vblank();
    CHECK(host_state.vblank_waits == 1 && psp_display_vblanks() == 2, "vblanks: %d waits, %llu",
          host_state.vblank_waits, (unsigned long long)psp_display_vblanks());

    /* Input from a window reaches the host. */
    psp_ctrl_set(0x4000u, 10, 250);
    CHECK(host_state.buttons == 0x4000u && host_state.ax == 10 && host_state.ay == 250, "input");

    /* With no host at all, a vblank counts one and callbacks are dropped. */
    psp_gfx_init(NULL);
    psp_display_wait_vblank();
    CHECK(psp_display_vblanks() == 1, "a vblank without a host: %llu", (unsigned long long)psp_display_vblanks());
    psp_ctrl_set(1, 2, 3);

    /* psp_mem_free leaves the host's memory alone; a region left NULL reads
     * as unmapped. */
    psp_mem_free();
    CHECK(psp_mem.ram == NULL && psp_mem_ptr(LIST, 4) == NULL, "regions released");
    CHECK(r32(LIST) == (0x10u << 24 | ((VERTS >> 8) & 0xFF0000)), "the host's RAM is still the host's");

    /* psp_mem_init, then a host buffer in place of one region: psp_mem_free
     * frees the library's own, not the host's (a wrong free would crash the
     * frees below). */
    CHECK(psp_mem_init() == 0, "psp_mem_init");
    psp_mem.ram = host_state.ram;
    psp_mem_free();
    CHECK(psp_mem.ram == NULL && r32(LIST) == (0x10u << 24 | ((VERTS >> 8) & 0xFF0000)),
          "the host's buffer survives psp_mem_free");

    free(host_state.ram);
    free(host_state.vram);
    free(host_state.scratch);
    printf(failures ? "host: %d failure(s)\n" : "host: all tests passed\n", failures);
    return failures ? 1 : 0;
}
