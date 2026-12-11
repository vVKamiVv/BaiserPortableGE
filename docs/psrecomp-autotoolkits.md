# Using BaiserPortableGE in PSRecomp-AutoToolkits

This note shows how to replace the GE in the PSP runtime of
[PSRecomp-AutoToolkits](https://github.com/Vorlain/PSRecomp-AutoToolkits) (`psp/runtime/`, checked
at commit e7f6189) with this library. It also shows how to draw on the GPU and replace the
runtime's window with [BaiserPortableRenderer](https://github.com/vVKamiVv/BaiserPortableRenderer)
(BPR), which is optional.

## The two libraries

- **BaiserPortableGE** (this repository) is a C11 static library. It runs the PSP's GE display
  lists, implements the `sceGe*` and `sceDisplay*` calls, and draws with a software rasterizer
  into guest VRAM. It has no CPU emulation, threads or NID table of its own: the host runtime
  gives it memory and forwards the calls to it.
- **BaiserPortableRenderer (BPR)** is a separate CMake project. It has two parts: a GPU render
  backend (`bpr_backend`, in `bpr/bpr.h`) that this library passes each primitive to, and an SDL3
  platform layer (`bpr/platform.h`) with a window, keyboard and gamepad input, and audio output.

Terms used below:

| Term | Meaning |
|---|---|
| GE | The PSP's graphics engine. It runs display lists: command buffers the game writes into guest memory. |
| HLE call | A PSP system function that the runtime implements in C++ (`PspRuntime::dispatch_hle`) instead of running the PSP's own code. |
| Guest memory | The PSP's RAM, VRAM and scratchpad, as the game sees them. |
| Software rasterizer | This library's CPU renderer. BPR checks its GPU output against it. |

## What the runtime does today

The runtime has a GE of its own: class `PspGeGpu` (`psp_ge_gpu.h`, `psp_ge_gpu.cpp`), held as the
member `PspRuntime::gpu`. `PspGeGpu` draws into `rt.vram` on the CPU. In `dispatch_hle`
(`psp_runtime.cpp`):

- `sceGeListEnQueue` and `sceGeListEnQueueHead` call `gpu.enqueue_list`, which runs the list
  before it returns.
- `sceGeListUpdateStallAddr` calls `gpu.execute_list` with a list address of 0, so it runs no
  commands.
- `sceGeListSync` and `sceGeDrawSync` return 0.
- `sceGeSetCallback` has no branch: it reaches the final `else`, which returns 0.
- `sceDisplaySetFrameBuf` and `sceDisplayWaitVblankStart`/`StartCB` copy VRAM to a GDI window
  through `PspHostPlatform` (`psp_window.cpp`).

After the changes below, this library takes `PspGeGpu`'s place. Its software rasterizer draws
into the same `rt.vram`, and it runs the game's GE signal and finish callbacks. With BPR, the
library passes primitives to BPR's GPU backend, and BPR's window can replace `psp_window.cpp`.

## Steps

1. [Build the library with the runtime.](#1-build)
2. [Give the library the runtime's memory and a host.](#2-memory-and-the-host)
3. [Forward the sceGe and sceDisplay calls.](#3-forward-the-calls)
4. [Replace `psp_window.cpp` with BPR's window](#4-bprs-window-in-place-of-psp_windowcpp), or keep
   it as [Without BPR's window](#without-bprs-window) describes.

## 1. Build

The library is four C11 source files (`src/ge.c`, `src/display.c`, `src/render.c`, `src/mem.c`)
and the headers in `include/psprecomp/`. Its CMake target is `psprecomp`; the file it builds is
named `baiser_ge`.

**With CMake.** `psp_recomp_pipeline.py` (`build_project`) writes a `CMakeLists.txt` into the
output folder but does not run it. Add these lines to that file. The pipeline overwrites the file
on every run, so make the change in the string in `build_project` that writes it:

```cmake
project(RecompiledPSP C CXX)                  # was CXX only; the library is C
add_subdirectory(path/to/BaiserPortableGE ge)
target_link_libraries(recompiled_psp PRIVATE psprecomp)   # the library's target name
```

**With the pipeline's `g++` command.** `build_project` builds the executable by running `g++`
directly. For that path, compile the four files as C and add the four object files to the `g++`
command:

```sh
gcc -std=c11 -O2 -ffp-contract=off -Ipath/to/BaiserPortableGE/include -c \
    path/to/BaiserPortableGE/src/ge.c path/to/BaiserPortableGE/src/display.c \
    path/to/BaiserPortableGE/src/render.c path/to/BaiserPortableGE/src/mem.c
```

`-ffp-contract=off` stops GCC and Clang from fusing a multiply and an add into one FMA
instruction, which changes the software rasterizer's results. BPR compares its GPU output with
the software rasterizer's bit for bit, so the flag is needed whenever BPR is used. The library's
`CMakeLists.txt` sets it for GCC and Clang.

**Including the headers from C++.** `ge.h`, `mem.h` and `render.h` declare their functions inside
`extern "C"`, so C++ files include them directly.

**Removing `PspGeGpu`.** Take `psp_ge_gpu.cpp` out of the pipeline's file list (`rt_files`), its
`g++` command and the generated `add_executable`. In `psp_runtime.h`, remove
`#include "psp_ge_gpu.h"` and the `gpu` member. Two other lines use `gpu` and go too:

- `~PspRuntime` calls `gpu.write_audit_report("ge_render_audit.txt")`.
- `main.cpp`'s `--ge-audit` option sets `rt.gpu.audit_enabled`.

The library's replacement for the audit report is `psp_ge_dump_stats(FILE*)`. It prints the
number of lists, commands and vertices, the primitives by type, and every command the library
does not decode.

## 2. Memory and the host

Put the code from this section and from section 3 in `psp_runtime.cpp`, where `dispatch_hle` is.

`PspRuntime` holds the PSP's three memory regions as `std::vector<uint8_t>`: `ram`, `vram` and
`spad`. Its constructor sizes them to the PSP's sizes and nothing resizes them, so their `data()`
pointers stay valid for the runtime's lifetime. The library reads and writes guest memory through
the global `psp_mem`, whose three pointers `gfx_attach` (below) points at those vectors. The
library never frees them: `psp_mem_free()` frees only what `psp_mem_init()` allocated.

The library asks the host for three things through a `psp_gfx_host` struct. Any member may be
NULL.

| Member | When the library calls it | What this runtime does in it | If NULL |
|---|---|---|---|
| `call(user, func, a0, a1, a2)` | To run a game's GE signal or finish callback (registered with `sceGeSetCallback`) | Runs `func` on a copy of the calling `PspCpu`, as `sceKernelStartThread` already does | The callbacks are counted and dropped |
| `wait_vblank(user)` | In every `sceDisplayWaitVblank*` call | Counts the frame, waits until the next 1/59.94 s, returns 1 | One vblank is counted, with no wait |
| `ctrl(user, buttons, ax, ay)` | When BPR's window reports input, on the window's thread | Stores the buttons and stick for the `sceCtrl*` calls | Input is dropped |

```cpp
#include "psprecomp/ge.h"
#include "psprecomp/mem.h"
#include "psprecomp/render.h"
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

// Declared in psp_runtime.h. main.cpp calls it once, after creating rt and before rt.run.
void gfx_attach(PspRuntime& rt) {
    psp_mem.ram     = rt.ram.data();    // 32 MB at 0x08000000
    psp_mem.vram    = rt.vram.data();   //  2 MB at 0x04000000, and its mirrors up to 0x047FFFFF
    psp_mem.scratch = rt.spad.data();   // 16 KB at 0x00010000
    psp_gfx_host host{gfx_call, gfx_wait_vblank, gfx_ctrl, &rt};
    psp_gfx_init(&host);                // copies host, resets the GE and the display
}
```

`gfx_call`, `gfx_wait_vblank` and `gfx_ctrl` are `static`, so `main.cpp` cannot name them;
`gfx_attach` is the one function it calls. Add `void gfx_attach(PspRuntime& rt);` to
`psp_runtime.h` after the `PspRuntime` class, and call `gfx_attach(rt);` in `main.cpp` before
`rt.run(...)`.

### CPU reads and writes to VRAM

This subsection applies only with BPR's GPU backend. Without BPR, the software rasterizer draws
straight into `rt.vram`, the software backend ignores these reports, and none of this is needed.

BPR's GPU backend keeps each picture on the GPU and copies it into guest VRAM only when something
reads VRAM. It must hear about every CPU access to VRAM before the access happens. Today
`PspCpu::read8` to `write32` go straight through `translate_ptr` and report nothing. The library's
`psp_read*` and `psp_write*` report VRAM accesses to the backend, map the VRAM mirrors
(0x04000000-0x047FFFFF) onto the 2 MB of VRAM, and count accesses to unmapped addresses in
`psp_mem_bad_access` (printing the first 32 to stderr). Replace the six accessors in
`psp_runtime.cpp` with:

```cpp
uint8_t  PspCpu::read8 (uint32_t a) const { return psp_read8(a); }
uint16_t PspCpu::read16(uint32_t a) const { return psp_read16(a); }
uint32_t PspCpu::read32(uint32_t a) const { return psp_read32(a); }
void PspCpu::write8 (uint32_t a, uint8_t  v) { psp_write8(a, v); }
void PspCpu::write16(uint32_t a, uint16_t v) { psp_write16(a, v); }
void PspCpu::write32(uint32_t a, uint32_t v) { psp_write32(a, v); }
```

Host code that reads or writes VRAM through a pointer from `translate_ptr` reports the access
itself, before it happens: `psp_render_vram_access(addr, size, 1)` before a write,
`psp_render_vram_access(addr, size, 0)` before a read. In `psp_runtime.cpp` this applies to any
`translate_ptr` access that can land in VRAM, for example `sceIoRead` reading a file into a VRAM
buffer.

## 3. Forward the calls

`dispatch_hle` picks a branch by the import's name. Add the function `dispatch_gfx` below. It
handles every sceGe and sceDisplay call the library implements: it reads the arguments from
`$a0`-`$a3` (`cpu.r[4]`-`cpu.r[7]`), writes the result to `$v0` (`cpu.r[2]`), and returns false
for any other name. Call it first in `dispatch_hle`:

```cpp
void PspRuntime::dispatch_hle(const PspImportEntry& imp, PspCpu& cpu) {
    const std::string& fn = imp.name;
    if (dispatch_gfx(fn, cpu)) return;
    // ... the existing branches ...
```

Then delete the existing branches it replaces: `sceGeEdramGetAddr`, `sceGeEdramGetSize`,
`sceGeListEnQueue`/`EnQueueHead` (`gpu.enqueue_list`), `sceGeListUpdateStallAddr`
(`gpu.execute_list`), `sceGeListSync`/`sceGeDrawSync`, `sceDisplaySetFrameBuf` and
`sceDisplayWaitVblankStart`/`StartCB`.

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

On the PSP, the GE's signal and finish callbacks are interrupts that arrive soon after the list
reaches the command that raises them. This runtime has no interrupt model, so `dispatch_gfx` runs
them through `psp_ge_callbacks()` right after each call; that is the nearest equivalent. When a
callback makes its own graphics calls, they come back through `dispatch_gfx`, and that nested
`psp_ge_callbacks()` returns at once. Callbacks raised by those calls run after the current
callback returns, in the outer `psp_ge_callbacks()`. If the runtime later delivers interrupts, it
calls `psp_ge_callbacks()` there instead.

### Limits

- A list runs inside the enqueue call until it reaches END, FINISH or its stall address.
  `sceGeListUpdateStallAddr` runs it on to the new stall address. As a result,
  `sceGeListSync` and `sceGeDrawSync` return 0 at once.
- `sceGeBreak` and `sceGeContinue` return 0 and do nothing.
- `sceGeListEnQueueHead` behaves like `sceGeListEnQueue`.
- The fourth argument of the enqueue calls (`PspGeListArgs`) is not read.

### Without BPR's window

The branches that `dispatch_gfx` replaces were the only callers of two functions in
`psp_window.cpp`: `present_vram` showed the picture, and `pump_messages` processed window
messages and reported when the user closed the window. Separately, the `sceCtrl*` branch reads
input from `host.poll_controller()`. To keep the GDI window working without step 4:

- In `dispatch_gfx`, in the `sceDisplaySetFrameBuf` branch, set the window's framebuffer before
  calling `psp_display_set_frame_buf`, as the old branch did:
  `cpu.rt->host.fb_addr = a[0]; cpu.rt->host.fb_stride = (int)a[1]; cpu.rt->host.fb_pixel_format = (int)a[2];`
- In `gfx_wait_vblank`, call `rt->host.present_vram(rt->vram.data(), PspRuntime::VRAM_SIZE)`.
  When `rt->host.pump_messages()` returns false, set `g_gfx_cpu->running = false`, as the old
  `sceDisplayWaitVblankStart` branch did.
- Leave the `sceCtrl*` branch on `host.poll_controller()`. Only BPR's window calls `gfx_ctrl`.

With BPR's window (step 4), the branch for `sceCtrlReadBufferPositive`,
`sceCtrlPeekBufferPositive` and `sceCtrlReadBufferNegative` takes its input from `g_buttons` and
`g_stick` instead of `host.poll_controller()`:

```cpp
const uint16_t stick = g_stick;
PspPadState st{g_buttons, (uint8_t)stick, (uint8_t)(stick >> 8)};
```

## 4. BPR's window in place of `psp_window.cpp`

BPR's SDL3 window shows the game's front buffer, reads keyboard and gamepad input, and presents
through SDL's GPU API on Direct3D 12, Vulkan or Metal. The window must run on the process's main
thread (macOS requires this), so the game moves to a thread of its own. `main.cpp` becomes:

```cpp
#include "psp_runtime.h"
#include "recompiled_game.h"
#include "bpr/bpr.h"
#include "bpr/platform.h"
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <thread>

static std::atomic<bool> g_game_done{false};
static int game_done() { return g_game_done.load(); }

int main(int argc, char** argv) {
    // ... argument parsing and PspRuntime setup as now, without rt.host.init_window ...
    int code = 0;
    // before the window: its thread calls psp_ctrl_set and psp_display_read from the start
    gfx_attach(rt);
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

- **Order.** `bpr_window_open` runs before `bpr_backend.init`, so the backend draws on the
  window's GPU device. `bpr_backend.init` and any BPR options run on the game's thread, before the
  game draws. With `--headless` there is no window; `init` creates a GPU device of its own and
  draws without showing anything. If `init` fails, the library's software rasterizer keeps
  drawing.
- **Stack size.** The runtime runs guest threads on the host's stack: `sceKernelStartThread`
  calls the thread's entry function directly. Recompiled code therefore nests deeply on whichever
  host thread runs the game, so that thread needs a large stack. `std::thread` cannot set a stack
  size. On Windows, `_beginthreadex(nullptr, 64u << 20, ...)` can. On every platform SDL supports,
  `SDL_CreateThreadWithProperties` with `SDL_PROP_THREAD_CREATE_STACKSIZE_NUMBER` can; BPR links
  SDL3, so its headers are available. 64 MB is a starting value, not a measured need. psprecomp
  (the runtime this library's code comes from) gives each guest thread 16 MB of stack, and this
  runtime runs every guest thread it starts on the one host thread that runs the game. If a game
  overflows the stack, raise the value.
- **Closing the window.** When the user closes the window while the game runs, `bpr_window_run`
  returns and `std::_Exit(0)` ends the process at once. Destructors do not run, so `~PspRuntime`
  does not close the files in `open_files`, and data the game wrote through `sceIoWrite` but the C
  library has not yet flushed is lost. Setting `cpu.running = false` (what the runtime does today
  when its window closes) is not a reliable way to stop the game first: `PspCpu::call` and
  `call_import` return at once when `running` is false, but the generated code calls known
  functions directly and never checks `running`, so a game loop can keep spinning and
  `t.join()` would never return.
- **Audio.** `present_vram` and `pump_messages` are no longer called. `PspAudioMixer` still sends
  sound to `host.play_audio_pcm16` (the `waveOut` code in `psp_window.cpp`). On Windows, that code
  can stay, but `play_audio_pcm16` returns at once while `host.headless` is true, and only
  `init_window` clears that flag. Since `main` no longer calls `init_window`, set
  `rt.host.headless = headless;` before `rt.run`. Off Windows, sound goes through
  `bpr_audio_start`; see [Linux and macOS](#linux-and-macos).
- **Building BPR.** BPR builds only through CMake (3.20 or later, with a C11 and a C++17
  compiler), so this step needs the CMake path from step 1, not the pipeline's `g++` command. Its
  first configure downloads SDL3, miniz, bcdec and Basis Universal. Set `BPR_PSPRECOMP_DIR` to
  this library's folder, so BPR builds against this library's headers, and link `baiser`. These
  lines replace the ones from step 1:

```cmake
project(RecompiledPSP C CXX)
add_subdirectory(path/to/BaiserPortableGE ge)
set(BPR_PSPRECOMP_DIR ${CMAKE_SOURCE_DIR}/path/to/BaiserPortableGE CACHE PATH "" FORCE)
set(BPR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(path/to/BaiserPortableRenderer baiser)
target_link_libraries(recompiled_psp PRIVATE baiser psprecomp)
```

BPR's [usage guide](https://github.com/vVKamiVv/BaiserPortableRenderer/blob/main/docs/usage.md)
documents its options (resolution, MSAA, texture packs) and the `BPR_CHECK=1` environment
variable, which draws every frame with the software rasterizer as well and logs how the GPU's
picture differs.

## Linux and macOS

The toolkit's PSP runtime builds only on Windows today. Four parts tie it to Windows.

- **The window and input.** `psp_window.cpp` includes `<windows.h>` without a platform guard and
  uses Win32 throughout: `CreateWindowA` and `StretchDIBits` for the picture; `joyGetPosEx`,
  XInput and `GetAsyncKeyState` for input; `waveOut` for sound. Step 4 replaces the window and
  input with BPR's SDL3 layer, which runs on Windows, Linux (drawing with Vulkan) and macOS
  (drawing with Metal). Off Windows, take `psp_window.cpp` out of the build. `psp_window.h` stays:
  it defines `PspPadState` and the `PSP_CTRL_*` masks, and `psp_runtime.h` and
  `psp_audio_mixer.cpp` include it. Without `psp_window.cpp`, `PspHostPlatform`'s functions have
  no definitions, so remove each call to them:
  - `rt.host.init_window` in `main.cpp` (step 4 already removes it);
  - `present_vram` and `pump_messages` (step 3 already removes them);
  - `host.poll_controller()` in the `sceCtrl*` branch (use `g_buttons` and `g_stick`, as in
    [Without BPR's window](#without-bprs-window));
  - `host.shutdown()` in `~PspRuntime`;
  - `host.play_audio_pcm16`, called in `PspAudioMixer::output_samples` (`sceAudioOutput*`), in
    `PspAudioMixer::bgm_decode_frame` (`sceAtracDecodeData`, `sceMp3Decode`), and in
    `dispatch_hle` after `__sceSasCore`.

  Send the samples from those three places into a buffer instead, and start BPR's audio with
  `bpr_audio_start(44100, 1024, fill)`. SDL's audio thread calls `fill(stereo, frames)` whenever
  the device needs more, and `fill` copies `frames` stereo frames out of that buffer. The game's
  thread writes the buffer and the audio thread reads it, so it needs a lock or a lock-free ring.
  Neither the toolkit nor BPR provides this buffer. 44100 Hz stereo matches what
  `play_audio_pcm16` plays today; 1024 frames per call is an example value.
- **Music decoding.** `psp_audio_mixer.cpp` also includes `<windows.h>` and the Media Foundation
  headers without a platform guard. `bgm_open_stream` decodes MP3, AAC and ATRAC3+ background
  music with Media Foundation (`decode_with_wmf`). The file does not compile off Windows until
  that part is guarded or replaced. Neither this library nor BPR decodes music, so the toolkit's
  maintainers choose the replacement decoder.
- **The build.** `psp_recomp_pipeline.py` runs `g++ ... -luser32 -lgdi32 -lwinmm -o
  recompiled_psp.exe`, which works only on Windows. The `CMakeLists.txt` it writes links those
  libraries only `if(WIN32)`, but lists `psp_window.cpp` and `psp_audio_mixer.cpp` in
  `add_executable` on every platform. Use that CMake file, with the lines from steps 1 and 4, and
  add `psp_window.cpp` to `add_executable` only `if(WIN32)`.
- **The main thread.** macOS requires the window on the main thread. Today the runtime runs the
  game on the main thread and processes window messages inside `sceDisplayWaitVblankStart`. After
  step 4 the game runs on a thread of its own and `bpr_window_run` keeps the main thread, as BPR
  requires.

The rest of `psp_runtime.cpp` and the generated code use only standard C++20 (`memcpy`,
`std::bit_cast`, `std::filesystem`) and `__builtin_bswap32`, which GCC and Clang provide but MSVC
does not. They assume a little-endian host. This library has no platform-specific code; the only
compiler-specific line is the thread-local variable in `src/mem.c`. The library's tests
(`test_raster` and `test_host`) pass with MSVC and MinGW GCC on Windows; no Linux or macOS build
has been tested.

## Licences

This library and BPR are MPL-2.0; the library's files derived from psprecomp also carry
psprecomp's MIT notice. MPL-2.0 covers each library's own files: the toolkit links them and
keeps its MIT licence, and changes made to the libraries' files are shared under MPL-2.0.
