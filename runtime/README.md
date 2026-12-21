# Vampire Rain runtime

Host program that runs the XenonRecomp output of Vampire Rain (Xbox 360) on
Windows. It loads the game's executable into a 4 GB guest address space,
provides the 191 Xbox 360 kernel/XAM functions the game imports, and calls the
game's entry point.

## Building

Use `build.ps1` in the repository root - it extracts the disc, decrypts the
executable, runs XenonRecomp and builds this project (see the main README).
To rebuild after changing the runtime only:

```
cmake --build runtime\build
```

(from a *x64 Native Tools Command Prompt*, or run `build.ps1` again - it skips
the steps that are already done). CMake options: `RECOMP_DIR`,
`XENONRECOMP_DIR`, `FFMPEG_DIR`, `IMGUI_DIR` (Dear ImGui source; leave it unset or set `-DVR_OVERLAY=OFF` to build without the in-game menu) and `VR_ARCH` (default `x86-64-v3` = AVX2; use
`x86-64-v2` on older CPUs).

## Run

The build copies `VampireRain.exe` (and the shader compiler DLLs) into the
project folder; start it there. It's a normal window program with no console.

```
VampireRain.exe --no-launcher --verbose --console
```

Options: `--launcher` / `--no-launcher`, `--data <dir>` (saves and settings,
default `userdata`), `--game <dir>`, `--xex <file>`, `--verbose` (detailed
log: per-frame statistics, network, system messages), `--console` (show the
log in a console window), `--trace` (every implemented kernel call - very
large), `--software-gpu`, `--logic-fps 30|60` (game logic rate; 60 is
experimental, see `src/logic_rate.h`).

The log is written to `runtime.log` (the previous run's to `runtime.prev.log`).
Without `--verbose` it holds startup, settings, warnings and errors only.

## Source map

| File | What it does |
|---|---|
| `src/main.cpp` | Startup, argument parsing, crash handler |
| `src/platform.*` | Detects Wine/Proton and the Steam Deck (Deck defaults, log hints) |
| `src/memory.*` | 4 GB guest reservation, on-demand commit, guest heaps |
| `src/xex_loader.*` | Loads the XEX image, fills the function table, resolves imports and kernel variables |
| `src/thread.*` | Guest threads (stack, KPCR, KTHREAD, context), calling guest code from host threads |
| `src/objects.*` | Events, semaphores, timers, handles, waiting |
| `src/xboxkrnl.cpp` | Kernel functions: memory, threads, sync, TLS, critical sections, strings, time, XEX |
| `src/kernel_file.cpp` + `src/vfs.*` | File I/O; maps `game:\`, `d:\`, `\Device\Cdrom0` to the disc folder |
| `src/mods.*`, `src/sound_mods.*`, `src/mod_patch_format.h` | Mods folder: data patches, replacement files (`mods\files`, looked up by `vfs`), sound recording and replacement (hooked into `xma.cpp`), and the patch file parser shared with `vr_tool patch` |
| `src/format.cpp` | `sprintf` / `vsprintf` / `_vsnprintf` / `DbgPrint` over guest varargs |
| `src/xam.cpp` | Controller input (XInput), user profile, UI, content, network (offline) |
| `src/achievements.*` | Achievement list from the XEX's title resource (XDBF), unlocks from `XUserWriteAchievements` (XGI message 0xB0008 in `net.cpp`), saved to `<data>/achievements.txt`; the popup and Achievements tab are in `overlay.cpp` |
| `src/video.cpp` + `src/gpu.cpp` | `Vd*` functions, the GPU command processor, vblank (60 Hz, 120 Hz in 60 fps logic mode) |
| `src/d3d12/` | The Direct3D 12 renderer: draws, EDRAM emulation, textures, in-between frames, shader cache |
| `src/raster.cpp` | Software renderer (slow; the fallback, and a reference for checking the other) |
| `src/shader_translator.*` | Xbox 360 shader microcode to HLSL |
| `src/logic_rate.*` | Experimental 60 fps game logic: vblank rate, timing fixes held at their 60 fps values, and a finder that counts the game's reads of frame-rate values with data breakpoints |
| `src/net.cpp` | The game's network calls (sockets, XNet, QoS, sessions) over LAN, or over the internet tunnel |
| `src/net_tunnel.*` | Internet play: the game's traffic over one UDP port, virtual addresses, relaying, UPnP |
| `tools/relay/` | `VampireRainRelay` (passes packets between players) and `tunnel_test` (tests for the tunnel, run with `tunnel_test.sh`) |
| `src/audio.cpp` + `src/xma.cpp` | XAudio driver callback at console rate, XAudio2 output, XMA contexts and decoding |
| `src/stubs.cpp` | **Generated** logged stubs for the 9 imports not implemented yet |
| `src/guest_checks.h` | Force-included into generated code: reports indirect calls to unknown functions |
| `tools/gen_stubs.py` | Regenerates `stubs.cpp` after you implement more functions |

To implement a stubbed import, add `GUEST_IMPORT(Name) { ... RETURN(value); }`
to any source file (arguments: `ARG32(0)`, `ARG32(1)`, ... — the 9th and later
come from the stack automatically), then run `python tools/gen_stubs.py`.

## Debugging aids built in

- **Crash handler**: a bad memory access prints the *guest* address, e.g.
  `CRASH: segfault at guest address 00000010` = a null pointer + 0x10.
- **Unknown indirect calls**: `indirect call to XXXXXXXX ... has no recompiled
  function` — that address is code XenonRecomp didn't find. Add it to
  `functions` in `vampirerain.toml` and re-run XenonRecomp.
- **Deadlock hint**: a thread stuck >10 s on a critical section logs which
  thread holds it.
- The null page (guest 0x0000-0xFFFF) is never mapped, matching the console.

## Status

The game runs: Direct3D 12 graphics (with a software renderer as fallback),
sound (XMA decoding, XAudio2 output), saves, achievements, controller, keyboard
and mouse input, and multiplayer over LAN or the internet.

At startup the renderer goes through the GPUs in the order Windows lists them
and uses the first with Direct3D 12 and rasterizer ordered views. The log names
the one it uses, and says why any before it were passed over.

## Not done yet

- **Voice chat**: the four `XamVoice*` functions are stubs, so the game sees no
  headset. What is known from the recompiled code, for whoever implements it:
  - `XamVoiceCreate(user, 15, handle*)`, `XamVoiceSubmitPacket(handle,
    direction, packet*)` with direction 0 = play and 1 = record.
  - The packet: `+0` status (0x103 while pending), `+4` bytes done, `+8` buffer,
    `+12` buffer size, `+20` format (1 = 4-bit samples, 0 = 16-bit PCM).
  - The 4-bit samples look like G.726 ADPCM (encoder step in `sub_824EC360`),
    first sample in the low half of each byte.
- **60 fps game logic**: which of the game's timing values have to change isn't
  known (see the main README).
- **SEH unwinding** (`RtlUnwind`, `RtlCaptureContext`, `__C_specific_handler`):
  stubs.
- **Points and lines in the software renderer** (the Direct3D 12 one draws them,
  points as single pixels; no visible point draws have been seen in the game).
- `NtSuspendThread` on *another running* thread is only counted, not enforced.
