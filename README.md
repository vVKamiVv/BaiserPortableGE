# BaiserPortableGE

The PSP's graphics chip (the GE) and display as a small C library, for any PSP static
recompilation's runtime. It runs the game's display lists and draws what they contain. Without a
GPU renderer, its software rasterizer draws into the runtime's own VRAM. With one plugged in,
such as [BaiserPortableRenderer](https://github.com/vVKamiVv/BaiserPortableRenderer), the library
passes it each primitive instead.

The code is [psprecomp](https://github.com/sp00nznet/psprecomp)'s GE interpreter, display and
software rasterizer (from the `persona` branch of [a fork](https://github.com/vVKamiVv/psprecomp),
at 2d64ac5), lifted out of psprecomp's CPU, threads and NID table. A runtime that has its own
CPU, threads and NID table can use it.

**No game data is in this repository.** The tests draw hand-built display lists.

## What it does

| Part | What it covers |
|---|---|
| Display lists | `sceGeListEnQueue`, stall addresses, JUMP/CALL/RET, SIGNAL and FINISH with the game's callbacks, BBOX tests, block transfers |
| Vertices | Every vertex format, morphing, skinning, lighting, texture-coordinate generation, Bézier and spline patches |
| Software rasterizer | Points, lines, triangles and sprites with near-plane clipping; textures in every format (swizzled, CLUTs, DXT, mip levels, bilinear); fog, alpha, depth, stencil and colour tests, blending, logic ops, dithering and write masks |
| Display | `sceDisplaySetFrameBuf`, vblank waits, reading the front buffer |
| Render backends | The interface BaiserPortableRenderer plugs into (`psprecomp/render.h`); without one, the software rasterizer draws |

A list runs inside the call that enqueues it, until it reaches END, FINISH or its stall address.
`sceGeListUpdateStallAddr` runs it on to the new stall address. So `sceGeListSync` and
`sceGeDrawSync` return 0 at once, and `sceGeBreak` and `sceGeContinue` return 0 and do nothing.

## Using it

A runtime does three things (full detail in [include/psprecomp/ge.h](include/psprecomp/ge.h)):

1. **Memory.** Point `psp_mem.ram`, `psp_mem.vram` and `psp_mem.scratch` at the runtime's own 32
   MB of RAM, 2 MB of VRAM and 16 KB of scratchpad, or call `psp_mem_init()` to have the library
   allocate them. `psp_mem_free()` frees only what `psp_mem_init()` allocated.
2. **The host.** Fill a `psp_gfx_host` with up to three functions: `call` runs a game function at
   an address (for the GE's signal and finish callbacks), `wait_vblank` waits for a vblank, and
   `ctrl` receives input from a window. Any of them may be NULL. Pass the struct to
   `psp_gfx_init()` after step 1 and before the game's first `sceGe*` call.
3. **The calls.** Forward each `sceGe*` and `sceDisplay*` import to the function of the same name
   (`sceGeListEnQueue` to `psp_ge_list_enqueue`, and so on), with the call's `$a0`-`$a3`, and put
   the result in `$v0`. Call `psp_ge_callbacks()` where the runtime delivers interrupts, or after
   each `sceGe*` call if it has none. Each callback runs once. A `psp_ge_callbacks()` call made
   from inside a callback returns at once.

The headers declare their functions inside `extern "C"`, so C++ code includes them directly.
`psprecomp/hle.h` only includes `ge.h`; it keeps psprecomp's header name for code written against
psprecomp.

To draw on the GPU, build BaiserPortableRenderer with `BPR_PSPRECOMP_DIR` set to this folder and
call `psp_render_use(&bpr_backend)` after `bpr_backend.init`. BaiserPortableRenderer builds against
this library unchanged. A GPU backend must hear about every CPU access to VRAM before it happens:
`psp_read*` and `psp_write*` report it, and host code that touches VRAM through its own pointer
calls `psp_render_vram_access()` first.

[PSRecomp-AutoToolkits](https://github.com/Vorlain/PSRecomp-AutoToolkits)' PSP runtime uses this
library, and BaiserPortableRenderer as an option.
[docs/psrecomp-autotoolkits.md](docs/psrecomp-autotoolkits.md) shows how its code does each of these
steps, as an example for other runtimes.

## Building

A C11 compiler and CMake 3.16 or later. Nothing is downloaded.

```sh
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

A host adds the folder with `add_subdirectory` and links the `psprecomp` target (the library file
is `baiser_ge`). The target keeps psprecomp's name so that BaiserPortableRenderer finds it. The
tests are built only when this folder is the top-level project.

The CMake file sets the compiler flags the library needs on its target: `/utf-8` on MSVC, and
`-ffp-contract=off` on GCC and Clang. That flag stops the compiler from fusing a multiply and an
add, which would change the software rasterizer's results; BaiserPortableRenderer checks the GPU
against those results bit for bit. CMake treats clang-cl as MSVC, so this file does not add the
flag there; BaiserPortableRenderer's CMake adds it (as `/clang:-ffp-contract=off`) when it builds
with the library. A host that compiles the sources without this CMake file adds the flags itself.

## Tests

- `test_raster`: psprecomp's rasterizer tests, ported: 36 tests of display lists checked pixel by
  pixel.
- `test_host`: a fake runtime with its own memory, driving lists through the plain entry points:
  stall addresses, the finish and signal callbacks through the host (once each, and from inside a
  callback), the display, vblanks, input.

Both pass with MSVC and with MinGW GCC on Windows. No Linux or macOS build has been tested.
BaiserPortableRenderer's tests pass against this library. Its demo under `BPR_CHECK=1` on Direct3D 12
matches the software rasterizer exactly on every frame on an NVIDIA GPU. On AMD's integrated Radeon,
30 of its 120 frames differ in 1 to 4 bytes each, by at most 4 of 255.

## Credits

- [psprecomp](https://github.com/sp00nznet/psprecomp) by sp00nznet: the code this library is
  derived from.
- [PPSSPP](https://www.ppsspp.org/): the reference for the GE's behaviour, as noted in the source.

## Licence

MPL-2.0 ([LICENSE](LICENSE)), like BaiserPortableRenderer. The files derived from psprecomp keep
its MIT licence and copyright notice as well ([LICENSE-psprecomp](LICENSE-psprecomp)); each
source file says which applies. A runtime that only links the library keeps its own licence;
changes to the library's own files are shared under MPL-2.0.
