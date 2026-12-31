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
- Experimental 60 fps game logic (off by default; see below)
- Optional frame rate counter (Esc, Settings, **Show frame rate**)
- Direct3D 12 renderer: render resolution up to 4x (5120x2880), FXAA, mipmaps,
  vsync; windowed, borderless window or fullscreen (Alt+Enter switches)
- Other screen shapes: 4:3, 16:10, 16:9, 21:9 and 32:9 (the view widens or
  narrows instead of stretching; set Aspect ratio in the menu)
- Field of view: up to twice as wide as the original while you play
- Optional: skip the logos when the game starts, and unlock all missions
- Keyboard and mouse, with direct mouse camera control and rebindable keys;
  Xbox controllers work too, with
  adjustable vibration, and every menu and setting can be used with a
  controller alone
- Full sound (XMA audio)
- Multiplayer through the game's Xbox Live menus: host and join games with
  other PCs on your network, or with friends over the internet, with
  optional voice chat
- Sharp picture with Windows display scaling: window sizes are real pixels
- In-game menu (Esc) for display, control and online settings, drawn inside the
  game window; the settings window from earlier versions is still there with
  `--launcher`
- Achievements: the game's Xbox 360 achievements are tracked on your PC, pop up
  in the game window as you earn them, and are listed on the Achievements tab
  of the in-game menu (names, descriptions and pictures are read from your own
  copy of the game)
- Downloadable content: the Xbox 360 bonus levels, from your own copies of the
  packages (see [Downloadable content](#downloadable-content))
- Mods: replacement textures, sounds and game files (models, levels and so
  on), and patches to the game's data and code (see [Mods](#mods))

## Installing

The easy way: download the newest `VampireRainRecomp-Setup` zip from
[Releases](https://github.com/Fuzzret/VampireRainPC/releases), extract all of it
and run `VampireRainSetup.exe`. It asks for your disc image and builds the game;
nothing else has to be installed. To update, run the new setup and choose the
folder the game is in: the disc image isn't needed again, and saves, settings
and mods are kept. It also applies code patches in `mods\code`, so run it again
after changing those.

### Updates

A copy installed this way asks GitHub for a newer release when the game starts
and tells you if there is one. To install it, open the menu (Esc), go to
Settings, Updates, and choose Download, then Install: the game closes, setup
builds the new version in the same folder, and you can press Play. Nothing is
downloaded unless you choose it, and the download is checked against the
checksum GitHub publishes. The request to GitHub contains nothing about you or
your game. To turn the check off, untick it there (`check_updates = 0` in
`settings.ini`). Copies built from source, and copies under Proton, don't update
themselves.

The build tools and steps below are only for building from source.

## Requirements

- Windows 10 or 11, 64-bit (or a Steam Deck or Linux PC, see
  [Steam Deck and Linux](#steam-deck-and-linux))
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
- `-Clean` deletes the intermediate build folders (`recomp_out\` and the
  build folders) once `VampireRain.exe` is built, which frees several
  gigabytes. The next build has to redo those steps. The `work` folder stays,
  because the game loads `work\default_dec.xex` every time it starts.
- `-NoOverlay` builds without the in-game menu and uses the earlier Windows
  dialogs instead.

The `-Clean`, `-Force` and other options keep your `mods` folder; code
patches in `mods\code` are applied each time the game code is recompiled.

`make_setup.ps1 -Version <x.y.z>` makes the setup download for players, after
`build.ps1` has run. It downloads its own compiler (llvm-mingw), builds this
project's code into libraries, and packs those with the recompiler and the setup
program (`tools\setup`). No game code goes in: that is recompiled and compiled on
the player's PC.

The in-game menu uses [Dear ImGui](https://github.com/ocornut/imgui) (MIT
licence), which the builder downloads at a tested commit.

## Playing

Start **VampireRain.exe** in the repository folder. The game starts straight
away; press **Esc** at any time for the menu with display, control and online
settings, which is drawn inside the game window. While it is open, the game
ignores your keys, mouse and controller; Esc or Resume closes it. If you'd
rather set things before the game starts, tick "Open the settings window before
the game starts" in the menu, or start with `--launcher`.

Saves, settings, earned achievements (`achievements.txt`) and the shader
cache go in `userdata\`. If something goes
wrong, `runtime.log` (and `runtime.prev.log`, from the run before) describe
it; start with `--verbose` for a detailed log, or `--console` to watch it. The shaders
the game is known to use are prepared before it starts ("Preparing shaders"),
so objects don't pop in while they compile. That takes longer the first time,
and once after an update, a graphics driver change or a new render resolution.
If the game uses one that isn't on the list, an object may be missing for a
moment; it is remembered and prepared from the next start on.

Whenever your saves have changed, the game copies them at its next start to
`userdata\save_backups\<date-time>\` and keeps the newest ten. To go back to
one, open the menu (Esc, Settings, Saves), pick it and choose **Use it**; the
game puts it in place the next time it starts. **Unlock all missions** is in the
same place and also happens at the next start. Your saves at that moment are
backed up first, so either can be undone. By hand: close the game and copy
what's in a backup's folder over `userdata\content\`.

To report a problem, choose **Save a problem report** in the menu (Esc,
Settings, Problems). It puts the logs and settings in a zip in the game's
folder, with your Windows user folder, player name, internet password and
addresses blanked out. Nothing is sent: attach the zip to your report.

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
| Menu (settings, controls, quit) | Esc, or Back + Start on a controller |
| Save textures for modding / reload mods | F11 / F10 |
| Record sounds for modding (on/off) | F9 |

In the menu, a controller works too: the D-pad or left stick moves, A
selects, left / right change a value, LB / RB switch pages, and B or Start goes
back to the game. The player name has an on-screen keyboard (Keyboard...). In
the settings window (`--launcher`), the D-pad moves, A presses, left / right
change a value and Start plays.

All of these can be changed on the Controls tab of the in-game menu (Esc). Display mode, window size,
frame rate, vsync, anti-aliasing and controls change at once; render
resolution, aspect ratio and player name the next time the game starts.

### Downloadable content

Vampire Rain had free bonus levels on Xbox Live. They aren't on the disc and
aren't included here, so you need your own copies of the package files: small
files (about 80 KB) with long names of letters and numbers and no extension.

To install them:

1. Close the game.
2. Open the folder that holds `VampireRain.exe` (the install folder you chose
   in setup).
3. Make a new folder there called `DLC`.
4. Copy the package files into it as they are. Don't rename or unzip them.
5. Start the game. The levels are under **Downloads** in the main menu.

The game unpacks each package into `userdata\content\00000002`. If a level
doesn't appear, `runtime.log` has a line starting with `[dlc]` that says why.
To remove a level, delete its file from `DLC` and its folder and `.title` file
from `userdata\content\00000002`. Updating the game keeps your DLC.

How to finish them:

- **VR Bonus Level 1** (Destroy the Nightwalkers): the red counter at the bottom
  shows how many are left. Come up behind a Nightwalker unseen and press **B**
  (C or Left Ctrl) when *Sneak Attack* appears. One that burns sets others
  close by on fire. Four of the people are human: killing one ends the mission.
- **VR Bonus Level 2** and **DL Trial 02** (Collect all items): the orange
  marks on the radar show where to look. Not every mark has an item you need.
  Press **B** when *Pick Up* appears. The level ends when the counter at the
  bottom reaches 0.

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

### 60 fps game logic (experimental)

Normally the game runs its logic at 30 frames a second and the extra frames
are blended. Setting **Game logic** to **60 fps** in the menu (or
`logic_fps = 60` in `userdata\settings.ini`, or `--logic-fps 60`) makes the
game itself run at 60. The game's time step is changed to 1/60 second and the
camera's turn speed is halved, so things move at their normal speed. It
switches at once, so you can flip back and forth to compare.

If your PC can't make 60 frames a second in a busy place, the game goes back
to 30 there and tries 60 again after a while; without this it would play in
slow motion. Untick **Go back to 30 when too slow** (or set
`logic_fallback = 0`) to turn that off. It never happens in online games.

Checked so far, in the first mission: running, walking and turning, the
start-up logos, the title screen and menus, the opening cutscenes, the camera
flight over the map, conversations without voices and pistol fire are as fast
as at 30 fps.

Also measured: the mission clock and play time, and in LAN games the match
clock, coming back after dying (and the protection after it), and how other
players move. Players at 30 and 60 fps can play together, but everyone needs a
version with these fixes: an older one at 60 fps runs its clocks at double speed.

Known to be wrong or not checked:

- Every mission has been started and played briefly at 60 fps, but later cutscenes
  and other weapons have not been measured. Anything the game counts in frames
  rather than seconds runs twice as fast.

If something runs fast, open **60 fps timing fixes (advanced)** in the
Settings tab, press **Find timing values**, close the menu, play the part that
is wrong for a minute or two, and open the menu again. Tick a value, see
whether the speed is right, and untick it if anything else changes. Ticked
values are saved in `logic60_fixes` in `settings.ini`.

### LAN play

Choose Xbox Live in the game's main menu. Games hosted on one PC show up in
the other PCs' searches. Allow `VampireRain.exe` through Windows Firewall on
private networks; it uses UDP ports 1000 and 3076. Set your name in the
in-game menu (Esc); it is used from the next start.

To try it with two copies on one PC, set `lan_test_instance = 1` in
`userdata\settings.ini` (under `[network]`). Start the second copy with
`VampireRain.exe --data userdata2`, with
`lan_test_instance = 2` in `userdata2\settings.ini`.

### Voice chat

Tick **Voice chat** in the menu (Settings, Online), or set `voice_chat = 1`
under `[network]` in `settings.ini`. It takes effect from the next online
game. You then hear the other players through your speakers or headphones and
they hear your default communications microphone, which is only open during
online games. Everyone who wants to talk or listen needs it on. Use
headphones, or your speakers may be picked up by your microphone.

It has been tested with test tones between two copies on one PC, not yet with
a real microphone. If nobody hears you, `runtime.log` says whether the
microphone could be opened; Windows' privacy settings must let desktop apps
use it.

### Internet play

Everyone who plays turns on **Internet play** in the in-game menu (Esc,
Settings, Online) and restarts the game. All of the game's traffic then goes
through one UDP port (3078 unless you change it), so only that port needs to
be reachable.

- **Hosting**: leave *Address to join* empty. Your router has to let friends
  reach UDP port 3078 on your PC. With *Open the port on my router
  automatically (UPnP)* on, the game asks the router to do it and, if the
  router agrees, the menu shows the address friends should use. Otherwise
  forward UDP port 3078 to this PC in the router's settings, and give friends
  your internet address (search "what is my IP") and the port. Allow
  `VampireRain.exe` through Windows Firewall for public networks too.
- **Joining**: put the host's address in *Address to join*, for example
  `203.0.113.7:3078` (or a name, like `myhost.example.com:3078`). Then choose
  Xbox Live in the main menu and search for games as on a LAN. Joining players
  don't need to open any port.
- **Password**: if the host sets one, everyone needs the same one. Packets
  from players with a different password are ignored.
- Players who joined the same host can reach each other through the host, so
  the host's upload carries everyone's traffic. The game sends little, but the
  host should have a reasonable connection.

**If nobody can open a port**: run the relay, `VampireRainRelay.exe` (built
with the game; it needs no game files), on any PC or server that can keep one
UDP port open, such as a rented server or a friend's PC with the port
forwarded. Everyone, the host included, enters the relay's address as the
address to join. The relay also builds on Linux:

```
g++ -std=c++20 -O2 -pthread -I runtime/src runtime/src/net_tunnel.cpp runtime/tools/relay/relay.cpp -o vr_relay
./vr_relay --port 3078 --password secret
```

To try internet play on one PC, start two copies with their own data folders
(`--data userdata2`) and internet play on, give the second copy port 3079,
and put `127.0.0.1:3078` as its address to join. The same settings are in
`settings.ini` under `[network]`: `internet_play`, `internet_port`,
`join_address`, `internet_password` and `upnp`.

## Steam Deck and Linux

There are two ways: the native build, which is new and experimental, and the
Windows build through Proton (Steam's Wine).

### Native Linux build

So far this has only run on virtual machines without a real graphics card, so
treat it as experimental. It needs:

- 64-bit Linux with glibc 2.38 or later (Fedora 39, Ubuntu 24.04, Debian 13,
  SteamOS 3.6, Bazzite, or newer)
- A graphics card with Vulkan 1.3 and `VK_EXT_fragment_shader_interlock` (AMD
  and Intel: Mesa 23.2 or later; NVIDIA's own driver has it too)
- A disc image of **Vampire Rain (USA, Europe)** and about 10 GB of free space

#### Installing with the setup download

1. Download `VampireRainRecomp-Linux-Setup-<version>.tar.gz` from the
   [releases](https://github.com/Fuzzret/VampireRainPC/releases) page and extract
   it. Nothing else needs to be installed.
2. Run `VampireRainSetup`, choose your disc image and where to install, and press
   Install. Without a window:
   `./VampireRainSetup --iso <disc image> --dir <folder> [--shortcut]`
3. Play with `VampireRain` in that folder, or from the application menu. To have
   it in Steam, use Games > Add a Non-Steam Game.

The game tells you when there is a newer version: menu (Esc), Settings, Updates,
then Download and Install. Setup builds the new version in the same folder and
keeps saves, settings and mods. Nothing is downloaded unless you choose it, and
the download is checked against the checksum GitHub publishes.

#### Building from source

1. Clone this repository and put your disc image in its folder.
2. Run `./build.sh`. It says which packages are missing and how to install them
   on Fedora. On Bazzite, run it in a container of the same Fedora version as the
   system: `distrobox create -n vr -i fedora:$(rpm -E %fedora)`, then
   `distrobox enter vr`.
3. Start `./VampireRain`, outside the container.

A game built from source on a newer system than the one it runs on doesn't start
("version `GLIBC_2.43' not found"); the setup download doesn't have this problem.
Copies built from source don't update themselves.

`./make_setup.sh <version>` makes the setup download, after `build.sh` has run.
It compiles everything with Zig's compiler for an old C library, so it runs on
older systems than the one it was made on; the top of the script lists the extra
packages it needs.

#### What differs from Windows

Everything is in the same places (`userdata`, `mods`, `runtime.log`), and saves
can be copied between the two. There is no settings window before the game
starts, and `.jpg` texture mods are Windows only.

vkd3d-proton (Direct3D 12 on Vulkan) and Microsoft's shader compiler are in
`lib/`, which has to stay next to `VampireRain`.

### Windows build through Proton

1. Build on a Windows PC as above.
2. Copy these from the repository folder to the Deck, keeping them side by side
   in one folder: `VampireRain.exe`, `dxcompiler.dll` and `dxil.dll` (if the
   builder put them there), the `Vampire Rain (USA, Europe)` folder, and
   `work\default_dec.xex` (inside a `work` folder, with `work\default_mod.xex`
   if you use code mods). Copy `userdata\` too to keep your saves, settings and
   achievements, and `mods\` if you use mods.
3. In Steam (desktop mode), use Games > Add a Non-Steam Game, pick
   `VampireRain.exe`, then in its Properties > Compatibility tick "Force the use
   of a specific Steam Play compatibility tool" and pick a recent Proton.
4. Start it from Game mode. Press **Back + Start** together for the menu.

On a Steam Deck, the first run picks fullscreen at 1280x800, the screen's own
aspect ratio and a larger menu (Display > Menu size). Mouse and keyboard
controls stay available for the trackpads, but the built-in controller is
simplest.

The renderer needs rasterizer ordered views. Under Proton they come from the
Vulkan extension `VK_EXT_fragment_shader_interlock`, which AMD's Mesa driver has
from Mesa 23.2 (SteamOS 3.5 and later). Without it the game falls back to its
much slower software renderer; `runtime.log` says which one it uses and why.
Keep `dxcompiler.dll` and `dxil.dll` next to the exe: Wine's own shader compiler
may not handle every shader.

Things to test on a Deck (none of this has been tried on one yet):

- `runtime.log` shows `running under Wine` and does not say "using the
  software renderer"
- The frame rate in a busy scene, at 30 and 60 fps display and 1x render
  resolution
- Back + Start opens the menu; every tab works with the controller alone,
  including the Controls tab and the player name keyboard
- Sound plays without crackling
- LAN play between the Deck and a Windows PC
- Suspending and resuming the Deck while the game runs

## Repository layout

| Path | Contents |
|---|---|
| `build.ps1`, `build.sh` | The builders for Windows and Linux |
| `runtime/` | The PC runtime: Xbox 360 kernel and system functions, Direct3D 12 GPU emulation, audio, input, networking |
| `config/` | XenonRecomp configuration for this game (function bounds, jump tables) |
| `patches/` | Changes to XenonRecomp needed for this game |
| `tools/vr_tool/` | Disc extraction and executable decryption |
| `make_setup.ps1`, `tools/setup/` | The setup program for players and the script that packs it |

## Credits and licenses

- This project's own code: MIT, see [LICENSE](LICENSE)

- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp): the recompiler (MIT)
- [Xenia](https://github.com/xenia-project/xenia): GPU register definitions
  and shader interpreter in `runtime/third_party/xenia` (BSD, see its LICENSE),
  and its FFmpeg fork with the XMA decoder (LGPL), downloaded at build time
- Linux build only, downloaded at build time or installed:
  [vkd3d-proton](https://github.com/HansKristian-Work/vkd3d-proton) (LGPL),
  [SDL](https://libsdl.org) (zlib) and Microsoft's
  [DirectX Shader Compiler](https://github.com/microsoft/DirectXShaderCompiler)
- Vampire Rain is © its respective owners. This project is not affiliated
  with or endorsed by them.
