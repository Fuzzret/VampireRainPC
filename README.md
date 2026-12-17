# VampireRainRecomp

A native Windows version of **Vampire Rain** (Xbox 360, 2007), made by
statically recompiling the game's PowerPC code to C++ with
[XenonRecomp](https://github.com/hedge-dev/XenonRecomp) and running it on a
reimplementation of the Xbox 360 system functions it uses, with Direct3D 12
graphics.

**This repository contains no game code or data.** You need your own copy of
the game disc. The builder reads it, extracts the game files and recompiles
the executable on your computer.

## Features

- Runs at a steady 30 fps, or shows 60, 120, 144 or unlimited frames per
  second: the game still runs at 30 (its logic is tied to it), and the
  renderer blends in-between frames from the last two game frames (this adds
  about one game frame of display delay)
- Direct3D 12 renderer: render resolution up to 4x (5120x2880), FXAA, mipmaps,
  vsync; windowed, borderless window or fullscreen (Alt+Enter switches)
- Other screen shapes: 4:3, 16:10, 16:9, 21:9 and 32:9 (the view widens or
  narrows instead of stretching; set Aspect ratio in the menu)
- Keyboard and mouse, with direct mouse camera control and rebindable keys;
  Xbox controllers work too, with
  adjustable vibration
- Full sound (XMA audio)
- LAN multiplayer through the game's Xbox Live menus: host and join games
  with other PCs on your network
- In-game menu (Esc) for display, control and online settings, drawn inside the
  game window; the settings window from earlier versions is still there with
  `--launcher`
- Mods: replacement textures, sounds and game files (models, levels and so
  on), and patches to the game's data and code (see [Mods](#mods))

## Requirements

- Windows 10 or 11, 64-bit
- A GPU with Direct3D 12 and rasterizer ordered views (most GPUs from 2015 on)
- A CPU with AVX2 by default (run the builder with `-Arch x86-64-v2` for older CPUs)
- A disc image of **Vampire Rain (USA, Europe)**, made from your own disc
- To build:
  - [Git for Windows](https://git-scm.com/download/win)
  - [Visual Studio 2022](https://visualstudio.microsoft.com/) (Community is
    free) or the Build Tools, with these components:
    - Desktop development with C++
    - C++ Clang tools for Windows
    - C++ CMake tools for Windows
- About 15 GB of free disk space, and 30-60 minutes for the first build

## Building

1. Clone or download this repository.
2. Optionally, put your disc image (`.iso`) in the repository folder.
3. Open PowerShell in the repository folder and run:

   ```
   powershell -ExecutionPolicy Bypass -File .\build.ps1
   ```

   If the image isn't in the folder, you'll be asked to pick it, or you can
   give its path with `-Iso "D:\path\to\Vampire Rain.iso"`.

The builder:

1. Finds Visual Studio's Clang compiler, CMake and Ninja.
2. Downloads XenonRecomp and Xenia's FFmpeg (for XMA audio) at tested commits,
   and applies `patches/xenonrecomp.patch`.
3. Builds XenonRecomp and `vr_tool` (disc extraction and executable decryption).
4. Extracts the disc into `Vampire Rain (USA, Europe)\` and checks that it is
   the supported version.
5. Decrypts the game executable into `work\default_dec.xex`.
6. Recompiles it to C++ in `recomp_out\` (with `config\vampirerain.toml`).
7. Builds the game and puts `VampireRain.exe` in the repository folder.

Running it again skips the steps that are already done. Use `-Force` to redo
everything, or `-NoBuild` to stop before compiling the runtime.

Other options:

- `-RecompOpt safe|full|off` picks how much the recompiler may keep the
  emulated CPU's registers in local variables (faster code). `safe` is the
  default; `full` goes further and may be faster still, but is less tested, so
  try it and switch back if anything misbehaves; `off` turns these
  optimizations off. Changing it recompiles the game.
- `-Clean` deletes the intermediate build folders (`recomp_out\`, the build
  folders and `work\default_dec.xex`) once `VampireRain.exe` is built, which
  frees several gigabytes. The next build has to redo those steps.
- `-NoOverlay` builds without the in-game menu and uses the earlier Windows
  dialogs instead.

The `-Clean`, `-Force` and other options keep your `mods` folder; code
patches in `mods\code` are applied each time the game code is recompiled.

The in-game menu uses [Dear ImGui](https://github.com/ocornut/imgui) (MIT
licence), which the builder downloads at a tested commit.

## Playing

Start **VampireRain.exe** in the repository folder. The game starts straight
away; press **Esc** at any time for the menu with display, control and online
settings, which is drawn inside the game window. While it is open, the game
ignores your keys, mouse and controller; Esc or Resume closes it. If you'd
rather set things before the game starts, tick "Open the settings window before
the game starts" in the menu, or start with `--launcher`.

Saves, settings and the shader cache go in `userdata\`. If something goes
wrong, `runtime.log` (and `runtime.prev.log`, from the run before) describe
it; start with `--verbose` for a detailed log, or `--console` to watch it. The first time new
effects appear, their shaders are compiled in the background, so an object may
be missing for a moment. Every shader the game has used is remembered, and all
of them are prepared at startup ("Preparing shaders"), so after that first
encounter they never pop in - including after an update or a graphics driver
change, which makes the startup take longer once.

### Default controls

| Action | Keys |
|---|---|
| Move | W A S D |
| Look / aim | Mouse (I J K L) |
| Shoot / aim | Left / right mouse button |
| A / B / X / Y | Space / C or Left Ctrl / R / E |
| LB / RB | Q / F |
| Start / Back | Enter / Tab |
| Left / right stick click | Left Shift / middle mouse or V |
| D-pad | Arrow keys or 1-4 |
| Menu (settings, controls, quit) | Esc |
| Save textures for modding / reload mods | F11 / F10 |
| Record sounds for modding (on/off) | F9 |

All of these can be changed on the Controls tab of the in-game menu (Esc). Display mode, window size,
frame rate, vsync, anti-aliasing and controls change at once; render
resolution, aspect ratio and player name the next time the game starts.

### Mods

Everything goes in the `mods` folder next to `VampireRain.exe` (made on the
first start):

| Folder | What goes in it | When it's used |
|---|---|---|
| `mods\textures` | Replacement textures | At start, or F10 |
| `mods\sounds` | Replacement sounds (`.wav`) | At start, or F10 |
| `mods\files` | Replacement or extra game files: models, levels, anything on the disc | Each time the game opens the file |
| `mods\patches` | Changes to the game's data (numbers, tables, text) | At every start |
| `mods\code` | Changes to the game's code (instructions) | When you run `build.ps1` again |

`runtime.log` lists every texture, sound, file and patch that was used, and
anything that couldn't be.

#### Texture mods

Replacement textures go in `mods\textures` (next to `VampireRain.exe`; the
folder is made on the first start). Each texture is named by a 16-digit code
worked out from its contents, so a replacement keeps working wherever the game
loads it:

1. In game, press **F11**. The textures drawn in that frame are saved to
   `mods\dump` as `.dds` files named by their code (e.g. `3f2a9c0d1b4e5f60.dds`).
2. Edit or upscale the one you want (any size; a higher resolution is fine)
   and save it into `mods\textures` as `.dds` (BC1/DXT1, BC2/DXT3, BC3/DXT5,
   BC4, BC5, BC7 or 32-bit RGBA) or `.png`, keeping the 16-digit code at the
   start of the name. Anything after it is ignored, so `3f2a9c0d1b4e5f60_brick.png` works.
3. Press **F10** in game to load the folder again, or restart.

Keep the dumped file's colour channels as they are: some textures store data
other than colour (normal maps, masks), and the game reads them as saved.
Render targets (reflections, the screen itself) and cube maps can't be
replaced. `runtime.log` lists each replacement used, and any file that
couldn't be loaded.

#### Game file mods (models, levels and other files)

`mods\files` is laid over the extracted game folder (`Vampire Rain (USA,
Europe)\`): a file at the same path inside it is used instead of the game's,
and a file the game doesn't have is added. Names aren't case-sensitive. For
example, to replace `Vampire Rain (USA, Europe)\<folder>\<file>`, save your
version as `mods\files\<folder>\<file>`. The game folder itself is
never changed, so deleting a file from `mods\files` puts the original back.

To find out which file holds what, start the game with `--list-files`: every
game file it opens is written to `mods\opened_files.txt` in the order it was
first opened, so you can play up to the thing you want to change and look at
the end of the list.

The files are in the game's own formats. This project doesn't include
editors or converters for them: changed files have to be made with tools for
those formats, and kept the same format the game expects.

#### Sound mods

Sounds are replaced by recording them first, the same way as textures:

1. Press **F9** in game (or start with `--record-sounds`). Each sound the
   game plays is saved to `mods\dump\sounds` as a `.wav` named by a 16-digit
   code worked out from the game's own sound data (e.g.
   `5c1d0e9a7b3f2a64.wav`). Press F9 again to stop. Music and long sounds
   that the game streams from the disc in pieces are saved as one file per
   piece.
2. Edit the one you want, or make a new sound, and save it into
   `mods\sounds` as a `.wav` (16-bit or 32-bit float; any sample rate, mono
   or stereo), keeping the 16-digit code at the start of the name, e.g.
   `5c1d0e9a7b3f2a64_scream.wav`.
3. Press **F10** in game to load the folder again (it reloads textures too),
   or restart.

The game still decides when a sound starts, loops and stops, so a replacement
plays for as long as the original: a longer one is cut off and a shorter one
is followed by silence. Keep the length of the recorded file and edit within
it for the best result. A sound that was cut short while recording (because
the game stopped it) is saved again the next time it plays for longer.

#### Patches (data and code)

Patches are text files that change bytes in the game's executable. Data
patches (`mods\patches`) are applied every time the game starts. Code is
different: the game's code was recompiled to C++ when you built the game, so
changing its instructions in memory does nothing. Code patches go in
`mods\code` and are applied to a copy of the executable
(`work\default_mod.xex`) before it is recompiled, so run `build.ps1` again
after adding, changing or removing one (only the recompile and compile steps
run again). The game loads that copy when it exists.

Both use the same format, one change per line, with addresses as shown by a
disassembler such as Ghidra or IDA for `default.xex`:

```
# Lines starting with # or ; are comments.
name = Faster reload

# Bytes to write, in hex, as the console stores them (big-endian):
82012340: 3F 80 00 00

# Only if the bytes there are 3F800000 now (recommended):
82012340: 3F800000 -> 3FC00000

# A typed value (u8 u16 u32 u64 s8 s16 s32 s64 f32 f64):
f32 82012344 = 1.0 -> 1.5
u32 82012348 = 100

# An instruction (mods\code only), here replaced with a nop:
u32 8210ABCC = 0x7C0802A6 -> 0x60000000
```

A file is applied whole or not at all. If an expected value doesn't match, or
an address is outside the executable, none of that file's changes are made:
for data patches `runtime.log` says why and the game starts without it; for
code patches the build stops with the reason. Files are applied in name
order. A data patch that points into the game's code is refused with a note
to move it to `mods\code`. Code patches should keep branches inside the same
function: the recompiler's function list (`config\vampirerain.toml`) isn't
changed by them.

### LAN play

Choose Xbox Live in the game's main menu. Games hosted on one PC show up in
the other PCs' searches. Allow `VampireRain.exe` through Windows Firewall on
private networks; it uses UDP ports 1000 and 3076. Set your name in the
in-game menu (Esc); it is used from the next start.

To try it with two copies on one PC, set `lan_test_instance = 1` in
`userdata\settings.ini` (under `[network]`). Start the second copy with
`VampireRain.exe --data userdata2`, with
`lan_test_instance = 2` in `userdata2\settings.ini`.

## Repository layout

| Path | Contents |
|---|---|
| `build.ps1` | The builder |
| `runtime/` | The PC runtime: Xbox 360 kernel and system functions, Direct3D 12 GPU emulation, audio, input, networking |
| `config/` | XenonRecomp configuration for this game (function bounds, jump tables) |
| `patches/` | Changes to XenonRecomp needed for this game |
| `tools/vr_tool/` | Disc extraction and executable decryption |

## Credits and licenses

- This project's own code: MIT, see [LICENSE](LICENSE)

- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp): the recompiler (MIT)
- [Xenia](https://github.com/xenia-project/xenia): GPU register definitions
  and shader interpreter in `runtime/third_party/xenia` (BSD, see its LICENSE),
  and its FFmpeg fork with the XMA decoder (LGPL), downloaded at build time
- Vampire Rain is © its respective owners. This project is not affiliated
  with or endorsed by them.
