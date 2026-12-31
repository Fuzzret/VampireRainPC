# Notes for native Linux and macOS ports

Linux (x86-64) has a native build, made with `build.sh`; its own code is in
`runtime/src/linux`. macOS has none: those notes come from reading the code, and
**nothing here has been compiled or run on macOS**.

## What should carry over

- The recompiled game code is C++ built with Clang, with vector instructions
  written through [simde](https://github.com/simd-everywhere/simde).
  XenonRecomp's `ppc_context.h` already has ARM64 versions of the two things
  simde doesn't cover (floating-point control flags and the cycle counter).
- The kernel, file, memory, thread, object and XAM code is mostly standard C++
  with `#ifdef _WIN32` around the system calls.
- Networking (`net.cpp`, `net_tunnel.cpp`) already has a sockets branch.
- FFmpeg (XMA decoding) has a non-Windows branch in `CMakeLists.txt`.
- The software renderer (`raster.cpp`) has no platform code. Without a window,
  `presenter.cpp` saves frames as `.ppm` files, which is enough to see whether a
  first build works.

## How each part is done

| Part | On Windows | On Linux |
|---|---|---|
| Graphics | Direct3D 12 (`src/d3d12`), using rasterizer ordered views for EDRAM | The same code on vkd3d-proton's native libraries, which need `VK_EXT_fragment_shader_interlock`. No DXGI: the swap chain comes from vkd3d-proton's own interface (`linux/d3d12_port.*`) |
| Shader compiler | dxcompiler.dll or d3dcompiler_47 | libdxcompiler.so (`linux/dxc_port.cpp`) |
| Window, controller, keyboard, mouse | Win32, XInput, raw input | SDL3 (`linux/sdl_window.*`). Key bindings are saved as Windows virtual-key codes everywhere |
| Menu | Dear ImGui with its Win32 and DX12 backends | The same DX12 backend, and input from `linux/sdl_window.cpp` |
| Launcher | Win32 dialogs (`settings.cpp`) | None; the in-game menu covers it |
| Game audio, voice chat | XAudio2, WASAPI | SDL3 |
| Replacement textures | WIC | SDL3 (PNG, BMP) and the shared DDS loader |
| Updates, setup program | WinHTTP, `tools/setup` | libcurl (loaded at run time), `tools/setup/linux`, packed by `make_setup.sh` with Zig as the compiler |
| 60 fps finder, `camtrace` | x86 debug registers through the Windows API | None; the menu says when reads can't be counted |

Without a display, or with `VR_SAVE_FRAMES` set, `presenter.cpp` saves frames as
`.ppm` files. `VR_ALLOW_CPU_VULKAN=1` lets the renderer use a Vulkan driver that
runs on the processor (Mesa's llvmpipe), which is slow but works for testing.

## macOS

Everything above, plus:

- **Apple Silicon (ARM64)**. `CMakeLists.txt` passes x86 `-march` levels
  (`VR_ARCH`), which must go. `video.cpp` and `xboxkrnl.cpp` use `_mm_pause`,
  and `util.cpp` includes the x86 intrinsics header. The crash handler in
  `main.cpp` reads the x86 `REG_RIP` register.
- **Memory order.** ARM reorders memory accesses more freely than x86 or the
  way this runtime has been tested. The console's PowerPC is also weakly
  ordered and the game has its own barriers, but check that the recompiled
  `sync`/`lwsync` instructions and the runtime's shared structures really order
  memory on ARM. This is the likeliest source of rare, hard-to-find crashes.
- **16 KB pages.** `memory.cpp` assumes 4 KB when committing guest memory.
- **No `memfd_create`**; use `shm_open` for the physical memory views.
- **Windows on the main thread.** The window now lives on its own thread
  (`PresenterInit`), which macOS doesn't allow.
- **Graphics.** MoltenVK, or a Metal backend. Check early that the GPU and
  driver offer the equivalent of rasterizer ordered views (Metal's raster order
  groups).

An easier first step on a Mac may be to run the Windows build under a
compatibility layer such as CrossOver or Apple's Game Porting Toolkit. That has
not been tried.

## Legal

A port changes nothing about the game's content: every player still builds from
their own disc, and no game code or data goes into the repository or a release.
