// Keyboard and mouse as a virtual Xbox 360 controller. Each controller
// input (button, trigger, stick direction) has two bindable keys or mouse
// buttons; mouse movement can drive the right stick for aiming. A real
// controller still works at the same time.
#pragma once
#include <cstdint>

namespace input
{
    enum Action : int
    {
        A, B, X, Y, LB, RB, LT, RT, Back, Start, LS, RS,
        DpadUp, DpadDown, DpadLeft, DpadRight,
        MoveUp, MoveDown, MoveLeft, MoveRight,
        LookUp, LookDown, LookLeft, LookRight,
        ActionCount
    };

    const char* ActionLabel(int action);  // shown in the launcher
    const char* ActionIniKey(int action); // settings.ini name
    // Default bindings (Windows virtual-key codes; 0 = none).
    void DefaultBindings(uint16_t keys[ActionCount][2]);
    // Display name of a virtual-key code (also mouse buttons).
    const char* KeyName(uint16_t vk);

    // Merges keyboard/mouse input into a controller state (in/out).
    void Poll(uint16_t& buttons, uint8_t& lt, uint8_t& rt, int16_t& lx, int16_t& ly, int16_t& rx, int16_t& ry);
    // Whether keyboard/mouse input is enabled (so a controller is reported
    // even when none is plugged in).
    bool Enabled();

    // From the game window: raw mouse movement, focus changes.
    void OnMouseMove(int dx, int dy);
    void SetGameWindow(void* hwnd);
    void SetCapture(bool on); // hide and confine the cursor while playing

    // Direct camera control: the game's camera update takes the mouse
    // movement since its last call (in counts). Returns false when the mouse
    // isn't being used for the camera. While the camera update keeps asking,
    // the mouse no longer drives the right stick.
    bool TakeCameraDelta(float& dx, float& dy);

    // Controllers. Players take the connected XInput controllers in order, so
    // a pad Windows numbers 2 still plays as player 1. Returns the XInput
    // index, or -1 if that player has no controller.
    int PadForPlayer(uint32_t player);
    // Controller vibration as the game requests it (0-65535 per motor),
    // scaled by the vibration setting; silenced while the game window isn't
    // in front.
    void SetVibration(uint32_t player, uint16_t left, uint16_t right);
    // Stops all vibration (window in the background, or the game closing).
    void StopVibration();

    // While the in-game menu is open the game gets a neutral controller:
    // keys, mouse and controller all go to the menu.
    void SetMenuOpen(bool open);
    bool MenuOpen();

    // Player 1's controller as XInput reports it (no keyboard or mouse mixed
    // in), for the in-game menu and the launcher. False if there is none.
    bool ReadPad(uint16_t& buttons, uint8_t& lt, uint8_t& rt, int16_t& lx, int16_t& ly, int16_t& rx, int16_t& ry);

    // For automated tests: with the environment variable VR_PAD_FILE set,
    // player 1's controller is what that file says, whether or not the window
    // is in front: buttons (hex, XINPUT_GAMEPAD bits), LT, RT (0-255), left
    // stick X, Y, right stick X, Y. An eighth value of 1 starts the 60 fps
    // timing value finder; 30 or 60 sets the game logic rate. Returns false
    // without the variable.
    bool ReadScriptedPad(uint16_t& buttons, uint8_t& lt, uint8_t& rt, int16_t& lx, int16_t& ly, int16_t& rx, int16_t& ry);

    // A controller has no Esc key: pressing Back and Start together opens the
    // in-game menu. Once the game window exists, a watcher posts
    // kMsgPadMenu to it for each press of the pair (window in front only).
    enum : unsigned { kMsgPadMenu = 0x8000 + 0x54 }; // WM_APP + n, next to overlay.h's
    constexpr uint16_t kMenuChord = 0x0020 | 0x0010; // XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_START
    // Takes Back and Start out of the buttons the game sees while both are
    // held, so the game doesn't also act on the pair.
    inline void MaskMenuChord(uint16_t& buttons)
    {
        if ((buttons & kMenuChord) == kMenuChord)
            buttons &= uint16_t(~kMenuChord);
    }
}
