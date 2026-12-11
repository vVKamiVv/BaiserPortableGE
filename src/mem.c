/* SPDX-License-Identifier: MPL-2.0 AND MIT */
/* Derived from psprecomp, Copyright (c) 2026 sp00nznet, under the MIT licence in
 * LICENSE-psprecomp. */
/* psprecomp — PSP memory map. See include/psprecomp/mem.h. */

#include "psprecomp/mem.h"
#include "psprecomp/render.h"
#include "atomic64.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

psp_memory psp_mem;
uint64_t   psp_mem_bad_access;
psp_vram_traffic psp_mem_vram;

/* Thread-local: a shared counter raised by the window thread would hide the
 * game's accesses meanwhile, and racing ++/-- could leave it stuck. */
#ifdef _MSC_VER
static __declspec(thread) int g_vram_quiet;
#else
static _Thread_local int g_vram_quiet;
#endif
void psp_mem_vram_quiet(int delta) { g_vram_quiet += delta; }

_Static_assert(PSP_VRAM_SIZE >> 16 <= 32, "one page bit per 64 KB of VRAM");

static void note_vram(uint32_t addr, uint32_t width, int write) {
    uint32_t off = (addr & PSP_ADDR_MASK) - PSP_VRAM_BASE;
    if (off >= PSP_VRAM_SPAN || g_vram_quiet) return;
    off &= PSP_VRAM_SIZE - 1;                     /* a mirror: the VRAM it shows */
    psp_render_vram_access(PSP_VRAM_BASE + off, width, write);   /* before the read: a GPU backend downloads */
    if (write) {
        psp_mem_vram.writes++;
        psp_mem_vram.wpages |= 1u << (off >> 16);
    } else {
        psp_mem_vram.reads++;
        psp_mem_vram.rpages |= 1u << (off >> 16);
    }
}

/* Unmapped accesses are counted, and the first few printed: the addresses are
 * what identify the code that went wrong. */
static void bad_access(uint32_t addr, int write, int width) {
    if (a64_add(&psp_mem_bad_access, 1) < 32)        /* the window's thread reads memory too */
        fprintf(stderr, "psp: bad %s%d at 0x%08X\n", write ? "write" : "read", width * 8, addr);
}

/* What psp_mem_init allocated, kept apart from psp_mem: a host may point
 * psp_mem at its own buffers afterwards, and those stay the host's. */
static psp_memory g_owned;

int psp_mem_init(void) {
    psp_mem_free();
    psp_mem.ram     = g_owned.ram     = (uint8_t *)calloc(1, PSP_RAM_SIZE);
    psp_mem.vram    = g_owned.vram    = (uint8_t *)calloc(1, PSP_VRAM_SIZE);
    psp_mem.scratch = g_owned.scratch = (uint8_t *)calloc(1, PSP_SCRATCH_SIZE);
    if (!psp_mem.ram || !psp_mem.vram || !psp_mem.scratch) {
        psp_mem_free();
        return -1;
    }
    psp_mem_bad_access = 0;
    return 0;
}

void psp_mem_free(void) {
    free(g_owned.ram);
    free(g_owned.vram);
    free(g_owned.scratch);
    memset(&g_owned, 0, sizeof g_owned);
    psp_mem.ram = psp_mem.vram = psp_mem.scratch = NULL;
}

void *psp_mem_ptr(uint32_t addr, uint32_t size) {
    /* Collapse the three cache-behaviour mirrors onto one backing store. */
    const uint32_t a = addr & PSP_ADDR_MASK;

    if (a >= PSP_RAM_BASE && a < PSP_RAM_BASE + PSP_RAM_SIZE) {
        uint32_t off = a - PSP_RAM_BASE;
        if (size > PSP_RAM_SIZE - off) return NULL;    /* straddles the end (written so it cannot wrap) */
        return psp_mem.ram ? psp_mem.ram + off : NULL;
    }
    if (a >= PSP_VRAM_BASE && a < PSP_VRAM_BASE + PSP_VRAM_SPAN) {
        uint32_t off = (a - PSP_VRAM_BASE) & (PSP_VRAM_SIZE - 1);     /* and its mirrors */
        if (size > PSP_VRAM_SIZE - off) return NULL;
        return psp_mem.vram ? psp_mem.vram + off : NULL;
    }
    if (a >= PSP_SCRATCH_BASE && a < PSP_SCRATCH_BASE + PSP_SCRATCH_SIZE) {
        uint32_t off = a - PSP_SCRATCH_BASE;
        if (size > PSP_SCRATCH_SIZE - off) return NULL;
        return psp_mem.scratch ? psp_mem.scratch + off : NULL;
    }
    return NULL;
}

/* Reads of unmapped memory return 0 and are counted. Silently returning 0 is
 * what hardware roughly does, but a recompiled game should never be doing it
 * in a steady state — the counter is how you notice. */
#define READ_BODY(TYPE)                              \
    void *p = psp_mem_ptr(addr, (uint32_t)sizeof(TYPE)); \
    if (!p) { bad_access(addr, 0, (int)sizeof(TYPE)); return 0; }      \
    note_vram(addr, (uint32_t)sizeof(TYPE), 0);                              \
    TYPE v;                                          \
    memcpy(&v, p, sizeof v);                         \
    return v;

uint8_t  psp_read8 (uint32_t addr) { READ_BODY(uint8_t)  }
uint16_t psp_read16(uint32_t addr) { READ_BODY(uint16_t) }
uint32_t psp_read32(uint32_t addr) { READ_BODY(uint32_t) }
float    psp_read_f32(uint32_t addr) { READ_BODY(float)  }

#define WRITE_BODY(TYPE)                             \
    void *p = psp_mem_ptr(addr, (uint32_t)sizeof(TYPE)); \
    if (!p) { bad_access(addr, 1, (int)sizeof(TYPE)); return; }         \
    note_vram(addr, (uint32_t)sizeof(TYPE), 1);                                          \
    memcpy(p, &val, sizeof(TYPE));

void psp_write8 (uint32_t addr, uint8_t  val) { WRITE_BODY(uint8_t)  }
void psp_write16(uint32_t addr, uint16_t val) { WRITE_BODY(uint16_t) }
void psp_write32(uint32_t addr, uint32_t val) { WRITE_BODY(uint32_t) }
void psp_write_f32(uint32_t addr, float  val) { WRITE_BODY(float)    }

int psp_mem_write_block(uint32_t addr, const void *src, uint32_t len) {
    void *p = psp_mem_ptr(addr, len);
    if (!p) return -1;
    note_vram(addr, len, 1);
    memcpy(p, src, len);
    return 0;
}

int psp_mem_read_block(void *dst, uint32_t addr, uint32_t len) {
    void *p = psp_mem_ptr(addr, len);
    if (!p) return -1;
    note_vram(addr, len, 0);
    memcpy(dst, p, len);
    return 0;
}
