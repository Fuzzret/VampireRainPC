// XInput's calls on top of SDL's gamepads (sdl_window.cpp), so the code that
// reads controllers is the same as on Windows.
#pragma once
#include <cstdint>

using DWORD = unsigned int;

enum : uint16_t
{
    XINPUT_GAMEPAD_DPAD_UP = 0x0001, XINPUT_GAMEPAD_DPAD_DOWN = 0x0002, XINPUT_GAMEPAD_DPAD_LEFT = 0x0004, XINPUT_GAMEPAD_DPAD_RIGHT = 0x0008,
    XINPUT_GAMEPAD_START = 0x0010, XINPUT_GAMEPAD_BACK = 0x0020, XINPUT_GAMEPAD_LEFT_THUMB = 0x0040, XINPUT_GAMEPAD_RIGHT_THUMB = 0x0080,
    XINPUT_GAMEPAD_LEFT_SHOULDER = 0x0100, XINPUT_GAMEPAD_RIGHT_SHOULDER = 0x0200,
    XINPUT_GAMEPAD_A = 0x1000, XINPUT_GAMEPAD_B = 0x2000, XINPUT_GAMEPAD_X = 0x4000, XINPUT_GAMEPAD_Y = 0x8000,
};
constexpr int XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE = 7849, XINPUT_GAMEPAD_TRIGGER_THRESHOLD = 30;

struct XINPUT_GAMEPAD
{
    uint16_t wButtons;
    uint8_t bLeftTrigger, bRightTrigger;
    int16_t sThumbLX, sThumbLY, sThumbRX, sThumbRY;
};
struct XINPUT_STATE { DWORD dwPacketNumber; XINPUT_GAMEPAD Gamepad; };
struct XINPUT_CAPABILITIES { uint8_t Type; };
struct XINPUT_VIBRATION { uint16_t wLeftMotorSpeed, wRightMotorSpeed; };

// 0 (ERROR_SUCCESS) if controller i is connected.
DWORD XInputGetState(DWORD i, XINPUT_STATE* state);
DWORD XInputGetCapabilities(DWORD i, DWORD flags, XINPUT_CAPABILITIES* caps);
DWORD XInputSetState(DWORD i, XINPUT_VIBRATION* vibration);
