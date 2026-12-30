// PC settings, chosen in the launcher and saved to <data>/settings.ini.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include "input.h"

namespace settings
{
    // Fullscreen = borderless window covering the monitor (desktop resolution);
    // BorderlessWindow = the chosen window size without a frame, centred.
    enum class DisplayMode : int { Windowed = 0, Fullscreen = 1, BorderlessWindow = 2 };
    // Shape of the picture the game renders. Auto = the window's (or, in
    // fullscreen, the monitor's) shape.
    enum class AspectRatio : int { Auto = 0, R4x3, R16x10, R16x9, R21x9, R32x9 };

    struct Settings
    {
        uint32_t windowWidth = 1280, windowHeight = 720;
        DisplayMode displayMode = DisplayMode::Windowed;
        bool vsync = true;
        uint32_t renderScale = 1;   // internal resolution multiplier (1 = 1280x720)
        uint32_t antiAliasing = 0;  // 0 off, 1 FXAA (edge smoothing on the final image)
        AspectRatio aspectRatio = AspectRatio::R16x9;
        // How much wider the view is during play, in percent (100 = original;
        // see mouselook.cpp).
        uint32_t fieldOfView = 100;
        // Go straight to the title screen (game_fixes.cpp).
        bool skipLogos = false;
        // Displayed frame rate: 30, 60, 120, 144, or 0 = unlimited. The game
        // itself runs at logicFps (its simulation advances one step per
        // frame); above that the renderer draws in-between frames by blending
        // each draw's vertex shader constants (positions, camera, bones)
        // between the last two game frames. See d3d12_backend.cpp.
        uint32_t frameRate = 30;
        // Frames shown per second (and the game's own rate) in a corner of the
        // screen.
        bool showFps = false;
        // Game logic rate: 30 (original) or 60 (experimental; see
        // logic_rate.h). logic60Fixes lists the guest addresses of timing
        // values held at their 60 fps counterparts in that mode, as
        // "82001234, 82001238:f64, 8200123C=0.5".
        uint32_t logicFps = 30;
        std::string logic60Fixes;
        bool logicFallback = true;  // 30 while the PC is too slow for 60
        // Show the launcher (settings window) before the game starts. Off by
        // default when the game has its in-game menu (Esc), which has the
        // same settings.
#ifdef VR_HAVE_IMGUI
        bool showLauncher = false;
#else
        bool showLauncher = true;
#endif

        // Keyboard and mouse (see input.h): two keys per controller input.
        uint16_t keys[input::ActionCount][2] = {};
        bool mouseLook = true;          // mouse moves the right stick
        uint32_t mouseSensitivity = 50; // 1..100, 50 = default speed
        bool invertY = false;
        // Mouse speed -> stick: deflection = speed ^ (curve / 100). Below 100
        // boosts small movements, cancelling the game's own stick curve.
        uint32_t mouseCurve = 60;
        // Mouse turns the game camera directly (see mouselook.cpp) instead of
        // being turned into right stick movement.
        bool directCamera = true;
        // Controller vibration strength: 0 = off, 100 = as the game asks.
        uint32_t vibration = 100;
        // Size of the in-game menu's text and controls, in percent (100, 125
        // or 150) on top of following the window height. Larger suits small
        // screens like the Steam Deck's.
        uint32_t menuScale = 100;

        // LAN play: 0 = normal (this PC's network address); 1-4 = same-PC
        // test copy number (each uses 127.0.0.N).
        uint32_t lanTestInstance = 0;
        bool liveSignIn = true;       // report the profile as signed in to Xbox Live (online menus over LAN)
        std::string playerName = "Player"; // gamertag shown to other players (up to 15 characters)

        // Internet play (net_tunnel.h): the game's network traffic goes over
        // one UDP port, so friends outside this network can join.
        bool internetPlay = false;
        uint32_t internetPort = 3078;      // UDP port this copy listens on (hosts open it on their router)
        std::string joinAddress;           // friend's or relay's address, "name-or-IP[:port]" (several: commas)
        std::string internetPassword;      // optional: only players with the same one can connect
        bool upnp = true;                  // ask the router to open internetPort (UPnP)

        // Voice chat in online games (voice.cpp). Off by default, as it uses
        // the microphone.
        bool voiceChat = false;

        // Ask GitHub at startup whether there is a new version (updater.h).
        // Nothing is downloaded until the player chooses to.
        bool checkUpdates = true;

        Settings() { input::DefaultBindings(keys); }
    };

    Settings& Get();
    // The aspect ratio to render at (width / height), resolving Auto.
    float RenderAspect();
    void Load(const std::string& dataDir);
    void Save();
    // True when there was no settings file yet (first start).
    bool FirstRun();
    // Where settings.ini is.
    const std::string& FilePath();
    // Window sizes offered in the menus: common sizes and the monitor's
    // modes that fit on the desktop. (Windows only; elsewhere 1280x720.)
    std::vector<std::pair<uint32_t, uint32_t>> WindowSizes();

    // Shows the launcher window. Returns false if the player closed it
    // instead of pressing Play. (Windows only; elsewhere returns true.)
    bool RunLauncher();

    // The same settings over the running game (Esc). The caller applies what
    // changed; render resolution, aspect ratio and the player name need a
    // restart.
    struct MenuResult
    {
        bool quit = false;             // Quit game was confirmed
        bool displayChanged = false;   // display mode or window size
        bool frameRateChanged = false;
        bool restartNeeded = false;
    };
    MenuResult RunInGameMenu(void* owner);
}
