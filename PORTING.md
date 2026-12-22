# Notes for native Linux and macOS ports

There is no native build for either. Today Linux players use the Windows build
under Proton (see the [README](README.md#steam-deck-and-linux)). These notes
record what a port would have to do. They come from reading the code: **nothing
here has been compiled or run on Linux or macOS**, apart from the relay
(`runtime/tools/relay`).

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

## What is missing

| Part | On Windows | What a port needs |
|---|---|---|
| Graphics | Direct3D 12 (`src/d3d12`, about 4,000 lines), using rasterizer ordered views for EDRAM | A second backend, most likely Vulkan with `VK_EXT_fragment_shader_interlock`. `shader_translator.cpp` emits HLSL, which DXC can compile to SPIR-V |
| Window | Win32 (`presenter.cpp`) | SDL or similar |
| Menu | Dear ImGui with its Win32 and DX12 backends (`overlay.cpp`) | The SDL and Vulkan backends; the menu's own input handling is Win32 too |
| Launcher | Win32 dialogs (`settings.cpp`) | Leave it out; the in-game menu covers it |
| Controller, keyboard, mouse | XInput and raw input (`input.cpp`) | SDL. Key bindings are saved as Windows virtual-key codes, so keep those numbers and map to them |
| Game audio | XAudio2 (`audio.cpp`) | SDL or another output; off Windows nothing plays today |
| Voice chat | WASAPI and XAudio2 (`voice.cpp`) | Capture and playback; off Windows the functions report no headset |
| Updates | WinHTTP (`updater.cpp`) | Off elsewhere already |
| Replacement textures | WIC (`d3d12/texture_files.cpp`) | A PNG/DDS loader |
| Setup program, `build.ps1` | Windows only | A shell script doing the same steps |
| 60 fps finder, `camtrace` | x86 debug registers through the Windows API | Optional; the menu already says when reads can't be counted |

## Linux (x86-64)

Start here: the processor is the same, so only the host layer changes.

1. Get a headless build compiling with Clang. Expect errors: the non-Windows
   branches have never been built, and code added since may lack them.
2. Check `memory.cpp`. It reserves 4 GB with `mmap` and maps the 512 MB of
   physical memory three times using `memfd_create`.
3. Check waiting and timing. Windows uses `WaitOnAddress` for the GPU ring and
   critical sections (`video.cpp`, `xboxkrnl.cpp`), and `timeBeginPeriod` for
   fine sleeps.
4. File names: the game comes from a case-insensitive disc. Check that `vfs.cpp`
   finds every file on a case-sensitive file system.
5. Then window, input, audio, and last the graphics backend.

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
