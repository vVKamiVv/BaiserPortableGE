# BaiserPortableGE

The PSP's graphics chip (the GE) and display as a small C library, for any PSP static
recompilation's runtime. It runs the game's display lists, draws them with a software rasterizer
into the runtime's own VRAM, and hands the same primitives to a GPU renderer such as
[BaiserPortableRenderer](https://github.com/vVKamiVv/BaiserPortableRenderer) when one is plugged
in.

The code is [psprecomp](https://github.com/sp00nznet/psprecomp)'s GE interpreter, display and
software rasterizer (from the `persona` branch of [a fork](https://github.com/vVKamiVv/psprecomp),
at 2d64ac5), lifted out of psprecomp's CPU, threads and NID table so a runtime that has its own
can use it.

**No game data is in this repository.** The tests draw hand-built display lists.

## What it does

| Part | What it covers |
|---|---|
| Display lists | `sceGeListEnQueue`, stall addresses, JUMP/CALL/RET, SIGNAL and FINISH with the game's callbacks, BBOX tests, block transfers |
| Vertices | Every vertex format, morphing, skinning, lighting, texture-coordinate generation, Bézier and spline patches |
| Software rasterizer | Points, lines, triangles and sprites with near-plane clipping; textures in every format (swizzled, CLUTs, DXT, mip levels, bilinear); fog, alpha, depth, stencil and colour tests, blending, logic ops, dithering and write masks |
| Display | `sceDisplaySetFrameBuf`, vblank waits, reading the front buffer |
| Render backends | The interface BaiserPortableRenderer plugs into (`psprecomp/render.h`); without one, the software rasterizer draws |

Lists run to completion when they are enqueued, so `sceGeBreak`, `sceGeContinue` and the syncs
succeed at once.

## Using it

A runtime does three things (full detail in [include/psprecomp/ge.h](include/psprecomp/ge.h)):

1. **Memory.** Point `psp_mem.ram`, `psp_mem.vram` and `psp_mem.scratch` at the runtime's own 32
   MB of RAM, 2 MB of VRAM and 16 KB of scratchpad, or call `psp_mem_init()` to have the library
   allocate them.
2. **The host.** Fill a `psp_gfx_host` with three functions only the runtime can provide: run a
   game function at an address (for the GE's callbacks), wait for a vblank, and take input from
   a window. Pass it to `psp_gfx_init()`.
3. **The calls.** Forward each `sceGe*` and `sceDisplay*` import to the function of the same name
   (`sceGeListEnQueue` to `psp_ge_list_enqueue`, and so on), with the call's `$a0`-`$a3`, and put
   the result in `$v0`. Call `psp_ge_callbacks()` where the runtime delivers interrupts, or after
   each `sceGe*` call if it has none.

To draw on the GPU, build BaiserPortableRenderer with `BPR_PSPRECOMP_DIR` set to this folder and
call `psp_render_use(&bpr_backend)` after `bpr_backend.init`. BaiserPortableRenderer builds against
this library unchanged.

[docs/psrecomp-autotoolkits.md](docs/psrecomp-autotoolkits.md) walks through all of it for
[PSRecomp-AutoToolkits](https://github.com/Vorlain/PSRecomp-AutoToolkits)' PSP runtime, including
replacing its GDI window with BaiserPortableRenderer's.

## Building

A C11 compiler and CMake 3.16 or later. Nothing is downloaded.

```sh
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

A host adds the folder with `add_subdirectory` and links the `psprecomp` target (the library file
is `baiser_ge`). The target keeps psprecomp's name so that BaiserPortableRenderer finds it.

On GCC and Clang, build with `-ffp-contract=off`: fused multiply-adds change the software
rasterizer's results, and BaiserPortableRenderer checks the GPU against them bit for bit. Its own
CMake adds the flag to this target.

## Tests

- `test_raster`: psprecomp's rasterizer tests, ported: 36 tests of display lists checked pixel by
  pixel.
- `test_host`: a fake runtime with its own memory, driving a list through the plain entry points:
  stall addresses, the finish callback through the host, the display, vblanks, input.

Both pass with MSVC and MinGW GCC. BaiserPortableRenderer's tests pass against this library, and
its demo under `BPR_CHECK=1` matches the software rasterizer exactly on every frame.

## Credits

- [psprecomp](https://github.com/sp00nznet/psprecomp) by sp00nznet: the code this library is
  derived from.
- [PPSSPP](https://www.ppsspp.org/): the reference for the GE's behaviour, as noted in the source.

## Licence

MIT, keeping psprecomp's copyright notice. See [LICENSE](LICENSE).
