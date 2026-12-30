// The game window, keyboard, mouse and controllers through SDL3 (everything
// presenter.cpp and input.cpp do with Win32 on Windows).
//
// One thread owns the window and reads SDL's events; the functions here can be
// called from any thread.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct SDL_Window;

namespace sdlwin
{
    // Opens the window from the settings (first call) and returns it, or
    // nullptr without a display.
    SDL_Window* Open();
    void PixelSize(uint32_t& w, uint32_t& h);
    // The primary display's size in real pixels; false without a display.
    bool DisplaySize(uint32_t& w, uint32_t& h);

    bool Focused();
    bool KeyDown(uint16_t vk);              // Windows virtual-key code, or a mouse button's
    std::string KeyName(uint16_t vk);
    void SetRelativeMouse(bool on);         // hide the cursor and keep it in the window

    void SetTextInput(bool on);              // whether typing makes text events
    void SetClipboard(const std::string& text);
    // Decodes a PNG to RGBA8, scaled to w x h.
    bool DecodePng(const std::vector<uint8_t>& png, int w, int h, uint8_t* out);

    void SetStatus(const std::string& text); // in the title bar; "" = just the game's name
    void Post(unsigned message);             // overlay::kMsg... or input::kMsgPadMenu
    // Software renderer: shows a finished frame (0xAARRGGBB pixels).
    void ShowFrame(const uint32_t* pixels, uint32_t w, uint32_t h);
}
