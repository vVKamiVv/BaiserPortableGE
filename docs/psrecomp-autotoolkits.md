# Using BaiserPortableGE in PSRecomp-AutoToolkits

How the PSP runtime of [PSRecomp-AutoToolkits](https://github.com/Vorlain/PSRecomp-AutoToolkits)
(`psp/runtime/`, checked at commit e7f6189) can draw through this library, and through
[BaiserPortableRenderer](https://github.com/vVKamiVv/BaiserPortableRenderer) (BPR) on the GPU.

The runtime has a GE of its own: class `PspGeGpu` (`psp_ge_gpu.h`, `psp_ge_gpu.cpp`), held as
`PspRuntime::gpu`. `dispatch_hle` sends `sceGeListEnQueue` and `sceGeListEnQueueHead` to
`gpu.enqueue_list`, which runs the list at once, and `sceGeListUpdateStallAddr` to
`gpu.execute_list`; `sceGeListSync` and `sceGeDrawSync` return 0, and `sceGeSetCallback` is not
handled. `PspGeGpu` draws into `rt.vram` on the CPU, and `sceDisplaySetFrameBuf` and
`sceDisplayWaitVblankStart` copy VRAM to a GDI window (`psp_window.cpp`).

This library takes `PspGeGpu`'s place. Its software rasterizer draws into the same `rt.vram`, it
runs the game's GE callbacks, and BPR plugs into it to draw on the GPU and to replace the window.

Four changes, each below:

1. [Build the library with the runtime.](#1-build)
2. [Give it the runtime's memory and a host.](#2-memory-and-the-host)
3. [Forward the sceGe and sceDisplay calls.](#3-forward-the-calls)
4. [Replace `psp_window.cpp` with BPR's window](#4-bprs-window-in-place-of-psp_windowcpp), or keep
   it as [step 3 describes](#without-bprs-window).

## 1. Build

The library is four C11 files and a folder of headers. The runtime's generated `CMakeLists.txt`
can take it as a subdirectory:

```cmake
project(RecompiledPSP C CXX)                  # C as well, for the library
add_subdirectory(path/to/BaiserPortableGE ge)
target_link_libraries(recompiled_psp PRIVATE psprecomp)   # the library's target name
```

The pipeline's direct `g++` command (`psp_recomp_pipeline.py`) instead needs the four files
compiled as C (`gcc -std=c11 -O2 -ffp-contract=off -Ipath/to/BaiserPortableGE/include -c
src/ge.c src/display.c src/render.c src/mem.c`) and the objects added to the link.
`-ffp-contract=off` keeps the software rasterizer's arithmetic identical to BPR's, which checks
the GPU against it bit for bit.

The headers have `extern "C"` guards, so `psp_runtime.cpp` includes them directly.

`PspGeGpu` leaves the build: `psp_ge_gpu.cpp` comes out of the pipeline's file list (`rt_files`),
its `g++` command and the generated `add_executable`, and `psp_runtime.h` drops its
`#include "psp_ge_gpu.h"` and the `gpu` member. Two uses of `gpu` go with it: `~PspRuntime`
calls `gpu.write_audit_report("ge_render_audit.txt")`, and `main.cpp`'s `--ge-audit` sets
`rt.gpu.audit_enabled`. The library's counterpart is `psp_ge_dump_stats(FILE*)`, which reports
lists, commands, primitives and every command it does not decode.

## 2. Memory and the host

`PspRuntime` already holds the three regions at the PSP's sizes (`ram`, `vram`, `spad`, sized in
its constructor and never resized). The library reads and writes guest memory through `psp_mem`,
so point it there once the runtime exists:

```cpp
#include "psprecomp/ge.h"
#include "psprecomp/mem.h"
#include "psprecomp/render.h"

psp_mem.ram     = rt.ram.data();       // 32 MB at 0x08000000
psp_mem.vram    = rt.vram.data();      //  2 MB at 0x04000000, and its mirrors up to 0x047FFFFF
psp_mem.scratch = rt.spad.data();      // 16 KB at 0x00010000
```

`psp_mem_free()` never frees memory it did not allocate itself, so the vectors stay the runtime's.

The host part is three functions in a `psp_gfx_host`. Each may be left NULL.

| Member | What the library uses it for | In this runtime |
|---|---|---|
| `call(user, func, a0, a1, a2)` | the game's GE signal and finish callbacks (`sceGeSetCallback`) | run `func` on a copy of the calling `PspCpu`, as `sceKernelStartThread` already does |
| `wait_vblank(user)` | `sceDisplayWaitVblank*` | count the frame, pace to 59.94 Hz, return 1 |
| `ctrl(user, buttons, ax, ay)` | input from BPR's window | keep it for `sceCtrlReadBufferPositive` |

```cpp
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

static PspCpu* g_gfx_cpu;                       // the CPU of the call being forwarded
static std::atomic<uint32_t> g_buttons{0};
static std::atomic<uint16_t> g_stick{0x8080};   // ax | ay << 8, 128 centred

static void gfx_call(void*, uint32_t func, uint32_t a0, uint32_t a1, uint32_t a2) {
    PspCpu* caller = g_gfx_cpu;
    PspCpu c = *caller;                         // the caller's registers stay as they were
    c.r[4] = a0; c.r[5] = a1; c.r[6] = a2; c.r[31] = 0;
    c.call(func);                               // its own graphics calls point g_gfx_cpu at c
    g_gfx_cpu = caller;                         // so point it back before c goes away
    if (!c.running) { caller->running = false; caller->exit_code = c.exit_code; }
}

static unsigned gfx_wait_vblank(void* user) {
    auto* rt = static_cast<PspRuntime*>(user);
    rt->frame_count++;
    static auto next = std::chrono::steady_clock::now();
    next = std::max(next + std::chrono::microseconds(16683), std::chrono::steady_clock::now());
    std::this_thread::sleep_until(next);
    return 1;
}

static void gfx_ctrl(void*, uint32_t buttons, uint8_t ax, uint8_t ay) {
    g_buttons = buttons;
    g_stick = (uint16_t)(ax | ay << 8);
}

// once, after pointing psp_mem at the runtime's memory:
psp_gfx_host host{gfx_call, gfx_wait_vblank, gfx_ctrl, &rt};
psp_gfx_init(&host);
```

### CPU reads and writes to VRAM

BPR keeps pictures on the GPU and copies them to VRAM only when the CPU reads VRAM, so it must be
told about every CPU access to VRAM, before it happens. `PspCpu::read8` to `write32` go through
`translate_ptr` and tell nobody. The library's own accessors report VRAM accesses, fold its
mirrors and count unmapped ones, so the simplest change is to use them:

```cpp
uint8_t  PspCpu::read8 (uint32_t a) const { return psp_read8(a); }
uint16_t PspCpu::read16(uint32_t a) const { return psp_read16(a); }
uint32_t PspCpu::read32(uint32_t a) const { return psp_read32(a); }
void PspCpu::write8 (uint32_t a, uint8_t  v) { psp_write8(a, v); }
void PspCpu::write16(uint32_t a, uint16_t v) { psp_write16(a, v); }
void PspCpu::write32(uint32_t a, uint32_t v) { psp_write32(a, v); }
```

Host code that writes VRAM through a pointer (`sceIoRead` into a VRAM buffer, for example) calls
`psp_render_vram_access(addr, size, 1)` first. Without BPR, the software rasterizer draws straight
into `rt.vram` and none of this is needed.

## 3. Forward the calls

`dispatch_hle` matches imports by name. One function handles every graphics call, with arguments
in `$a0`-`$a3` (`cpu.r[4]`-`cpu.r[7]`) and the result in `$v0` (`cpu.r[2]`); `dispatch_hle` calls
it first and returns if it took the call. It replaces the existing branches for
`sceGeEdramGetAddr`, `sceGeEdramGetSize`, `sceGeListEnQueue`/`EnQueueHead` (`gpu.enqueue_list`),
`sceGeListUpdateStallAddr` (`gpu.execute_list`), `sceGeListSync`/`sceGeDrawSync`,
`sceDisplaySetFrameBuf` and `sceDisplayWaitVblankStart`/`StartCB`.

```cpp
static bool dispatch_gfx(const std::string& fn, PspCpu& cpu) {
    const uint32_t* a = &cpu.r[4];
    uint32_t v;
    g_gfx_cpu = &cpu;
    if      (fn == "sceGeListEnQueue")         v = psp_ge_list_enqueue(a[0], a[1], (int32_t)a[2], a[3]);
    else if (fn == "sceGeListEnQueueHead")     v = psp_ge_list_enqueue_head(a[0], a[1], (int32_t)a[2], a[3]);
    else if (fn == "sceGeListUpdateStallAddr") v = psp_ge_list_update_stall_addr(a[0], a[1]);
    else if (fn == "sceGeListSync")            v = psp_ge_list_sync(a[0], a[1]);
    else if (fn == "sceGeDrawSync")            v = psp_ge_draw_sync(a[0]);
    else if (fn == "sceGeBreak")               v = psp_ge_break(a[0], a[1]);
    else if (fn == "sceGeContinue")            v = psp_ge_continue();
    else if (fn == "sceGeSetCallback")         v = psp_ge_set_callback(a[0]);
    else if (fn == "sceGeUnsetCallback")       v = psp_ge_unset_callback(a[0]);
    else if (fn == "sceGeEdramGetAddr")        v = psp_ge_edram_get_addr();
    else if (fn == "sceGeEdramGetSize")        v = psp_ge_edram_get_size();
    else if (fn == "sceDisplaySetMode")        v = psp_display_set_mode(a[0], a[1], a[2]);
    else if (fn == "sceDisplaySetFrameBuf")    v = psp_display_set_frame_buf(a[0], a[1], a[2], a[3]);
    else if (fn == "sceDisplayWaitVblank" || fn == "sceDisplayWaitVblankStart" ||
             fn == "sceDisplayWaitVblankCB" || fn == "sceDisplayWaitVblankStartCB")
        v = psp_display_wait_vblank();
    else return false;
    cpu.r[2] = v;
    psp_ge_callbacks();         // the runtime has no interrupts: deliver the GE's here
    return true;
}
```

On the PSP the GE's callbacks are interrupts that arrive soon after the list ends. This runtime
has no interrupt model, so running them right after each call is the nearest equivalent. A
callback's own graphics calls come back through `dispatch_gfx`; `psp_ge_callbacks()` then returns
at once, and anything those calls raised runs when the callback has returned. A runtime that
later delivers interrupts calls `psp_ge_callbacks()` there instead.

### Without BPR's window

The branches this replaces were also the only callers of `psp_window.cpp`: `present_vram` showed
the picture, `pump_messages` kept the window responding and noticed it closing, and the ctrl
calls read `host.poll_controller()`. Until step 4 replaces that window, keep them working:

- in `dispatch_gfx`, before forwarding `sceDisplaySetFrameBuf`, keep its old lines that set
  `host.fb_addr`, `host.fb_stride` and `host.fb_pixel_format`;
- in `gfx_wait_vblank`, call `rt->host.present_vram(rt->vram.data(), PspRuntime::VRAM_SIZE)` and,
  when `rt->host.pump_messages()` returns false, set `g_gfx_cpu->running = false`;
- leave the ctrl calls on `host.poll_controller()`; `gfx_ctrl` is only for BPR's window.

With BPR's window (step 4), input comes from `g_buttons` and `g_stick` in
`sceCtrlReadBufferPositive` and `sceCtrlPeekBufferPositive`, in place of `host.poll_controller()`.

What the library does not do: lists run to completion inside `sceGeListEnQueue`, so `Break`,
`Continue` and the syncs succeed at once; `PspGeListArgs` (the fourth argument) is not read.

## 4. BPR's window in place of `psp_window.cpp`

BPR's SDL3 window shows the front buffer, takes keyboard and gamepad input and presents on
Direct3D 12, Vulkan or Metal. It lives on the main thread, so the game moves to a thread of its
own:

```cpp
#include "bpr/bpr.h"
#include "bpr/platform.h"
#include <cstdlib>

static std::atomic<bool> g_game_done{false};
static int game_done() { return g_game_done.load(); }

int main(int argc, char** argv) {
    // ... argument parsing and PspRuntime setup as now, without rt.host.init_window ...
    int code = 0;
    // before the window: its thread calls psp_ctrl_set and psp_display_read from the start
    psp_mem.ram = rt.ram.data(); psp_mem.vram = rt.vram.data(); psp_mem.scratch = rt.spad.data();
    psp_gfx_host host{gfx_call, gfx_wait_vblank, gfx_ctrl, &rt};
    psp_gfx_init(&host);
    const bool window = !headless && bpr_window_open("PSPRecomp-AutoToolkit Runtime", 0) == 0;
    auto game = [&] {
        if (bpr_backend.init(480, 272) == 0) psp_render_use(&bpr_backend);  // else: software
        psp_register_game_symbols(rt);
        code = rt.run(PSP_GAME_ENTRY, PSP_GAME_GP);
        g_game_done = true;
    };
    if (window) {
        std::thread t(game);        // see the note on stack size below
        bpr_window_run(game_done);
        if (!g_game_done) std::_Exit(0);    // window closed while the game runs
        t.join();
    } else {
        game();
    }
    return code;
}
```

- `bpr_window_open` comes before `bpr_backend.init`, so the backend draws on the window's GPU
  device. With `--headless` there is no window and `init` makes a device of its own.
- The runtime runs guest threads inline on the host's stack (`sceKernelStartThread` calls the
  entry directly), so the game's thread needs a large stack. `std::thread` cannot set one; on
  Windows, `_beginthreadex(nullptr, 64u << 20, ...)` can, and `SDL_CreateThreadWithProperties`
  with `SDL_PROP_THREAD_CREATE_STACKSIZE_NUMBER` works everywhere SDL does.
- `gfx_wait_vblank` can stop the game once the user closes the window: when `bpr_window_closed()`
  is nonzero, set `g_gfx_cpu->running = false`.
- `psp_window.cpp`'s `present_vram` and `pump_messages` are no longer needed. On Windows audio can
  stay on its `waveOut` code; elsewhere it moves to `bpr_audio_start(44100, 1024, fill)`, whose
  `fill` pulls from a buffer that `sceAudioOutputBlocking` pushes into (see
  [Linux and macOS](#linux-and-macos)).
- BPR is a CMake project that fetches SDL3, miniz, bcdec and Basis Universal on its first
  configure. Build it with `BPR_PSPRECOMP_DIR` set to this library's folder and link `baiser`:

```cmake
add_subdirectory(path/to/BaiserPortableGE ge)
set(BPR_PSPRECOMP_DIR ${CMAKE_SOURCE_DIR}/path/to/BaiserPortableGE CACHE PATH "" FORCE)
set(BPR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(path/to/BaiserPortableRenderer baiser)
target_link_libraries(recompiled_psp PRIVATE baiser psprecomp)
```

BPR's own [usage guide](https://github.com/vVKamiVv/BaiserPortableRenderer/blob/main/docs/usage.md)
covers its options (resolution, MSAA, texture packs) and `BPR_CHECK=1`, which compares each GPU
frame with the software rasterizer's.

## Linux and macOS

The runtime's PSP side is Windows-only in three places. Step 4 removes them, with the changes
listed under each:

- **The window.** `psp_window.cpp` uses Win32 throughout: `CreateWindowA` and `StretchDIBits` for
  the picture, `joyGetPosEx` for the gamepad, `waveOut` for sound. BPR's SDL3 layer
  (`bpr/platform.h`) gives the window, gamepads and audio on Windows, Linux and macOS, drawing
  with Metal on macOS and Vulkan on Linux. `psp_window.cpp` includes `<windows.h>` unguarded, so
  off Windows it leaves the build, and with it `PspHostPlatform`: `~PspRuntime` stops calling
  `host.shutdown()`, and the audio mixer (`PspAudioMixer`, `psp_audio_mixer.cpp`) pushes into a
  buffer that `bpr_audio_start`'s `fill` pulls from, in place of `host.play_audio_pcm16`, which it
  calls in `output_samples` (`sceAudioOutput*`) and `bgm_decode_frame` (the MP3 and Atrac
  streams); `dispatch_hle` also calls it after `__sceSasCore`. (Its MP3/AAC/ATRAC3+ decoding uses
  Windows Media Foundation, which needs a replacement off Windows of its own.)
- **The build.** `psp_recomp_pipeline.py` calls `g++ ... -luser32 -lgdi32 -lwinmm -o
  recompiled_psp.exe` directly. The `CMakeLists.txt` it writes puts those libraries under
  `if(WIN32)` but lists `psp_window.cpp` in `add_executable` unconditionally. Building through that
  CMake file works on all three once `psp_window.cpp` is dropped from `add_executable` (or kept
  under `if(WIN32)` for the no-BPR path) and the lines from step 1 and step 4 are added.
- **The main thread.** macOS requires the window on the main thread, and the runtime runs the
  game there, pumping messages inside `sceDisplayWaitVblankStart`. With step 4 the game runs on a
  thread of its own and `bpr_window_run` keeps the main thread, as BPR expects.

The rest of `psp_runtime.cpp` and the recompiled code are portable as they stand (`memcpy`,
`std::bit_cast`, `__builtin_bswap32`, a little-endian host). This library has no
platform-specific code; its tests pass with MSVC and MinGW GCC on Windows, and Linux and macOS
builds are not yet tested.

## Licences

This library is MIT, like the toolkit. BPR is MPL-2.0: its files stay under that licence, and
code that only links it can keep its own.
