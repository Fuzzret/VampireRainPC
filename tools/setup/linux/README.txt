Vampire Rain for Linux (VampireRainRecomp @VERSION@)
====================================================

You need: 64-bit Linux with glibc 2.38 or later (Fedora 39, Ubuntu 24.04,
Debian 13, SteamOS 3.6, Bazzite, or newer), a graphics card with Vulkan 1.3 and
VK_EXT_fragment_shader_interlock (AMD and Intel: Mesa 23.2 or later, or NVIDIA's
own driver), about 10 GB of free space, and a disc image (.iso) of Vampire Rain
(USA, Europe) made from your own disc. Nothing else needs to be installed.

1. Extract this whole folder (VampireRainSetup and setup_files).
2. Run VampireRainSetup, choose your disc image and where to install, and press
   Install. It takes about 10 to 30 minutes. If a double-click doesn't start
   it, open a terminal in this folder and type ./VampireRainSetup
3. Play with VampireRain in the install folder, or from the application menu. To
   have it in Steam, use Games > Add a Non-Steam Game.

Without a window:
   ./VampireRainSetup --iso <disc image> --dir <install folder> [--shortcut]

Updating: the game tells you when there is a new version (menu, Settings,
Updates). Or run the new setup and choose the folder the game is already in. The
disc image isn't needed again, and saves, settings and mods are kept.

To remove the game, delete its folder, and vampire-rain.desktop in
~/.local/share/applications. Saves are in "userdata" inside the game's folder.

This download contains no game code or data: setup reads your disc image and
builds the PC version on your computer. You can delete this folder afterwards.

If setup stops with an error, setup.log in the install folder has the details.

More information: https://github.com/Fuzzret/VampireRainPC
