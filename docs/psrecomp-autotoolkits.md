# How PSRecomp-AutoToolkits uses BaiserPortableGE

The PSP runtime of [PSRecomp-AutoToolkits](https://github.com/Vorlain/PSRecomp-AutoToolkits)
(`psp-autotoolkit/runtime/`) runs its graphics and display calls through this library. As an option,
it draws on the GPU with
[BaiserPortableRenderer](https://github.com/vVKamiVv/BaiserPortableRenderer) (BPR). This page shows
where its code does each step, as an example for another runtime. It describes the toolkit at commit
b60b88d (2026-12-25).

| Term | Meaning |
|---|---|
| GE | The PSP's graphics engine. It runs display lists: command buffers the game writes into guest memory |
| Guest memory | The PSP's RAM, VRAM and scratchpad, as the game sees them |
| HLE call | A PSP system function that the runtime implements in C++ instead of running the PSP's own code |
| Software rasterizer | This library's CPU renderer. BPR's GPU output is checked against it |

## Building a game

Both libraries are Git submodules in `psp-autotoolkit/external/`. Fetch them once, then run the
toolkit from its top folder:

```sh
git submodule update --init
python psp-autotoolkit/psp_autotoolkit.py -i GAME -o OUT          # software rasterizer, GDI window
python psp-autotoolkit/psp_autotoolkit.py -i GAME -o OUT --bpr    # GPU drawing in BPR's window
```

`GAME` is a `.cso`, an `.iso` or a decrypted `.elf`. `build_project` in
`src/psp_recomp_pipeline.py` does the build:

- **Without `--bpr`** it compiles the library's four files (`src/ge.c`, `src/display.c`,
  `src/render.c`, `src/mem.c`) with `gcc -std=c11 -O2 -ffp-contract=off` and links them into the
  runtime with `g++`.
- **With `--bpr`** it builds through CMake, with `PSP_USE_BPR` defined. BPR builds only that way, and
  its first configure downloads SDL3, miniz, bcdec and Basis Universal. `BPR_PSPRECOMP_DIR` points
  BPR at this library's folder, and the game links `baiser` and `psprecomp`.

`-ffp-contract=off` stops GCC and Clang from fusing a multiply and an add, which would change the
software rasterizer's results. The library's own CMake file sets it.

## Memory and the host

`gfx_attach` in `psp_runtime.cpp` runs once, before the game and before BPR's window opens. It points
`psp_mem` at the runtime's own RAM, VRAM and scratchpad, and passes `psp_gfx_init` a `psp_gfx_host`
with three functions:

| Member | When the library calls it | What the toolkit does in it |
|---|---|---|
| `call` | To run a game's GE signal or finish callback | `gfx_call` runs the function on a copy of the calling `PspCpu`, so the caller's registers stay as they were |
| `wait_vblank` | In every `sceDisplayWaitVblank*` call | `gfx_wait_vblank` counts the frame and waits until the next 1/59.94 s. Without BPR it also shows VRAM in the GDI window |
| `ctrl` | When BPR's window reports input, on the window's thread | `gfx_ctrl` stores the buttons and the stick in atomics, which the `sceCtrl*` calls read |

### Reads and writes to VRAM

BPR keeps each picture on the GPU and copies it into guest VRAM only when something reads it, so it
must hear about every CPU access to VRAM before the access happens.

- The game's own accesses: `PspCpu::read8` to `write32` call the library's `psp_read*` and
  `psp_write*`, which report them. These also map VRAM's mirrors (0x04000000 to 0x047FFFFF) and count
  accesses to unmapped addresses.
- Host code that takes a pointer: `translate_ptr` calls `psp_render_vram_access` for a read and for a
  write before it returns a pointer into VRAM.

Without a GPU backend these reports do nothing.

## The calls

`dispatch_hle` calls `dispatch_gfx` first. That function compares the import's name with every
`sceGe*` and `sceDisplay*` call the library implements, passes `$a0` to `$a3` on, and puts the result
in `$v0`. For any other name it returns false, and `dispatch_hle` goes on.

On the PSP, the GE's callbacks are interrupts. The runtime has none, so `dispatch_gfx` calls
`psp_ge_callbacks()` after each call. A callback's own graphics calls come back through
`dispatch_gfx`; the nested `psp_ge_callbacks()` returns at once, and what those calls raise runs after
the current callback.

What the library leaves out:

- A list runs inside the call that enqueues it, until END, FINISH or its stall address, so
  `sceGeListSync` and `sceGeDrawSync` return 0 at once.
- `sceGeBreak` and `sceGeContinue` return 0 and do nothing.
- `sceGeListEnQueueHead` behaves like `sceGeListEnQueue`.
- The enqueue calls' fourth argument (`PspGeListArgs`) is not read.

The runtime's `--ge-audit` option writes `psp_ge_dump_stats` to `ge_render_audit.txt`: the number of
lists, commands and vertices, the primitives by type, and every command the library doesn't decode.

## BPR's window

With `--bpr`, `main.cpp` differs in four ways:

- **Threads.** The window keeps the main thread (`bpr_window_run`), which macOS requires. The game
  runs on an SDL thread with a 64 MB stack, because `sceKernelStartThread` runs guest threads on it,
  one inside another. 64 MB is a starting value, not a measured need.
- **Order.** `gfx_attach` comes first, since the window's thread reads the display from its start.
  `bpr_window_open` comes before `bpr_backend.init`, so both use one GPU device. If `init` fails, the
  software rasterizer draws.
- **Closing the window.** `gfx_quit` sets a flag, and the game's next HLE call flushes its open files
  and ends the process, so no file write is cut off. If no HLE call comes within two seconds, `main`
  ends the process itself.
- **Sound.** It still goes through `psp_window.cpp`'s `waveOut` code.

BPR's [usage guide](https://github.com/vVKamiVv/BaiserPortableRenderer/blob/main/docs/usage.md) lists
its settings, and `BPR_CHECK=1`, which compares every GPU picture with the software rasterizer's.

## Linux and macOS

The toolkit's PSP runtime builds only on Windows. BPR's window, input and drawing already work on
Linux and macOS; three other parts don't:

- **`psp_window.cpp`** includes `windows.h` without a platform guard, and the build lists it on every
  system. With `--bpr` only its sound is still used. BPR's `bpr_audio_start` could play it, with a
  thread-safe buffer between the game's thread and SDL's audio thread.
- **`psp_audio_mixer.cpp`** decodes MP3, AAC and ATRAC3+ music with Media Foundation, a part of
  Windows. Neither this library nor BPR decodes music.
- **The build without `--bpr`** links Windows libraries by name in its `g++` command.

This library has no platform-specific code. Its tests pass with MSVC and MinGW GCC on Windows; no
Linux or macOS build has been tested.

## Licences

This library and BPR are MPL-2.0; the files derived from psprecomp also carry its MIT notice.
MPL-2.0 covers each library's own files: the toolkit links them and keeps its MIT licence, and
changes made to the libraries' files are shared under MPL-2.0.
