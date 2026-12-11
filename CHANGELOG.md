# Changelog

What each version of BaiserPortableGE changes for a runtime that uses it, newest first.

## v0.1.1 — 2026-12-11

- **Window thread:** the front buffer's address, stride and format are kept as one value, read and
  written atomically, so a window's thread reading the display (`psp_display_read`) never pairs one
  `sceDisplaySetFrameBuf` call's address with another's format. The vblank count and
  `psp_mem_bad_access` are updated atomically too.

## v0.1.0 — 2026-12-11

The first version: psprecomp's GE, display and software rasterizer as a library of their own.

- **Host interface:** a runtime points `psp_mem` at its own RAM, VRAM and scratchpad and gives
  `psp_gfx_init` three functions (run a game callback, wait for a vblank, take input). No CPU,
  threads or NID table of its own.
- **Calls:** a plain C function for each `sceGe*` and `sceDisplay*` call, which the runtime's HLE
  dispatch forwards to (`include/psprecomp/ge.h`).
- **Renderers:** BaiserPortableRenderer builds against it unchanged and draws on the GPU in its
  place; without it, the software rasterizer draws into VRAM.
- **Fixes over psprecomp:** GE callbacks are delivered once even when a callback makes GE calls
  of its own; memory bounds checks cannot wrap on a huge size; `psp_mem_free` frees only what
  `psp_mem_init` allocated; `render.h` can be included from C++.
- **Toolkit guide:** [docs/psrecomp-autotoolkits.md](docs/psrecomp-autotoolkits.md) shows how to
  use it in PSRecomp-AutoToolkits' PSP runtime.
- **Licence:** MPL-2.0; the files derived from psprecomp keep its MIT notice.
