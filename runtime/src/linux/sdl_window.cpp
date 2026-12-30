// See sdl_window.h.
#ifdef VR_HAVE_SDL
#include "sdl_window.h"
#include "vk_codes.h"
#include "xinput_port.h"

#include "../d3d12/d3d12_backend.h"
#include "../gpu.h"
#include "../input.h"
#include "../kernel.h"
#include "../overlay.h"
#include "../settings.h"
#include "../sound_mods.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace sdlwin
{
    namespace
    {
        // Requests to the window thread, as SDL events.
        enum : int { kMessage, kRelativeMouse, kTitle, kFrame, kTextInput, kClipboard };
        Uint32 g_request = 0;

        std::mutex g_startMutex;
        std::condition_variable g_startCv;
        bool g_started = false, g_ready = false, g_wantWindow = false, g_opened = false;
        std::atomic<uint32_t> g_displayW{ 0 }, g_displayH{ 0 };

        SDL_Window* g_window = nullptr;
        std::atomic<uint32_t> g_pixelW{ 0 }, g_pixelH{ 0 };
        std::atomic<bool> g_focused{ false };
        std::atomic<bool> g_keys[256];

        std::mutex g_textMutex;
        std::string g_status, g_copied;

        std::mutex g_frameMutex;
        std::vector<uint32_t> g_frame;
        uint32_t g_frameW = 0, g_frameH = 0;

        std::mutex g_padMutex;
        SDL_Gamepad* g_pads[4] = {};

        void Request(int code, intptr_t value = 0)
        {
            SDL_Event e = {};
            e.type = g_request;
            e.user.code = code;
            e.user.data1 = reinterpret_cast<void*>(value);
            if (g_request)
                SDL_PushEvent(&e);
        }

        struct KeyCode { SDL_Scancode scancode; uint16_t vk; };
        const KeyCode kKeyCodes[] = {
            { SDL_SCANCODE_BACKSPACE, VK_BACK }, { SDL_SCANCODE_TAB, VK_TAB }, { SDL_SCANCODE_RETURN, VK_RETURN },
            { SDL_SCANCODE_KP_ENTER, VK_RETURN }, { SDL_SCANCODE_PAUSE, VK_PAUSE }, { SDL_SCANCODE_CAPSLOCK, VK_CAPITAL },
            { SDL_SCANCODE_ESCAPE, VK_ESCAPE }, { SDL_SCANCODE_SPACE, VK_SPACE }, { SDL_SCANCODE_PAGEUP, VK_PRIOR },
            { SDL_SCANCODE_PAGEDOWN, VK_NEXT }, { SDL_SCANCODE_END, VK_END }, { SDL_SCANCODE_HOME, VK_HOME },
            { SDL_SCANCODE_LEFT, VK_LEFT }, { SDL_SCANCODE_UP, VK_UP }, { SDL_SCANCODE_RIGHT, VK_RIGHT }, { SDL_SCANCODE_DOWN, VK_DOWN },
            { SDL_SCANCODE_PRINTSCREEN, VK_SNAPSHOT }, { SDL_SCANCODE_INSERT, VK_INSERT }, { SDL_SCANCODE_DELETE, VK_DELETE },
            { SDL_SCANCODE_LGUI, VK_LWIN }, { SDL_SCANCODE_RGUI, VK_RWIN }, { SDL_SCANCODE_APPLICATION, VK_APPS },
            { SDL_SCANCODE_KP_0, VK_NUMPAD0 }, { SDL_SCANCODE_KP_MULTIPLY, VK_MULTIPLY }, { SDL_SCANCODE_KP_PLUS, VK_ADD },
            { SDL_SCANCODE_KP_MINUS, VK_SUBTRACT }, { SDL_SCANCODE_KP_PERIOD, VK_DECIMAL }, { SDL_SCANCODE_KP_DIVIDE, VK_DIVIDE },
            { SDL_SCANCODE_NUMLOCKCLEAR, VK_NUMLOCK }, { SDL_SCANCODE_SCROLLLOCK, VK_SCROLL },
            { SDL_SCANCODE_LSHIFT, VK_LSHIFT }, { SDL_SCANCODE_RSHIFT, VK_RSHIFT }, { SDL_SCANCODE_LCTRL, VK_LCONTROL },
            { SDL_SCANCODE_RCTRL, VK_RCONTROL }, { SDL_SCANCODE_LALT, VK_LMENU }, { SDL_SCANCODE_RALT, VK_RMENU },
            { SDL_SCANCODE_SEMICOLON, VK_OEM_1 }, { SDL_SCANCODE_EQUALS, VK_OEM_PLUS }, { SDL_SCANCODE_COMMA, VK_OEM_COMMA },
            { SDL_SCANCODE_MINUS, VK_OEM_MINUS }, { SDL_SCANCODE_PERIOD, VK_OEM_PERIOD }, { SDL_SCANCODE_SLASH, VK_OEM_2 },
            { SDL_SCANCODE_GRAVE, VK_OEM_3 }, { SDL_SCANCODE_LEFTBRACKET, VK_OEM_4 }, { SDL_SCANCODE_BACKSLASH, VK_OEM_5 },
            { SDL_SCANCODE_RIGHTBRACKET, VK_OEM_6 }, { SDL_SCANCODE_APOSTROPHE, VK_OEM_7 }, { SDL_SCANCODE_NONUSBACKSLASH, VK_OEM_102 },
        };

        // Letters go by what is printed on the key (as on Windows), the rest
        // by where the key is.
        uint16_t ToVk(SDL_Scancode sc, SDL_Keycode key)
        {
            if (key >= SDLK_A && key <= SDLK_Z)
                return uint16_t('A' + (key - SDLK_A));
            if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9)
                return uint16_t('1' + (sc - SDL_SCANCODE_1));
            if (sc == SDL_SCANCODE_0)
                return '0';
            if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12)
                return uint16_t(VK_F1 + (sc - SDL_SCANCODE_F1));
            if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9)
                return uint16_t(VK_NUMPAD1 + (sc - SDL_SCANCODE_KP_1));
            for (const KeyCode& k : kKeyCodes)
                if (k.scancode == sc)
                    return k.vk;
            return 0;
        }

        uint16_t MouseVk(Uint8 button)
        {
            switch (button)
            {
            case SDL_BUTTON_LEFT: return VK_LBUTTON;
            case SDL_BUTTON_RIGHT: return VK_RBUTTON;
            case SDL_BUTTON_MIDDLE: return VK_MBUTTON;
            case SDL_BUTTON_X1: return VK_XBUTTON1;
            case SDL_BUTTON_X2: return VK_XBUTTON2;
            }
            return 0;
        }

        void ReleaseKeys()
        {
            for (auto& k : g_keys)
                k = false;
        }

        void UpdatePixelSize()
        {
            int w = 0, h = 0;
            if (SDL_GetWindowSizeInPixels(g_window, &w, &h) && w > 0 && h > 0)
            {
                g_pixelW = uint32_t(w);
                g_pixelH = uint32_t(h);
            }
        }

        // The display mode and window size from the settings. Their size is in
        // real pixels; SDL's may be larger units on a scaled display.
        void ApplyDisplay()
        {
            const auto& st = settings::Get();
            const bool full = st.displayMode == settings::DisplayMode::Fullscreen;
            SDL_SetWindowFullscreen(g_window, full);
            if (!full)
            {
                float density = std::max(0.1f, SDL_GetWindowPixelDensity(g_window));
                SDL_SetWindowBordered(g_window, st.displayMode != settings::DisplayMode::BorderlessWindow);
                SDL_SetWindowSize(g_window, int(std::lround(float(st.windowWidth) / density)), int(std::lround(float(st.windowHeight) / density)));
                SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
            }
            SDL_SyncWindow(g_window);
            UpdatePixelSize();
        }

        [[noreturn]] void Quit(const char* why)
        {
            LOG("%s - exiting", why);
            input::StopVibration();
            fflush(stdout);
            std::_Exit(0);
        }

        void DrawFrame()
        {
            std::lock_guard lock(g_frameMutex);
            SDL_Surface* target = g_frameW ? SDL_GetWindowSurface(g_window) : nullptr;
            if (!target)
                return;
            SDL_Surface* frame = SDL_CreateSurfaceFrom(int(g_frameW), int(g_frameH), SDL_PIXELFORMAT_XRGB8888, g_frame.data(), int(g_frameW * 4));
            // Keep the aspect ratio; black around it.
            int w = target->w, h = int(int64_t(w) * g_frameH / g_frameW);
            if (h > target->h) { h = target->h; w = int(int64_t(h) * g_frameW / g_frameH); }
            SDL_Rect to = { (target->w - w) / 2, (target->h - h) / 2, w, h };
            SDL_ClearSurface(target, 0, 0, 0, 1);
            SDL_BlitSurfaceScaled(frame, nullptr, target, &to, SDL_SCALEMODE_LINEAR);
            SDL_DestroySurface(frame);
            SDL_UpdateWindowSurface(g_window);
        }

        void OnRequest(const SDL_UserEvent& e)
        {
            const intptr_t value = reinterpret_cast<intptr_t>(e.data1);
            switch (e.code)
            {
            case kRelativeMouse:
                SDL_SetWindowRelativeMouseMode(g_window, value != 0);
                break;
            case kTitle:
            {
                std::lock_guard lock(g_textMutex);
                SDL_SetWindowTitle(g_window, g_status.empty() ? "Vampire Rain" : ("Vampire Rain - " + g_status).c_str());
                break;
            }
            case kTextInput:
                value ? SDL_StartTextInput(g_window) : SDL_StopTextInput(g_window);
                break;
            case kClipboard:
            {
                std::lock_guard lock(g_textMutex);
                SDL_SetClipboardText(g_copied.c_str());
                break;
            }
            case kFrame:
                DrawFrame();
                break;
            case kMessage:
                if (value == overlay::kMsgApplyDisplay)
                    ApplyDisplay();
                else if (value == overlay::kMsgClose)
                    overlay::Close();
                else if (value == overlay::kMsgQuit)
                    Quit("quit from the Esc menu");
                else if (value == input::kMsgPadMenu && overlay::Available())
                    overlay::Open();
                break;
            }
        }

        void ToPixels(float x, float y, overlay::InputEvent& in)
        {
            const float density = SDL_GetWindowPixelDensity(g_window);
            in.x = x * density;
            in.y = y * density;
        }

        void OnKey(const SDL_KeyboardEvent& e)
        {
            const uint16_t vk = ToVk(e.scancode, e.key);
            if (vk)
                g_keys[vk] = e.down;
            // The menu takes the keyboard while it is open (Esc is handled below).
            if (vk != VK_ESCAPE)
            {
                overlay::InputEvent in = { overlay::InputEvent::Key };
                in.vk = vk;
                in.down = e.down;
                in.ctrl = (e.mod & SDL_KMOD_CTRL) != 0;
                in.shift = (e.mod & SDL_KMOD_SHIFT) != 0;
                in.alt = (e.mod & SDL_KMOD_ALT) != 0;
                char* clip = in.down && in.ctrl && vk == 'V' ? SDL_GetClipboardText() : nullptr;
                in.text = clip;
                const bool used = overlay::HandleInput(in);
                SDL_free(clip);
                if (used)
                    return;
            }
            if (!e.down || e.repeat)
                return;
            switch (vk)
            {
            case VK_RETURN:
                if (e.mod & SDL_KMOD_ALT)
                {
                    SDL_SetWindowFullscreen(g_window, !(SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN));
                    g_keys[vk] = false;
                }
                break;
            case VK_ESCAPE:
                if (overlay::Available())
                    overlay::OnEscape();
                break;
            case VK_F12:
                LOG("[capture] F12 pressed - logging the next frame");
                d3d12::RequestCapture();
                break;
            case VK_F11:
                LOG("[mods] F11 pressed - saving the next frame's textures");
                d3d12::RequestTextureDump();
                break;
            case VK_F10:
                LOG("[mods] F10 pressed - reloading replacement textures and sounds");
                d3d12::ReloadModTextures();
                soundmods::Reload();
                break;
            case VK_F9:
                soundmods::SetRecording(!soundmods::Recording());
                break;
            }
        }

        void OnPad(const SDL_GamepadDeviceEvent& e)
        {
            std::lock_guard lock(g_padMutex);
            if (e.type == SDL_EVENT_GAMEPAD_REMOVED)
            {
                for (auto& p : g_pads)
                    if (p && SDL_GetGamepadID(p) == e.which)
                    {
                        SDL_CloseGamepad(p);
                        p = nullptr;
                    }
                return;
            }
            for (auto& p : g_pads)
                if (!p)
                {
                    if ((p = SDL_OpenGamepad(e.which)))
                        LOG("[input] controller: %s", SDL_GetGamepadName(p));
                    return;
                }
        }

        void OnEvent(const SDL_Event& e)
        {
            if (e.type == g_request)
            {
                OnRequest(e.user);
                return;
            }
            switch (e.type)
            {
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
                OnKey(e.key);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (uint16_t vk = MouseVk(e.button.button))
                {
                    g_keys[vk] = e.button.down;
                    overlay::InputEvent in = { overlay::InputEvent::Button };
                    in.vk = vk;
                    in.down = e.button.down;
                    ToPixels(e.button.x, e.button.y, in);
                    overlay::HandleInput(in);
                }
                break;
            case SDL_EVENT_MOUSE_WHEEL:
            {
                overlay::InputEvent in = { overlay::InputEvent::Wheel };
                in.x = -e.wheel.x;
                in.y = e.wheel.y;
                overlay::HandleInput(in);
                break;
            }
            case SDL_EVENT_TEXT_INPUT:
            {
                overlay::InputEvent in = { overlay::InputEvent::Text };
                in.text = e.text.text;
                overlay::HandleInput(in);
                break;
            }
            case SDL_EVENT_MOUSE_MOTION:
            {
                // Whole counts for the game; the rest is kept for the next one.
                overlay::InputEvent in = { overlay::InputEvent::Move };
                ToPixels(e.motion.x, e.motion.y, in);
                if (overlay::HandleInput(in))
                    break;
                static float x = 0, y = 0;
                x += e.motion.xrel;
                y += e.motion.yrel;
                int dx = int(x), dy = int(y);
                x -= float(dx);
                y -= float(dy);
                if (dx || dy)
                    input::OnMouseMove(dx, dy);
                break;
            }
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
                g_focused = true;
                input::SetCapture(!overlay::IsOpen());
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                g_focused = false;
                ReleaseKeys();
                input::SetCapture(false);
                input::StopVibration(); // don't keep shaking in the background
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                UpdatePixelSize();
                break;
            case SDL_EVENT_WINDOW_EXPOSED:
                DrawFrame(); // (nothing unless the software renderer runs)
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
            case SDL_EVENT_GAMEPAD_REMOVED:
                OnPad(e.gdevice);
                break;
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            case SDL_EVENT_QUIT:
                Quit("window closed");
            }
        }

        void CreateGameWindow()
        {
            const auto& st = settings::Get();
            SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN;
            if (!gpu::g_softwareGpu)
                flags |= SDL_WINDOW_VULKAN;
            g_window = SDL_CreateWindow("Vampire Rain", int(st.windowWidth), int(st.windowHeight), flags);
            if (!g_window && (flags & SDL_WINDOW_VULKAN))
            {
                LOG("[window] no Vulkan: %s", SDL_GetError());
                gpu::g_softwareGpu = true;
                g_window = SDL_CreateWindow("Vampire Rain", int(st.windowWidth), int(st.windowHeight), flags & ~SDL_WindowFlags(SDL_WINDOW_VULKAN));
            }
            if (!g_window)
            {
                LOG("[window] could not open the window: %s", SDL_GetError());
                return;
            }
            SDL_ShowWindow(g_window);
            ApplyDisplay();
            input::SetGameWindow(g_window);
            LOG("[window] %s, %ux%u pixels", SDL_GetCurrentVideoDriver(), g_pixelW.load(), g_pixelH.load());
        }

        void WindowThread()
        {
            SDL_SetAppMetadata("Vampire Rain", nullptr, "io.github.fuzzret.VampireRain");
            const bool video = SDL_InitSubSystem(SDL_INIT_VIDEO);
            if (!video)
                LOG("[window] no display (%s)", SDL_GetError());
            else if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay()))
            {
                g_displayW = uint32_t(std::lround(float(mode->w) * mode->pixel_density));
                g_displayH = uint32_t(std::lround(float(mode->h) * mode->pixel_density));
            }
            g_request = SDL_RegisterEvents(1);
            {
                std::unique_lock lock(g_startMutex);
                g_ready = true;
                g_startCv.notify_all();
                g_startCv.wait(lock, [] { return g_wantWindow; });
            }
            if (video)
                CreateGameWindow();
            if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
                LOG("[input] no controllers: %s", SDL_GetError());
            {
                std::lock_guard lock(g_startMutex);
                g_opened = true;
                g_startCv.notify_all();
            }
            if (!g_window)
                return;
            SDL_Event e;
            while (SDL_WaitEvent(&e))
                OnEvent(e);
        }

        void StartThread(std::unique_lock<std::mutex>& lock)
        {
            if (!g_started)
            {
                g_started = true;
                std::thread(WindowThread).detach();
            }
            g_startCv.wait(lock, [] { return g_ready; });
        }
    }

    SDL_Window* Open()
    {
        std::unique_lock lock(g_startMutex);
        StartThread(lock);
        g_wantWindow = true;
        g_startCv.notify_all();
        g_startCv.wait(lock, [] { return g_opened; });
        return g_window;
    }

    bool DisplaySize(uint32_t& w, uint32_t& h)
    {
        {
            std::unique_lock lock(g_startMutex);
            StartThread(lock);
        }
        w = g_displayW;
        h = g_displayH;
        return w && h;
    }

    void PixelSize(uint32_t& w, uint32_t& h)
    {
        w = g_pixelW;
        h = g_pixelH;
    }

    bool Focused() { return g_focused; }
    bool KeyDown(uint16_t vk) { return vk < 256 && g_keys[vk]; }

    std::string KeyName(uint16_t vk)
    {
        if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z'))
            return std::string(1, char(vk));
        if (vk >= VK_F1 && vk <= VK_F12)
            return "F" + std::to_string(vk - VK_F1 + 1);
        if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD0 + 9)
            return "Num " + std::to_string(vk - VK_NUMPAD0);
        for (const KeyCode& k : kKeyCodes)
            if (k.vk == vk)
                return SDL_GetScancodeName(k.scancode);
        return {};
    }

    void SetRelativeMouse(bool on) { Request(kRelativeMouse, on); }
    void Post(unsigned message) { Request(kMessage, intptr_t(message)); }

    void SetTextInput(bool on) { Request(kTextInput, on); }
    void SetClipboard(const std::string& text)
    {
        {
            std::lock_guard lock(g_textMutex);
            g_copied = text;
        }
        Request(kClipboard);
    }

    bool DecodePng(const std::vector<uint8_t>& png, int w, int h, uint8_t* out)
    {
        SDL_Surface* file = SDL_LoadPNG_IO(SDL_IOFromConstMem(png.data(), png.size()), true);
        SDL_Surface* rgba = file ? SDL_ConvertSurface(file, SDL_PIXELFORMAT_RGBA32) : nullptr;
        SDL_Surface* to = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, out, w * 4);
        bool ok = rgba && to && SDL_SetSurfaceBlendMode(rgba, SDL_BLENDMODE_NONE) &&
                  SDL_BlitSurfaceScaled(rgba, nullptr, to, nullptr, SDL_SCALEMODE_LINEAR);
        SDL_DestroySurface(to);
        SDL_DestroySurface(rgba);
        SDL_DestroySurface(file);
        return ok;
    }

    void SetStatus(const std::string& text)
    {
        {
            std::lock_guard lock(g_textMutex);
            g_status = text;
        }
        Request(kTitle);
    }

    void ShowFrame(const uint32_t* pixels, uint32_t w, uint32_t h)
    {
        {
            std::lock_guard lock(g_frameMutex);
            g_frame.assign(pixels, pixels + size_t(w) * h);
            g_frameW = w;
            g_frameH = h;
        }
        Request(kFrame);
    }
}

// ---- Controllers as XInput reports them ----

using namespace sdlwin;

DWORD XInputGetState(DWORD i, XINPUT_STATE* s)
{
    static const struct { SDL_GamepadButton button; uint16_t bit; } kButtons[] = {
        { SDL_GAMEPAD_BUTTON_DPAD_UP, 0x0001 }, { SDL_GAMEPAD_BUTTON_DPAD_DOWN, 0x0002 }, { SDL_GAMEPAD_BUTTON_DPAD_LEFT, 0x0004 },
        { SDL_GAMEPAD_BUTTON_DPAD_RIGHT, 0x0008 }, { SDL_GAMEPAD_BUTTON_START, 0x0010 }, { SDL_GAMEPAD_BUTTON_BACK, 0x0020 },
        { SDL_GAMEPAD_BUTTON_LEFT_STICK, 0x0040 }, { SDL_GAMEPAD_BUTTON_RIGHT_STICK, 0x0080 }, { SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, 0x0100 },
        { SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, 0x0200 }, { SDL_GAMEPAD_BUTTON_SOUTH, 0x1000 }, { SDL_GAMEPAD_BUTTON_EAST, 0x2000 },
        { SDL_GAMEPAD_BUTTON_WEST, 0x4000 }, { SDL_GAMEPAD_BUTTON_NORTH, 0x8000 },
    };
    std::lock_guard lock(g_padMutex);
    SDL_Gamepad* p = i < 4 ? g_pads[i] : nullptr;
    if (!p)
        return 1167; // ERROR_DEVICE_NOT_CONNECTED
    *s = {};
    for (auto& b : kButtons)
        if (SDL_GetGamepadButton(p, b.button))
            s->Gamepad.wButtons |= b.bit;
    // SDL's triggers are 0..32767, and its sticks point down for positive y.
    auto trigger = [&](SDL_GamepadAxis a) { return uint8_t(std::clamp<int>(SDL_GetGamepadAxis(p, a), 0, 32767) >> 7); };
    auto up = [&](SDL_GamepadAxis a) { return int16_t(-1 - SDL_GetGamepadAxis(p, a)); };
    s->Gamepad.bLeftTrigger = trigger(SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
    s->Gamepad.bRightTrigger = trigger(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
    s->Gamepad.sThumbLX = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFTX);
    s->Gamepad.sThumbLY = up(SDL_GAMEPAD_AXIS_LEFTY);
    s->Gamepad.sThumbRX = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_RIGHTX);
    s->Gamepad.sThumbRY = up(SDL_GAMEPAD_AXIS_RIGHTY);
    return 0;
}

DWORD XInputGetCapabilities(DWORD i, DWORD, XINPUT_CAPABILITIES* c)
{
    std::lock_guard lock(g_padMutex);
    if (i >= 4 || !g_pads[i])
        return 1167;
    c->Type = 1;
    return 0;
}

DWORD XInputSetState(DWORD i, XINPUT_VIBRATION* v)
{
    std::lock_guard lock(g_padMutex);
    if (i >= 4 || !g_pads[i])
        return 1167;
    // Until changed, like XInput (SDL's longest is 65 seconds).
    SDL_RumbleGamepad(g_pads[i], v->wLeftMotorSpeed, v->wRightMotorSpeed, 0xFFFF);
    return 0;
}
#endif
