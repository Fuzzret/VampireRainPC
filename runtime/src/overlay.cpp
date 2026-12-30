// In-game menu (see overlay.h).
#include "overlay.h"

#ifdef VR_HAVE_IMGUI

#include "achievements.h"
#include "input.h"
#include "kernel.h"
#include "net_tunnel.h"
#include "report.h"
#include "save_backup.h"
#include "settings.h"
#include "updater.h"
#include "logic_rate.h"
#include "d3d12/d3d12_backend.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <filesystem>
#include "linux/d3d12_port.h"
#include "linux/sdl_window.h"
#include "linux/vk_codes.h"
#include "linux/xinput_port.h"
#else
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <xinput.h>
#include <d3d12.h>
#include <wincodec.h>
#include <wrl/client.h>
#endif

#include "imgui.h"
#include "imgui_internal.h" // RegisterUserTexture (achievement pictures)
#include "imgui_impl_dx12.h"
#ifdef _WIN32
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
#endif

namespace overlay
{
    namespace
    {
        // The ImGui context and the menu state below. Recursive: ImGui's
        // ReleaseCapture() in HandleMessage sends WM_CAPTURECHANGED, which
        // comes straight back into HandleMessage on the same thread.
        std::recursive_mutex g_mutex;
        std::atomic<bool> g_ready{ false };
        std::atomic<bool> g_open{ false };
        std::atomic<bool> g_hint{ false }; // "Press Esc for settings" on the first start
        HWND g_hwnd = nullptr;

        // Descriptors the DX12 backend uses for its textures (the font atlas).
        struct
        {
            uint64_t cpu = 0, gpu = 0;
            uint32_t increment = 0, count = 0;
            std::vector<bool> used;
        } g_srv;

        // Achievement pictures, packed into one texture (BuildIcons).
        struct
        {
            ImTextureData* tex = nullptr;
            std::vector<std::pair<uint32_t, ImVec4>> uv; // picture id -> uv0, uv1
        } g_icons;

        // Achievement popup.
        achievements::Info g_toast;
        std::atomic<bool> g_toastActive{ false };
        std::chrono::steady_clock::time_point g_toastStart{};
        constexpr float kToastFadeIn = 0.3f, kToastHold = 5.5f, kToastFadeOut = 0.6f;

        // Menu state.
        enum class Page { Settings, Controls, Achievements };
        Page g_page = Page::Settings;
        bool g_quitAsked = false;          // the "Quit the game?" question is showing
        int g_captureRow = -1, g_captureSlot = 0; // waiting for a key for this binding
        std::vector<std::pair<uint32_t, uint32_t>> g_sizes;
        char g_nameBuf[16] = {};
        // Values the game started with: these settings only change at the
        // next start.
        uint32_t g_startScale = 1;
        settings::AspectRatio g_startAspect = settings::AspectRatio::R16x9;
        std::string g_startName;
        // Internet play: text boxes, and the values the network started with.
        char g_joinBuf[201] = {};
        char g_passwordBuf[65] = {};
        bool g_startInternet = false, g_startUpnp = true;
        bool g_startVoice = false;
        uint32_t g_startPort = 3078;
        std::string g_startJoin, g_startPassword;

        std::chrono::steady_clock::time_point g_hintUntil{};
        // "Version x is available" at startup, once.
        std::atomic<bool> g_updateHint{ false };
        std::chrono::steady_clock::time_point g_updateHintUntil{};
        bool g_updateAsked = false; // the "Install the update?" question is showing

        ImGuiStyle g_baseStyle;
        float g_scale = 0.0f;

        // Controller (see FeedGamepad).
        bool g_padConnected = false;
        uint16_t g_padHeld = 0;          // buttons held when the menu opened: ignored until let go
        int g_pageRequest = -1;          // LB / RB: page to switch to on the next frame
        bool g_focusMenu = false;        // give the menu window focus on its first frame
        bool g_popupLastFrame = false;   // a combo, the quit question or the keyboard was open
        bool g_activeLastFrame = false;  // an item (slider, text field) was being used

        // On-screen keyboard for the player name (controller only).
        bool g_keyboardOpen = false;
        bool g_keyboardLower = false;
        char g_keyboardBuf[16] = {};

        void SrvAlloc(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu)
        {
            for (uint32_t i = 0; i < g_srv.count; i++)
                if (!g_srv.used[i])
                {
                    g_srv.used[i] = true;
                    cpu->ptr = SIZE_T(g_srv.cpu + uint64_t(i) * g_srv.increment);
                    gpu->ptr = g_srv.gpu + uint64_t(i) * g_srv.increment;
                    return;
                }
            LOG("[menu] out of texture descriptors");
            cpu->ptr = SIZE_T(g_srv.cpu);
            gpu->ptr = g_srv.gpu;
        }
        void SrvFree(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE)
        {
            if (cpu.ptr >= g_srv.cpu && g_srv.increment)
            {
                uint64_t i = (uint64_t(cpu.ptr) - g_srv.cpu) / g_srv.increment;
                if (i < g_srv.count)
                    g_srv.used[size_t(i)] = false;
            }
        }

        void Post(unsigned msg)
        {
#ifdef _WIN32
            if (g_hwnd)
                PostMessageW(g_hwnd, msg, 0, 0);
#else
            sdlwin::Post(msg);
#endif
        }

        // The controller for menu navigation: player 1's pad, whichever
        // XInput slot it is in (ImGui's own Win32 code only looks at slot 0,
        // and only learns about new pads from device-change messages, which
        // Wine doesn't always send). Called before each menu frame.
        void FeedGamepad(ImGuiIO& io)
        {
            uint16_t b;
            uint8_t lt, rt;
            int16_t lx, ly, rx, ry;
            g_padConnected = input::ReadPad(b, lt, rt, lx, ly, rx, ry);
            if (g_padConnected)
                io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
            else
                io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
            // Back + Start opened the menu; Start would close it again at once.
            g_padHeld &= b;
            b &= uint16_t(~g_padHeld);

            auto button = [&](ImGuiKey key, uint16_t bit) { io.AddKeyEvent(key, (b & bit) != 0); };
            button(ImGuiKey_GamepadStart, XINPUT_GAMEPAD_START);
            button(ImGuiKey_GamepadBack, XINPUT_GAMEPAD_BACK);
            button(ImGuiKey_GamepadFaceLeft, XINPUT_GAMEPAD_X);
            button(ImGuiKey_GamepadFaceRight, XINPUT_GAMEPAD_B);
            button(ImGuiKey_GamepadFaceUp, XINPUT_GAMEPAD_Y);
            button(ImGuiKey_GamepadFaceDown, XINPUT_GAMEPAD_A);
            button(ImGuiKey_GamepadDpadLeft, XINPUT_GAMEPAD_DPAD_LEFT);
            button(ImGuiKey_GamepadDpadRight, XINPUT_GAMEPAD_DPAD_RIGHT);
            button(ImGuiKey_GamepadDpadUp, XINPUT_GAMEPAD_DPAD_UP);
            button(ImGuiKey_GamepadDpadDown, XINPUT_GAMEPAD_DPAD_DOWN);
            button(ImGuiKey_GamepadL1, XINPUT_GAMEPAD_LEFT_SHOULDER);
            button(ImGuiKey_GamepadR1, XINPUT_GAMEPAD_RIGHT_SHOULDER);
            button(ImGuiKey_GamepadL3, XINPUT_GAMEPAD_LEFT_THUMB);
            button(ImGuiKey_GamepadR3, XINPUT_GAMEPAD_RIGHT_THUMB);
            auto analog = [&](ImGuiKey key, float v, float v0, float v1) {
                float n = std::clamp((v - v0) / (v1 - v0), 0.0f, 1.0f);
                io.AddKeyAnalogEvent(key, n > 0.10f, n);
            };
            const float dz = float(XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
            analog(ImGuiKey_GamepadL2, lt, float(XINPUT_GAMEPAD_TRIGGER_THRESHOLD), 255.0f);
            analog(ImGuiKey_GamepadR2, rt, float(XINPUT_GAMEPAD_TRIGGER_THRESHOLD), 255.0f);
            analog(ImGuiKey_GamepadLStickLeft, lx, -dz, -32768.0f);
            analog(ImGuiKey_GamepadLStickRight, lx, dz, 32767.0f);
            analog(ImGuiKey_GamepadLStickUp, ly, dz, 32767.0f);
            analog(ImGuiKey_GamepadLStickDown, ly, -dz, -32768.0f);
            analog(ImGuiKey_GamepadRStickLeft, rx, -dz, -32768.0f);
            analog(ImGuiKey_GamepadRStickRight, rx, dz, 32767.0f);
            analog(ImGuiKey_GamepadRStickUp, ry, dz, 32767.0f);
            analog(ImGuiKey_GamepadRStickDown, ry, -dz, -32768.0f);
        }

        // Gamertag: plain characters, no spaces at either end, up to 15.
        void ApplyName(const char* text)
        {
            std::string n;
            for (const char* c = text; *c && n.size() < 15; c++)
                if (*c >= 32 && *c < 127)
                    n += *c;
            while (!n.empty() && n.back() == ' ') n.pop_back();
            while (!n.empty() && n.front() == ' ') n.erase(n.begin());
            if (!n.empty())
                settings::Get().playerName = n;
        }

        // ---- Key binding capture (window thread) ----
        // Same rules as the launcher's Controls window: Esc cancels,
        // Backspace/Delete clears, a key does only one thing.
        void Bind(uint16_t vk); // 0xFFFF: cancel, 0xFFFE: clear
#ifdef _WIN32
        bool CaptureMessage(UINT msg, WPARAM wp, LPARAM lp)
        {
            uint16_t vk = 0;
            switch (msg)
            {
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
            {
                vk = uint16_t(wp);
                UINT scan = (UINT(lp) >> 16) & 0xFF;
                bool ext = (lp >> 24) & 1;
                if (vk == VK_SHIFT) vk = uint16_t(MapVirtualKeyW(scan, MAPVK_VSC_TO_VK_EX));
                else if (vk == VK_CONTROL) vk = ext ? VK_RCONTROL : VK_LCONTROL;
                else if (vk == VK_MENU) vk = ext ? VK_RMENU : VK_LMENU;
                if (vk == VK_ESCAPE) vk = 0xFFFF;                        // cancel
                else if (vk == VK_BACK || vk == VK_DELETE) vk = 0xFFFE;  // clear
                break;
            }
            case WM_LBUTTONDOWN: vk = VK_LBUTTON; break;
            case WM_RBUTTONDOWN: vk = VK_RBUTTON; break;
            case WM_MBUTTONDOWN: vk = VK_MBUTTON; break;
            case WM_XBUTTONDOWN: vk = GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2; break;
            case WM_KEYUP: case WM_SYSKEYUP: case WM_CHAR: case WM_SYSCHAR:
            case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: case WM_XBUTTONUP:
                return true; // swallowed while waiting for the key
            default:
                return false;
            }
            Bind(vk);
            return true;
        }
#endif

        void Bind(uint16_t vk)
        {
            auto& keys = settings::Get().keys;
            int row = g_captureRow;
            if (vk == 0xFFFE)
                keys[row][g_captureSlot] = 0;
            else if (vk != 0xFFFF && vk)
            {
                for (int a = 0; a < input::ActionCount; a++)
                    for (int sl = 0; sl < 2; sl++)
                        if (keys[a][sl] == vk && (a != row || sl != g_captureSlot))
                            keys[a][sl] = 0;
                keys[row][g_captureSlot] = vk;
            }
            g_captureRow = -1;
        }

        // ---- Drawing helpers ----
        void Label(const char* text)
        {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(text);
            ImGui::SameLine(ImGui::GetFontSize() * 11.0f);
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
        }
        void Note(const char* text)
        {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", text);
        }
        template <size_t N>
        bool Choice(const char* id, int& current, const char* const (&items)[N])
        {
            bool changed = false;
            if (ImGui::BeginCombo(id, items[std::clamp(current, 0, int(N) - 1)]))
            {
                for (int i = 0; i < int(N); i++)
                {
                    bool selected = i == current;
                    if (ImGui::Selectable(items[i], selected) && !selected)
                    {
                        current = i;
                        changed = true;
                    }
                    if (selected)
                        ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            return changed;
        }

        // ---- Achievements ----
        // Decodes the achievement pictures (PNG, from the game's title
        // resource; Windows Imaging Component, SDL on Linux) into one texture of
        // 64x64 cells, which the DX12 backend uploads on the next frame.
        void BuildIcons()
        {
            std::vector<uint32_t> ids = achievements::ImageIds();
            if (ids.empty())
                return;
#ifdef _WIN32
            static thread_local bool comReady = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || true;
            (void)comReady;
            using Microsoft::WRL::ComPtr;
            ComPtr<IWICImagingFactory> wic;
            if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
            {
                LOG("[menu] Windows Imaging Component unavailable; achievements show without pictures");
                return;
            }
#endif
            constexpr int kCell = 64, kColumns = 16;
            int columns = std::min<int>(int(ids.size()), kColumns), rows = (int(ids.size()) + kColumns - 1) / kColumns;
            auto* tex = IM_NEW(ImTextureData)();
            tex->Create(ImTextureFormat_RGBA32, columns * kCell, rows * kCell);
            int placed = 0;
            for (uint32_t id : ids)
            {
                const std::vector<uint8_t>* png = achievements::Image(id);
                if (!png)
                    continue;
                std::vector<uint8_t> cell(size_t(kCell) * kCell * 4);
#ifndef _WIN32
                if (!sdlwin::DecodePng(*png, kCell, kCell, cell.data()))
                    continue;
#else
                ComPtr<IWICStream> stream;
                ComPtr<IWICBitmapDecoder> decoder;
                ComPtr<IWICBitmapFrameDecode> frame;
                ComPtr<IWICBitmapScaler> scaler;
                ComPtr<IWICFormatConverter> conv;
                UINT w = 0, h = 0;
                if (FAILED(wic->CreateStream(&stream)) ||
                    FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(png->data()), DWORD(png->size()))) ||
                    FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
                    FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h)) || !w || !h)
                    continue;
                IWICBitmapSource* source = frame.Get();
                if (w != kCell || h != kCell)
                {
                    if (FAILED(wic->CreateBitmapScaler(&scaler)) ||
                        FAILED(scaler->Initialize(frame.Get(), kCell, kCell, WICBitmapInterpolationModeFant)))
                        continue;
                    source = scaler.Get();
                }
                if (FAILED(wic->CreateFormatConverter(&conv)) ||
                    FAILED(conv->Initialize(source, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                    continue;
                if (FAILED(conv->CopyPixels(nullptr, kCell * 4, UINT(cell.size()), cell.data())))
                    continue;
#endif
                // Rows of the cell are tex->GetPitch() apart in the texture.
                int x = (placed % kColumns) * kCell, y = (placed / kColumns) * kCell;
                for (int row = 0; row < kCell; row++)
                    memcpy(tex->GetPixelsAt(x, y + row), cell.data() + size_t(row) * kCell * 4, kCell * 4);
                float tw = float(tex->Width), th = float(tex->Height);
                g_icons.uv.emplace_back(id, ImVec4(x / tw, y / th, (x + kCell) / tw, (y + kCell) / th));
                placed++;
            }
            if (!placed)
            {
                IM_DELETE(tex);
                LOG("[menu] couldn't decode the achievement pictures");
                return;
            }
            tex->UseColors = true;
            tex->UsedRect = ImTextureRect{ 0, 0, (unsigned short)tex->Width, (unsigned short)tex->Height };
            ImGui::RegisterUserTexture(tex);
            g_icons.tex = tex;
            LOG("[menu] %d achievement pictures", placed);
        }

        // Draws a picture `size` wide; darker while locked. False (nothing
        // drawn) if there is no picture.
        bool Icon(uint32_t imageId, float size, bool locked)
        {
            if (!g_icons.tex)
                return false;
            for (auto& [id, uv] : g_icons.uv)
                if (id == imageId)
                {
                    ImVec4 tint = locked ? ImVec4(0.35f, 0.35f, 0.35f, 0.9f) : ImVec4(1, 1, 1, 1);
                    ImGui::ImageWithBg(g_icons.tex->GetTexRef(), ImVec2(size, size), ImVec2(uv.x, uv.y), ImVec2(uv.z, uv.w),
                                       ImVec4(0, 0, 0, 0), tint);
                    return true;
                }
            return false;
        }

        std::string AchievementName(const achievements::Info& a)
        {
            if (a.secret && !a.unlocked)
                return "Secret achievement";
            if (!a.name.empty())
                return a.name;
            return "Achievement " + std::to_string(a.id);
        }

        void DrawAchievementsPage()
        {
            std::vector<achievements::Info> list = achievements::List();
            if (list.empty())
            {
                ImGui::TextWrapped("No achievements to show: the achievement list couldn't be read from the game's executable. "
                                   "Achievements you earn are still saved.");
                return;
            }
            uint32_t unlocked = 0, score = 0, maxScore = 0;
            for (const auto& a : list)
            {
                maxScore += a.gamerscore;
                if (a.unlocked)
                {
                    unlocked++;
                    score += a.gamerscore;
                }
            }
            static bool hideLocked = false;
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%u of %zu unlocked", unlocked, list.size());
            ImGui::SameLine();
            ImGui::TextDisabled("%u / %u G", score, maxScore);
            ImGui::SameLine();
            ImGui::Checkbox("Hide locked", &hideLocked);

            float fs = ImGui::GetFontSize();
            float iconSize = fs * 2.6f;
            if (ImGui::BeginChild("##achievements", ImVec2(0, fs * 19.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened))
            {
                bool first = true;
                for (const auto& a : list)
                {
                    if (hideLocked && !a.unlocked)
                        continue;
                    if (!first)
                        ImGui::Separator();
                    first = false;
                    ImGui::PushID(a.id);
                    if (!Icon(a.imageId, iconSize, !a.unlocked))
                        ImGui::Dummy(ImVec2(iconSize, iconSize));
                    ImGui::SameLine();
                    ImGui::BeginGroup();
                    std::string name = AchievementName(a);
                    if (a.unlocked)
                        ImGui::TextUnformatted(name.c_str());
                    else
                        ImGui::TextDisabled("%s", name.c_str());
                    ImGui::SameLine();
                    ImGui::TextDisabled("%u G", unsigned(a.gamerscore));
                    const std::string& text = a.unlocked ? a.description : (a.secret ? std::string("Keep playing to unlock this secret achievement.")
                                                                                      : (a.howTo.empty() ? a.description : a.howTo));
                    if (!text.empty())
                    {
                        ImGui::PushTextWrapPos(0.0f);
                        ImGui::TextDisabled("%s", text.c_str());
                        ImGui::PopTextWrapPos();
                    }
                    if (a.unlocked && a.unlockedAt > 0)
                    {
                        time_t t = time_t(a.unlockedAt);
                        tm local = {};
#ifdef _WIN32
                        localtime_s(&local, &t);
#else
                        localtime_r(&t, &local);
#endif
                        char date[64];
                        strftime(date, sizeof(date), "Unlocked %d %b %Y, %H:%M", &local);
                        ImGui::TextDisabled("%s", date);
                    }
                    ImGui::EndGroup();
                    ImGui::PopID();
                }
                if (first)
                    ImGui::TextDisabled("Nothing unlocked yet.");
            }
            ImGui::EndChild();
        }

        // The popup when an achievement unlocks: bottom centre, fades in
        // and out, takes no input.
        void DrawToast(float width, float height, float alpha)
        {
            float fs = ImGui::GetFontSize();
            ImGui::SetNextWindowPos(ImVec2(width * 0.5f, height - fs * 2.5f), ImGuiCond_Always, ImVec2(0.5f, 1.0f));
            ImGui::SetNextWindowBgAlpha(0.88f);
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, fs * 0.8f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(fs * 0.7f, fs * 0.6f));
            ImGuiWindowFlags wf = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                  ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing;
            if (ImGui::Begin("##achievement", nullptr, wf))
            {
                if (Icon(g_toast.imageId, fs * 3.0f, false))
                    ImGui::SameLine();
                ImGui::BeginGroup();
                ImGui::TextDisabled("Achievement unlocked");
                std::string name = g_toast.name.empty() ? "Achievement " + std::to_string(g_toast.id) : g_toast.name;
                if (g_toast.gamerscore)
                    ImGui::Text("%u G - %s", unsigned(g_toast.gamerscore), name.c_str());
                else
                    ImGui::TextUnformatted(name.c_str());
                ImGui::EndGroup();
            }
            ImGui::End();
            ImGui::PopStyleVar(3);
        }

        // ---- 60 fps game logic: timing fixes ----
        bool g_showUnread = false;

        void DrawTimingFixes()
        {
            const auto& st = settings::Get();
            if (!ImGui::CollapsingHeader("60 fps timing fixes (advanced)"))
                return;
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
            ImGui::TextUnformatted(
                "At 60 fps the game's time step and camera turn speed are already adjusted. If something still "
                "runs too fast, ticking the game's own timing values below holds them at their 60 fps value "
                "(1/30 s becomes 1/60, 30 becomes 60) while the game logic is at 60.");
            ImGui::TextDisabled(
                "Find: close the menu and play normally for a minute or two while the game's reads of each value "
                "are counted. Values read about once per frame (%u or more a second) are the likeliest. Tick one, "
                "check the speed (walking, a timer, an animation), and untick it if it breaks something.", st.logicFps);
            ImGui::PopTextWrapPos();

            float progress = 0;
            auto state = logicrate::GetFinderState(&progress);
            bool running = state == logicrate::FinderState::Scanning || state == logicrate::FinderState::Counting;
            if (running)
            {
                if (ImGui::Button("Stop"))
                    logicrate::StopFinder();
                ImGui::SameLine();
                char text[64];
                snprintf(text, sizeof(text), state == logicrate::FinderState::Scanning ? "Looking..." : "Counting reads %.0f%%", progress * 100.0f);
                ImGui::ProgressBar(progress, ImVec2(ImGui::GetFontSize() * 14.0f, 0), text);
            }
            else if (ImGui::Button(state == logicrate::FinderState::Idle ? "Find timing values" : "Find again"))
                logicrate::StartFinder();
            if (state == logicrate::FinderState::Unavailable)
                Note("Reads can't be counted here; all values are listed.");
            ImGui::SameLine();
            ImGui::Checkbox("Show values not read", &g_showUnread);

            std::vector<logicrate::Candidate> list = logicrate::FinderResults();
            // Fixes from settings.ini that the finder didn't list.
            for (const auto& f : logicrate::Fixes())
                if (std::none_of(list.begin(), list.end(), [&](const logicrate::Candidate& c) { return c.addr == f.addr; }))
                {
                    logicrate::Candidate c;
                    c.addr = f.addr;
                    c.f64 = f.f64;
                    c.value = f.custom ? f.value : 0;
                    c.reader = f.custom ? "(fixed value from settings.ini)" : "(from settings.ini)";
                    list.insert(list.begin(), c);
                }

            ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY;
            float rowsHeight = ImGui::GetFrameHeightWithSpacing() * 7.5f;
            if (ImGui::BeginTable("##fixes", 5, flags, ImVec2(0, rowsHeight)))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("Fix", ImGuiTableColumnFlags_WidthFixed);
                ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed);
                ImGui::TableSetupColumn("Reads/s", ImGuiTableColumnFlags_WidthFixed);
                ImGui::TableSetupColumn("Read by", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableHeadersRow();
                int shown = 0;
                for (const auto& c : list)
                {
                    bool fixed = logicrate::HasFix(c.addr);
                    if (!fixed && !g_showUnread && c.counted && c.readsPerSecond <= 0.0f)
                        continue;
                    shown++;
                    ImGui::PushID(int(c.addr));
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    if (ImGui::Checkbox("##use", &fixed))
                        logicrate::SetFix(c.addr, c.f64, fixed);
                    ImGui::TableNextColumn();
                    ImGui::Text("%08X%s", c.addr, c.f64 ? " (d)" : "");
                    ImGui::TableNextColumn();
                    if (c.value != 0)
                        ImGui::Text("%.6g", c.value);
                    ImGui::TableNextColumn();
                    if (c.counted)
                        ImGui::Text("%.0f", c.readsPerSecond);
                    else
                        ImGui::TextDisabled("-");
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("%s", c.reader.c_str());
                    ImGui::PopID();
                }
                if (!shown)
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled(running ? "Counting..." : list.empty() ? "Nothing yet." : "No value was read.");
                }
                ImGui::EndTable();
            }
            if (st.logicFps != 60)
                ImGui::TextDisabled("Fixes only apply while Game logic is set to 60 fps.");
        }
        void DrawInternetSettings();
        void DrawUpdates();

        // Saves: going back to a backup, and opening every mission. Read from
        // disk when the menu opens and after each change (g_saves.stale).
        struct
        {
            bool stale = true, failed = false;
            std::vector<std::string> backups;
            saves::Changes pending;
            int chosen = 0;
        } g_saves;

        // "20261227-180420" as "27 Dec 2026, 18:04:20".
        std::string BackupLabel(const std::string& name)
        {
            tm t = {};
            char text[64];
            if (sscanf(name.c_str(), "%4d%2d%2d-%2d%2d%2d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6 ||
                t.tm_mon < 1 || t.tm_mon > 12)
                return name;
            t.tm_year -= 1900;
            t.tm_mon -= 1;
            return strftime(text, sizeof(text), "%d %b %Y, %H:%M:%S", &t) ? text : name;
        }

        void DrawSaves()
        {
            ImGui::SeparatorText("Saves");
            if (g_saves.stale)
            {
                g_saves.stale = false;
                g_saves.backups = saves::Backups();
                g_saves.pending = saves::Pending();
                g_saves.chosen = 0;
            }
            auto change = [](const saves::Changes& c) {
                g_saves.failed = !saves::SetPending(c);
                g_saves.stale = true;
            };
            saves::Changes next = g_saves.pending;
            Label("Go back to a backup");
            if (g_saves.backups.empty())
                ImGui::TextDisabled("None yet. One is made at each start after the saves changed.");
            else
            {
                g_saves.chosen = std::clamp(g_saves.chosen, 0, int(g_saves.backups.size()) - 1);
                if (ImGui::BeginCombo("##backup", BackupLabel(g_saves.backups[size_t(g_saves.chosen)]).c_str()))
                {
                    for (int i = 0; i < int(g_saves.backups.size()); i++)
                        if (ImGui::Selectable(BackupLabel(g_saves.backups[size_t(i)]).c_str(), i == g_saves.chosen))
                            g_saves.chosen = i;
                    ImGui::EndCombo();
                }
                ImGui::SameLine();
                if (ImGui::Button("Use it"))
                {
                    next.restore = g_saves.backups[size_t(g_saves.chosen)];
                    change(next);
                }
            }
            if (!g_saves.pending.unlock && ImGui::Button("Unlock all missions"))
            {
                next.unlock = true;
                change(next);
            }
            if (g_saves.pending.Any())
            {
                std::string what = "At the next start:";
                if (!g_saves.pending.restore.empty())
                    what += " go back to the saves of " + BackupLabel(g_saves.pending.restore) + ".";
                if (g_saves.pending.unlock)
                    what += " Unlock all missions.";
                ImGui::TextWrapped("%s Your saves are backed up first.", what.c_str());
                if (ImGui::Button("Don't change my saves"))
                    change({});
            }
            if (g_saves.failed)
                ImGui::TextWrapped("That couldn't be saved. Is the game's folder read-only?");
        }

        void DrawSettingsPage()
        {
            settings::Settings& st = settings::Get();
            using settings::DisplayMode;

            ImGui::SeparatorText("Display");
            {
                static const char* const modes[] = { "Windowed", "Borderless window", "Fullscreen (borderless)" };
                int m = st.displayMode == DisplayMode::Fullscreen ? 2 : st.displayMode == DisplayMode::BorderlessWindow ? 1 : 0;
                Label("Display mode");
                if (Choice("##mode", m, modes))
                {
                    st.displayMode = m == 2 ? DisplayMode::Fullscreen : m == 1 ? DisplayMode::BorderlessWindow : DisplayMode::Windowed;
                    Post(kMsgApplyDisplay);
                }
            }
            {
                char current[32];
                snprintf(current, sizeof(current), "%u x %u", st.windowWidth, st.windowHeight);
                bool fullscreen = st.displayMode == settings::DisplayMode::Fullscreen;
                Label("Window size");
                ImGui::BeginDisabled(fullscreen);
                if (ImGui::BeginCombo("##size", current))
                {
                    for (auto& s : g_sizes)
                    {
                        char text[32];
                        snprintf(text, sizeof(text), "%u x %u", s.first, s.second);
                        bool selected = s.first == st.windowWidth && s.second == st.windowHeight;
                        if (ImGui::Selectable(text, selected) && !selected)
                        {
                            st.windowWidth = s.first;
                            st.windowHeight = s.second;
                            Post(kMsgApplyDisplay);
                        }
                        if (selected)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                ImGui::EndDisabled();
                if (fullscreen)
                    Note("Fullscreen uses your desktop resolution.");
            }
            {
                static const char* const rates[] = { "30 (original)", "60", "120", "144", "Unlimited" };
                static const uint32_t values[] = { 30, 60, 120, 144, 0 };
                int r = 0;
                for (int i = 0; i < 5; i++)
                    if (values[i] == st.frameRate)
                        r = i;
                Label("Frame rate");
                if (Choice("##fps", r, rates))
                {
                    st.frameRate = values[r];
                    d3d12::SetFrameRate(st.frameRate);
                }
                if (st.frameRate == 0 || st.frameRate > st.logicFps)
                    Note(st.logicFps == 60 ? "In-between frames are blended; the game runs at 60." : "In-between frames are blended; the game runs at 30.");
                else if (st.frameRate < st.logicFps)
                    Note("Shows all 60 of the game's frames.");
            }
            {
                static const char* const speeds[] = { "30 fps (original)", "60 fps (experimental)" };
                int g = st.logicFps == 60 ? 1 : 0;
                Label("Game logic");
                if (Choice("##logic", g, speeds))
                {
                    st.logicFps = g ? 60u : 30u;
                    logicrate::SetFps(st.logicFps);
                    d3d12::SetFrameRate(st.frameRate); // blend only above the game's rate
                }
                if (st.logicFps == 60)
                {
                    float measured = logicrate::MeasuredGameFps();
                    char text[64];
                    if (logicrate::SlowedDown())
                        snprintf(text, sizeof(text), "At 30 for now: this PC is too slow for 60 here.");
                    else if (measured > 1.0f)
                        snprintf(text, sizeof(text), "The game is making %.0f frames a second.", measured);
                    else
                        snprintf(text, sizeof(text), "Experimental: some things may still run fast.");
                    Note(text);
                    Label("Go back to 30 when too slow");
                    ImGui::Checkbox("##fallback", &st.logicFallback);
                    Note("Otherwise the game plays in slow motion when this PC can't make 60.");
                }
            }
            Label("Show frame rate");
            ImGui::Checkbox("##showfps", &st.showFps);
            Note("Frames shown per second, and the game's own rate.");
            Label("Vertical sync");
            ImGui::Checkbox("##vsync", &st.vsync);
            Note("Prevents tearing.");
            {
                static const char* const aa[] = { "Off", "FXAA (smooths edges)" };
                int a = st.antiAliasing ? 1 : 0;
                Label("Anti-aliasing");
                if (Choice("##aa", a, aa))
                    st.antiAliasing = uint32_t(a);
            }
            {
                static const char* const scales[] = { "1280 x 720 (original)", "2560 x 1440 (2x)", "3840 x 2160 (3x)", "5120 x 2880 (4x)" };
                int s = int(st.renderScale) - 1;
                Label("Render resolution");
                if (Choice("##scale", s, scales))
                    st.renderScale = uint32_t(s + 1);
                if (st.renderScale != g_startScale)
                    Note("Used from the next start.");
            }
            {
                static const char* const aspects[] = { "Auto (match the screen)", "4:3", "16:10", "16:9 (original)", "21:9 (ultrawide)", "32:9 (super ultrawide)" };
                int a = int(st.aspectRatio);
                Label("Aspect ratio");
                if (Choice("##aspect", a, aspects))
                    st.aspectRatio = settings::AspectRatio(a);
                if (st.aspectRatio != g_startAspect)
                    Note("Used from the next start.");
            }

            {
                // In steps of 5%, so a controller gets through it quickly.
                int step = (int(st.fieldOfView) - 100) / 5;
                char text[16] = "Original";
                if (st.fieldOfView != 100)
                    snprintf(text, sizeof(text), "%u%%%%", st.fieldOfView);
                Label("Field of view");
                if (ImGui::SliderInt("##fov", &step, 0, 20, text, ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput))
                    st.fieldOfView = uint32_t(100 + step * 5);
            }

            {
                static const char* const sizes[] = { "Normal", "Large", "Larger" };
                int m = st.menuScale >= 150 ? 2 : st.menuScale >= 125 ? 1 : 0;
                Label("Menu size");
                if (Choice("##menusize", m, sizes))
                    st.menuScale = m == 2 ? 150 : m == 1 ? 125 : 100;
            }

            DrawTimingFixes();

            ImGui::SeparatorText("Online");
            Label("Player name");
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.5f);
            if (ImGui::InputText("##name", g_nameBuf, sizeof(g_nameBuf)))
                ApplyName(g_nameBuf);
            ImGui::SameLine();
            // A controller can't type: a keyboard drawn in the menu instead.
            if (ImGui::Button("Keyboard..."))
            {
                snprintf(g_keyboardBuf, sizeof(g_keyboardBuf), "%s", g_nameBuf);
                g_keyboardLower = false;
                g_keyboardOpen = true;
            }
            if (st.playerName != g_startName)
                Note("Used from the next start.");
            ImGui::Checkbox("Voice chat (uses your microphone in online games)", &st.voiceChat);
            if (st.voiceChat != g_startVoice)
                Note("Used from the next online game.");
            DrawInternetSettings();
            DrawSaves();
            DrawUpdates();

            ImGui::SeparatorText("Problems");
            static std::string reportZip;
            static bool reportFailed = false;
            if (ImGui::Button("Save a problem report"))
            {
                reportZip = report::Save();
                reportFailed = reportZip.empty();
            }
            if (!reportZip.empty())
                ImGui::TextWrapped("Saved %s in the game's folder. Attach it to your bug report.", reportZip.c_str());
            else if (reportFailed)
                ImGui::TextWrapped("Couldn't write the report. Send runtime.log from the game's folder instead.");
            else
                ImGui::TextDisabled("Logs and settings in one file, without your name or internet addresses. Nothing is sent.");

            ImGui::SeparatorText("Startup");
            ImGui::Checkbox("Skip the logos when the game starts", &st.skipLogos);
#ifdef _WIN32
            ImGui::Checkbox("Open the settings window before the game starts", &st.showLauncher);
#endif
        }

        // Updates (updater.h). Copies built from source have none.
        void DrawUpdates()
        {
            updater::Status us = updater::Get();
            if (!us.enabled)
                return;
            using updater::State;
            ImGui::SeparatorText("Updates");
            ImGui::Checkbox("Check for new versions when the game starts", &settings::Get().checkUpdates);
            switch (us.state)
            {
            case State::Checking:
                ImGui::TextUnformatted("Checking...");
                break;
            case State::Available:
                ImGui::TextWrapped("Version %s is available (this is %s).", us.version.c_str(), updater::Version());
                if (us.canInstall)
                {
                    char label[64];
                    snprintf(label, sizeof(label), "Download (%.0f MB)", double(us.total) / 1e6);
                    if (ImGui::Button(label))
                        updater::Download();
                    ImGui::SameLine();
                }
                if (ImGui::Button("Open the download page"))
                    updater::OpenReleasePage();
                break;
            case State::Downloading:
                ImGui::ProgressBar(us.total ? float(double(us.done) / double(us.total)) : 0.0f, ImVec2(ImGui::GetFontSize() * 14.0f, 0));
                ImGui::SameLine();
                if (ImGui::Button("Cancel##update"))
                    updater::Cancel();
                ImGui::TextDisabled("You can keep playing while it downloads.");
                break;
            case State::Unpacking:
                ImGui::TextUnformatted("Unpacking...");
                break;
            case State::Ready:
                ImGui::TextWrapped("Version %s is ready to install.", us.version.c_str());
                if (ImGui::Button("Install and close the game..."))
                    g_updateAsked = true;
                break;
            default:
                if (us.state == State::Failed)
                    ImGui::TextWrapped("Updating didn't work: %s.", us.error.c_str());
                else if (us.state == State::UpToDate)
                    ImGui::Text("This is the newest version (%s).", updater::Version());
                else
                    ImGui::Text("This is version %s.", updater::Version());
                if (ImGui::Button("Check now"))
                    updater::Check();
                break;
            }
        }

        void DrawUpdateQuestion(float width, float height)
        {
            const char* title = "Install the update?";
            if (g_updateAsked && !ImGui::IsPopupOpen(title))
                ImGui::OpenPopup(title);
            ImGui::SetNextWindowPos(ImVec2(width * 0.5f, height * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
                return;
            ImGui::TextUnformatted("The game closes and is built again, which takes a few minutes.");
            ImGui::TextUnformatted("Progress since your last save will be lost.");
            ImGui::Spacing();
            float bw = ImGui::GetFontSize() * 7.0f;
            if (ImGui::Button("Install", ImVec2(bw, 0)))
            {
                g_updateAsked = false;
                ImGui::CloseCurrentPopup();
                settings::Save();
                if (updater::Install())
                    Post(kMsgQuit);
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(bw, 0)) || !g_updateAsked)
            {
                g_updateAsked = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SetItemDefaultFocus();
            ImGui::EndPopup();
        }

        // Internet play: how to host or join, and whether it's working.
        void DrawInternetSettings()
        {
            settings::Settings& st = settings::Get();
            ImGui::Checkbox("Internet play (with friends outside this network)", &st.internetPlay);
            if (st.internetPlay)
            {
                Label("Address to join");
                if (ImGui::InputTextWithHint("##join", "empty to host, e.g. 203.0.113.7:3078 to join", g_joinBuf, sizeof(g_joinBuf)))
                    st.joinAddress = g_joinBuf;
                Label("Port");
                int port = int(st.internetPort);
                if (ImGui::InputInt("##port", &port, 0, 0))
                    st.internetPort = uint32_t(std::clamp(port, 1024, 65535));
                Label("Password (optional)");
                if (ImGui::InputText("##ipassword", g_passwordBuf, sizeof(g_passwordBuf), ImGuiInputTextFlags_Password))
                    st.internetPassword = g_passwordBuf;
                ImGui::Checkbox("Open the port on my router automatically (UPnP)", &st.upnp);
            }
            if (st.internetPlay != g_startInternet || st.internetPort != g_startPort || st.joinAddress != g_startJoin ||
                st.internetPassword != g_startPassword || st.upnp != g_startUpnp)
                ImGui::TextDisabled("Internet play changes are used from the next start.");

            tunnel::Status ns = tunnel::GetStatus();
            if (ns.running)
            {
                ImGui::TextWrapped("Internet play is on: UDP port %u, %zu other player(s) connected.", ns.port, ns.players);
                if (!ns.publicAddress.empty())
                    ImGui::TextWrapped("Friends can join you at %s:%u.", ns.publicAddress.c_str(), ns.port);
                else
                {
                    if (!ns.upnp.empty())
                        ImGui::TextWrapped("Router: %s.", ns.upnp.c_str());
                    ImGui::TextDisabled("To host, forward UDP port %u on your router to this PC, then give friends your", ns.port);
                    ImGui::TextDisabled("internet address (search \"what is my IP\") and the port.");
                }
            }
            else if (!ns.error.empty())
                ImGui::TextWrapped("Internet play didn't start (%s), so this game is on LAN only.", ns.error.c_str());
        }

        void DrawControlsPage()
        {
            settings::Settings& st = settings::Get();
            ImGui::TextWrapped("Click a key (or press A on it) to change it, then press a key or mouse button. Backspace clears it, "
                               "Esc or B cancels. A controller keeps working too, with its usual buttons.");
            float rowsHeight = ImGui::GetFrameHeightWithSpacing() * 9.5f;
            ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY;
            if (ImGui::BeginTable("##bindings", 3, flags, ImVec2(0, rowsHeight)))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("Controller input", ImGuiTableColumnFlags_WidthStretch, 1.2f);
                ImGui::TableSetupColumn("Key 1", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                ImGui::TableSetupColumn("Key 2", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                ImGui::TableHeadersRow();
                for (int a = 0; a < input::ActionCount; a++)
                {
                    ImGui::PushID(a);
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(input::ActionLabel(a));
                    for (int slot = 0; slot < 2; slot++)
                    {
                        ImGui::TableNextColumn();
                        ImGui::PushID(slot);
                        bool waiting = g_captureRow == a && g_captureSlot == slot;
                        const char* name = waiting ? "Press a key..." : st.keys[a][slot] ? input::KeyName(st.keys[a][slot]) : "-";
                        if (ImGui::Button(name, ImVec2(-FLT_MIN, 0)))
                        {
                            g_captureRow = a;
                            g_captureSlot = slot;
                        }
                        ImGui::PopID();
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            if (ImGui::Button("Reset all keys"))
            {
                input::DefaultBindings(st.keys);
                g_captureRow = -1;
            }

            ImGui::SeparatorText("Mouse");
            bool mouseLook = st.mouseLook;
            if (ImGui::Checkbox("Aim and look with the mouse", &mouseLook))
                st.mouseLook = mouseLook;
            ImGui::BeginDisabled(!st.mouseLook);
            ImGui::Checkbox("Direct camera control (1:1, recommended)", &st.directCamera);
            int sens = int(st.mouseSensitivity), curve = int(st.mouseCurve);
            Label("Mouse sensitivity");
            if (ImGui::SliderInt("##sens", &sens, 1, 100))
                st.mouseSensitivity = uint32_t(sens);
            ImGui::BeginDisabled(st.directCamera);
            Label("Fine-aim boost");
            if (ImGui::SliderInt("##curve", &curve, 20, 100))
                st.mouseCurve = uint32_t(curve);
            Note(st.directCamera ? "Only without direct camera control." : "Lower: small movements move the view more.");
            ImGui::EndDisabled();
            ImGui::Checkbox("Invert vertical mouse look", &st.invertY);
            ImGui::EndDisabled();

            ImGui::SeparatorText("Controller");
            int vib = int(st.vibration);
            Label("Vibration");
            if (ImGui::SliderInt("##vib", &vib, 0, 100, vib ? "%d%%" : "Off"))
                st.vibration = uint32_t(vib);
        }

        // On-screen keyboard for the player name: D-pad or stick to move, A
        // types, X deletes, Y switches case, Start or Done keeps the name, B
        // cancels.
        void DrawKeyboard(float width, float height)
        {
            // B cancels (handled here: ImGui may close the window itself on B).
            if (g_keyboardOpen && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
                g_keyboardOpen = false;
            if (g_keyboardOpen && !ImGui::IsPopupOpen("Player name"))
                ImGui::OpenPopup("Player name");
            ImGui::SetNextWindowPos(ImVec2(width * 0.5f, height * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            if (!ImGui::BeginPopupModal("Player name", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
                return;
            float fs = ImGui::GetFontSize();
            size_t len = strlen(g_keyboardBuf);
            ImGui::Text("%s_", g_keyboardBuf);
            ImGui::TextDisabled("%zu of 15 characters", len);
            ImGui::Spacing();
            static const char* const rows[] = { "1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM" };
            for (int r = 0; r < 4; r++)
            {
                ImGui::PushID(r);
                for (int i = 0; rows[r][i]; i++)
                {
                    char c = rows[r][i];
                    if (g_keyboardLower && c >= 'A' && c <= 'Z')
                        c = char(c - 'A' + 'a');
                    char label[2] = { c, 0 };
                    if (i)
                        ImGui::SameLine();
                    ImGui::PushID(i);
                    if (ImGui::Button(label, ImVec2(fs * 2.0f, fs * 2.0f)) && len < 15)
                    {
                        g_keyboardBuf[len++] = c;
                        g_keyboardBuf[len] = 0;
                    }
                    if (r == 1 && i == 0 && ImGui::IsWindowAppearing())
                        ImGui::SetItemDefaultFocus();
                    ImGui::PopID();
                }
                ImGui::PopID();
            }
            float wide = fs * 4.5f;
            if (ImGui::Button("Space", ImVec2(wide, 0)) && len < 15 && len > 0)
            {
                g_keyboardBuf[len++] = ' ';
                g_keyboardBuf[len] = 0;
            }
            ImGui::SameLine();
            if ((ImGui::Button("Delete (X)", ImVec2(wide, 0)) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft)) && len > 0)
                g_keyboardBuf[--len] = 0;
            ImGui::SameLine();
            if (ImGui::Button(g_keyboardLower ? "ABC (Y)" : "abc (Y)", ImVec2(wide, 0)) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false))
                g_keyboardLower = !g_keyboardLower;
            ImGui::Spacing();
            bool done = ImGui::Button("Done (Start)", ImVec2(wide * 1.5f, 0)) || ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false);
            ImGui::SameLine();
            bool cancel = ImGui::Button("Cancel (B)", ImVec2(wide * 1.5f, 0));
            if (done)
            {
                ApplyName(g_keyboardBuf);
                snprintf(g_nameBuf, sizeof(g_nameBuf), "%s", settings::Get().playerName.c_str());
            }
            if (done || cancel || !g_keyboardOpen)
            {
                g_keyboardOpen = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        void DrawMenu(float width, float height)
        {
            ImGuiIO& io = ImGui::GetIO();
            // Dim the game behind the menu.
            ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 140));

            // Controller: B backs out one step (a key being bound, the quit
            // question, then the menu itself; ImGui closes an open list or
            // the keyboard first), LB / RB switch pages.
            bool idle = !g_popupLastFrame && !g_activeLastFrame && !g_keyboardOpen;
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && !g_keyboardOpen)
            {
                if (g_captureRow >= 0)
                    g_captureRow = -1;
                else if (g_quitAsked)
                    g_quitAsked = false;
                else if (g_updateAsked)
                    g_updateAsked = false;
                else if (idle)
                    Post(kMsgClose);
            }
            if (idle && g_captureRow < 0 && !g_quitAsked && !g_updateAsked)
            {
                // Pages in tab order: Settings, Controls, Achievements.
                constexpr int kPages = int(Page::Achievements) + 1;
                if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false))
                    g_pageRequest = (int(g_page) + kPages - 1) % kPages;
                if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false))
                    g_pageRequest = (int(g_page) + 1) % kPages;
            }

            float fs = ImGui::GetFontSize();
            if (g_focusMenu)
            {
                ImGui::SetNextWindowFocus();
                g_focusMenu = false;
            }
            ImGui::SetNextWindowPos(ImVec2(width * 0.5f, height * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(ImVec2(std::min(width * 0.95f, fs * 32.0f), 0), ImGuiCond_Always);
            ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(width, height * 0.95f));
            ImGuiWindowFlags wf = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                  ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize;
            if (ImGui::Begin("Vampire Rain", nullptr, wf))
            {
                ImGui::TextUnformatted("Vampire Rain");
                ImGui::Spacing();
                if (ImGui::BeginTabBar("##pages"))
                {
                    auto tabFlags = [](Page p) {
                        return g_pageRequest == int(p) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
                    };
                    ImGuiTabItemFlags settingsFlags = tabFlags(Page::Settings), controlsFlags = tabFlags(Page::Controls),
                                      achievementsFlags = tabFlags(Page::Achievements);
                    g_pageRequest = -1;
                    if (ImGui::BeginTabItem("Settings", nullptr, settingsFlags))
                    {
                        g_page = Page::Settings;
                        DrawSettingsPage();
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Controls", nullptr, controlsFlags))
                    {
                        g_page = Page::Controls;
                        DrawControlsPage();
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Achievements", nullptr, achievementsFlags))
                    {
                        g_page = Page::Achievements;
                        DrawAchievementsPage();
                        ImGui::EndTabItem();
                    }
                    ImGui::EndTabBar();
                }
                if (g_page != Page::Controls)
                    g_captureRow = -1;

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                float bw = fs * 7.0f;
                if (ImGui::Button("Resume", ImVec2(bw, 0)))
                    Post(kMsgClose);
                ImGui::SameLine();
                if (ImGui::Button("Quit game", ImVec2(bw, 0)))
                    g_quitAsked = true;
                ImGui::SameLine();
                ImGui::TextDisabled(g_padConnected ? "B or Start: back to the game, LB / RB: page" : "Esc: back to the game");

                if (g_quitAsked && !ImGui::IsPopupOpen("Quit the game?"))
                    ImGui::OpenPopup("Quit the game?");
                ImGui::SetNextWindowPos(ImVec2(width * 0.5f, height * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
                if (ImGui::BeginPopupModal("Quit the game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
                {
                    ImGui::TextUnformatted("Progress since your last save will be lost.");
                    ImGui::Spacing();
                    if (ImGui::Button("Quit", ImVec2(bw, 0)))
                        Post(kMsgQuit);
                    ImGui::SameLine();
                    if (ImGui::Button("Cancel", ImVec2(bw, 0)) || !g_quitAsked)
                    {
                        g_quitAsked = false;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::SetItemDefaultFocus();
                    ImGui::EndPopup();
                }
            }
            DrawUpdateQuestion(width, height);
            DrawKeyboard(width, height);
            ImGui::End();

            // Controller Start returns to the game (it's Done on the keyboard).
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false) && idle)
                Post(kMsgClose);
            g_popupLastFrame = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
            g_activeLastFrame = ImGui::IsAnyItemActive();
        }

        // Frame rate counter: frames drawn in the last half second or more.
        std::chrono::steady_clock::time_point g_fpsStart;
        uint32_t g_fpsFrames = 0;
        float g_fps = 0.0f, g_fpsWorst = 0.0f, g_fpsLongest = 0.0f;
        std::chrono::steady_clock::time_point g_fpsLast;

        void CountFrame(std::chrono::steady_clock::time_point now)
        {
            const float frame = std::chrono::duration<float>(now - g_fpsLast).count();
            g_fpsLast = now;
            if (frame > 1.0f) // first frame, or switched on again
            {
                g_fpsStart = now;
                g_fpsFrames = 0;
                g_fps = g_fpsLongest = 0.0f;
                return;
            }
            g_fpsFrames++;
            g_fpsLongest = std::max(g_fpsLongest, frame);
            const float t = std::chrono::duration<float>(now - g_fpsStart).count();
            if (t >= 0.5f)
            {
                g_fps = float(g_fpsFrames) / t;
                g_fpsWorst = g_fpsLongest * 1000.0f;
                g_fpsStart = now;
                g_fpsFrames = 0;
                g_fpsLongest = 0.0f;
            }
        }

        // Top left, above the game's life bar.
        void DrawFps()
        {
            if (g_fps <= 0.0f)
                return;
            char text[96];
            const float game = logicrate::MeasuredGameFps();
            if (game > 1.0f)
                snprintf(text, sizeof(text), "%.0f FPS  (game %.0f, slowest %.0f ms)", g_fps, game, g_fpsWorst);
            else
                snprintf(text, sizeof(text), "%.0f FPS  (slowest %.0f ms)", g_fps, g_fpsWorst);
            const float fs = ImGui::GetFontSize();
            ImDrawList* dl = ImGui::GetForegroundDrawList();
            const ImVec2 at(fs * 0.5f, fs * 0.25f), size = ImGui::CalcTextSize(text);
            dl->AddRectFilled(ImVec2(at.x - fs * 0.3f, at.y - fs * 0.1f), ImVec2(at.x + size.x + fs * 0.3f, at.y + size.y + fs * 0.1f),
                              IM_COL32(0, 0, 0, 130), fs * 0.2f);
            dl->AddText(at, IM_COL32(150, 235, 130, 255), text);
        }

        void DrawHint(float width, const std::string& update)
        {
            float fs = ImGui::GetFontSize();
            ImGui::SetNextWindowPos(ImVec2(width - fs, fs), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
            ImGui::SetNextWindowBgAlpha(0.6f);
            ImGuiWindowFlags wf = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                  ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing;
            if (ImGui::Begin("##hint", nullptr, wf) && !update.empty())
                ImGui::Text("Version %s is available. Press Esc and look under Updates.", update.c_str());
            else
                ImGui::TextUnformatted(input::PadForPlayer(0) >= 0 ? "Press Esc, or Back + Start on the controller, for settings and controls"
                                                                   : "Press Esc for settings and controls");
            ImGui::End();
        }
    }

    bool Available() { return g_ready; }
    bool IsOpen() { return g_open; }
    bool Visible()
    {
        if (updater::TakeNotice())
            g_updateHint = true;
        return g_ready && (settings::Get().showFps || g_open || g_hint || g_updateHint || g_toastActive || achievements::ToastWaiting());
    }

    void Open()
    {
        if (!g_ready || g_open)
            return;
        auto sizes = settings::WindowSizes();
        std::lock_guard lock(g_mutex);
        g_sizes = std::move(sizes);
        const auto& st = settings::Get();
        snprintf(g_nameBuf, sizeof(g_nameBuf), "%s", st.playerName.c_str());
        snprintf(g_joinBuf, sizeof(g_joinBuf), "%s", st.joinAddress.c_str());
        snprintf(g_passwordBuf, sizeof(g_passwordBuf), "%s", st.internetPassword.c_str());
        g_quitAsked = false;
        g_saves.stale = true;
        g_saves.failed = false;
        g_captureRow = -1;
        g_hint = false;
        g_updateHint = false;
        g_keyboardOpen = false;
        g_pageRequest = -1;
        g_popupLastFrame = g_activeLastFrame = false;
        g_focusMenu = true;
        {
            // Buttons already down (Back + Start, which opened the menu) count
            // only once they have been let go.
            uint8_t lt, rt;
            int16_t lx, ly, rx, ry;
            if (!input::ReadPad(g_padHeld, lt, rt, lx, ly, rx, ry))
                g_padHeld = 0;
        }
        ImGuiIO& io = ImGui::GetIO();
        io.ClearEventsQueue();
        io.ClearInputKeys();
#ifdef _WIN32
        POINT p;
        if (GetCursorPos(&p) && ScreenToClient(g_hwnd, &p))
            io.AddMousePosEvent(float(p.x), float(p.y));
#endif
        io.AddFocusEvent(true);
        input::SetMenuOpen(true);
        input::SetCapture(false); // show the cursor
        input::StopVibration();
        g_open = true;
    }

    void Close()
    {
        if (!g_open)
            return;
        {
            std::lock_guard lock(g_mutex);
            g_open = false;
            g_captureRow = -1;
            g_quitAsked = g_updateAsked = false;
            g_keyboardOpen = false;
            ImGui::GetIO().ClearInputKeys();
        }
        settings::Save();
        input::SetMenuOpen(false);
#ifdef _WIN32
        input::SetCapture(GetForegroundWindow() == g_hwnd);
#else
        sdlwin::SetTextInput(false);
        input::SetCapture(sdlwin::Focused());
#endif
    }

    void OnEscape()
    {
        if (!g_open)
        {
            Open();
            return;
        }
        {
            std::lock_guard lock(g_mutex);
            if (g_captureRow >= 0)
            {
                g_captureRow = -1;
                return;
            }
            if (g_quitAsked || g_updateAsked)
            {
                g_quitAsked = g_updateAsked = false;
                return;
            }
        }
        Close();
    }

#ifndef _WIN32
    namespace
    {
        std::string g_clipboard; // as it was at the last Ctrl+V

        ImGuiKey ToImGuiKey(uint16_t vk)
        {
            if (vk >= 'A' && vk <= 'Z')
                return ImGuiKey(ImGuiKey_A + (vk - 'A'));
            if (vk >= '0' && vk <= '9')
                return ImGuiKey(ImGuiKey_0 + (vk - '0'));
            switch (vk)
            {
            case VK_TAB: return ImGuiKey_Tab;
            case VK_LEFT: return ImGuiKey_LeftArrow;
            case VK_RIGHT: return ImGuiKey_RightArrow;
            case VK_UP: return ImGuiKey_UpArrow;
            case VK_DOWN: return ImGuiKey_DownArrow;
            case VK_PRIOR: return ImGuiKey_PageUp;
            case VK_NEXT: return ImGuiKey_PageDown;
            case VK_HOME: return ImGuiKey_Home;
            case VK_END: return ImGuiKey_End;
            case VK_INSERT: return ImGuiKey_Insert;
            case VK_DELETE: return ImGuiKey_Delete;
            case VK_BACK: return ImGuiKey_Backspace;
            case VK_SPACE: return ImGuiKey_Space;
            case VK_RETURN: return ImGuiKey_Enter;
            case VK_ESCAPE: return ImGuiKey_Escape;
            }
            return ImGuiKey_None;
        }
    }

    bool HandleInput(const InputEvent& e)
    {
        if (!g_open)
            return false;
        std::lock_guard lock(g_mutex);
        const bool press = e.kind == InputEvent::Key || e.kind == InputEvent::Button;
        if (g_captureRow >= 0 && press)
        {
            if (e.down && e.vk)
                Bind(e.vk == VK_BACK || e.vk == VK_DELETE ? 0xFFFE : e.vk);
            return true;
        }
        ImGuiIO& io = ImGui::GetIO();
        switch (e.kind)
        {
        case InputEvent::Key:
            io.AddKeyEvent(ImGuiMod_Ctrl, e.ctrl);
            io.AddKeyEvent(ImGuiMod_Shift, e.shift);
            io.AddKeyEvent(ImGuiMod_Alt, e.alt);
            if (e.text)
                g_clipboard = e.text;
            if (ImGuiKey key = ToImGuiKey(e.vk); key != ImGuiKey_None)
                io.AddKeyEvent(key, e.down);
            break;
        case InputEvent::Button:
        {
            const int button = e.vk == VK_LBUTTON ? 0 : e.vk == VK_RBUTTON ? 1 : e.vk == VK_MBUTTON ? 2 : e.vk == VK_XBUTTON1 ? 3 : 4;
            io.AddMousePosEvent(e.x, e.y);
            io.AddMouseButtonEvent(button, e.down);
            break;
        }
        case InputEvent::Move: io.AddMousePosEvent(e.x, e.y); break;
        case InputEvent::Wheel: io.AddMouseWheelEvent(e.x, e.y); break;
        case InputEvent::Text: io.AddInputCharactersUTF8(e.text); break;
        }
        return true;
    }

    bool HandleMessage(void*, unsigned, uintptr_t, intptr_t) { return false; }
#else
    bool HandleMessage(void* hwnd, unsigned msg, uintptr_t wp, intptr_t lp)
    {
        if (!g_open)
            return false;
        std::lock_guard lock(g_mutex);
        if (g_captureRow >= 0 && CaptureMessage(msg, WPARAM(wp), LPARAM(lp)))
            return true;
        if (msg == WM_SETCURSOR)
            return false;
        ImGui_ImplWin32_WndProcHandler(HWND(hwnd), msg, WPARAM(wp), LPARAM(lp));
        switch (msg)
        {
        // Keyboard and mouse belong to the menu while it is open.
        case WM_KEYDOWN: case WM_KEYUP: case WM_CHAR:
        case WM_MOUSEMOVE: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
            return true;
        }
        return false;
    }
#endif

    bool Init(void* hwnd, ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12DescriptorHeap* srvHeap,
              uint64_t srvCpu, uint64_t srvGpu, uint32_t srvIncrement, uint32_t srvCount, int rtvFormat)
    {
        std::lock_guard lock(g_mutex);
        if (g_ready)
            return true;
        g_hwnd = HWND(hwnd);
        g_srv.cpu = srvCpu;
        g_srv.gpu = srvGpu;
        g_srv.increment = srvIncrement;
        g_srv.count = srvCount;
        g_srv.used.assign(srvCount, false);

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;  // nothing to remember between starts
        io.LogFilename = nullptr;
        // The game hides and confines the cursor itself (input::SetCapture);
        // the menu must not change it from the render thread.
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NoMouseCursorChange;

        // Windows' UI font, scaled with the window. Wine and Proton don't have
        // Segoe UI: Arial (Proton ships a look-alike) or Wine's own Tahoma
        // then, and ImGui's built-in font if none of them is there.
        // On Linux, the usual interface fonts of the big distributions.
        bool fontLoaded = false;
#ifndef _WIN32
        for (const char* path : { "/usr/share/fonts/google-noto-vf/NotoSans[wght].ttf", "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
                                  "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                                  "/usr/share/fonts/open-sans/OpenSans-Regular.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                  "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
                                  "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf", "/usr/share/fonts/liberation/LiberationSans-Regular.ttf" })
        {
            std::error_code ec;
            if (std::filesystem::exists(path, ec) && io.Fonts->AddFontFromFileTTF(path, 18.0f))
            {
                fontLoaded = true;
                break;
            }
        }
#else
        wchar_t winDir[MAX_PATH] = {};
        GetWindowsDirectoryW(winDir, MAX_PATH);
        for (const wchar_t* name : { L"segoeui.ttf", L"arial.ttf", L"tahoma.ttf" })
        {
            char fontPath[MAX_PATH * 2] = {};
            WideCharToMultiByte(CP_UTF8, 0, (std::wstring(winDir) + L"\\Fonts\\" + name).c_str(), -1, fontPath, sizeof(fontPath), nullptr, nullptr);
            if (GetFileAttributesA(fontPath) != INVALID_FILE_ATTRIBUTES && io.Fonts->AddFontFromFileTTF(fontPath, 18.0f))
            {
                fontLoaded = true;
                break;
            }
        }
#endif
        if (!fontLoaded)
            io.Fonts->AddFontDefault();
        ImGui::GetStyle().FontSizeBase = 18.0f;

        ImGui::StyleColorsDark();
        ImGuiStyle& style = ImGui::GetStyle();
        style.WindowRounding = 6.0f;
        style.FrameRounding = 4.0f;
        style.GrabRounding = 4.0f;
        style.WindowPadding = ImVec2(16, 14);
        style.ItemSpacing = ImVec2(10, 8);
        style.Colors[ImGuiCol_WindowBg].w = 0.94f;
        // Accents in the game's dark red.
        ImVec4 accent(0.55f, 0.08f, 0.10f, 1.0f), accentHi(0.70f, 0.12f, 0.14f, 1.0f), accentLo(0.40f, 0.06f, 0.08f, 1.0f);
        for (ImGuiCol c : { ImGuiCol_Button, ImGuiCol_Header, ImGuiCol_Tab, ImGuiCol_FrameBgActive, ImGuiCol_SliderGrab })
            style.Colors[c] = accentLo;
        for (ImGuiCol c : { ImGuiCol_ButtonHovered, ImGuiCol_HeaderHovered, ImGuiCol_TabHovered, ImGuiCol_FrameBgHovered })
            style.Colors[c] = accent;
        for (ImGuiCol c : { ImGuiCol_ButtonActive, ImGuiCol_HeaderActive, ImGuiCol_TabSelected, ImGuiCol_SliderGrabActive, ImGuiCol_CheckMark })
            style.Colors[c] = accentHi;
        g_baseStyle = style;

#ifndef _WIN32
        io.BackendPlatformName = "sdl_window";
        ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
        platform.Platform_GetClipboardTextFn = [](ImGuiContext*) { return g_clipboard.c_str(); };
        platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { sdlwin::SetClipboard(text); };
#else
        if (!ImGui_ImplWin32_Init(hwnd))
        {
            LOG("[menu] ImGui Win32 setup failed; Esc opens the settings window instead");
            ImGui::DestroyContext();
            return false;
        }
#endif
        ImGui_ImplDX12_InitInfo info;
        info.Device = device;
        info.CommandQueue = queue;
        // More than the renderer ever has in flight (3 frames, or 4 presents
        // with in-between frames), so the per-frame buffers are never reused
        // early.
        info.NumFramesInFlight = 16;
        info.RTVFormat = DXGI_FORMAT(rtvFormat);
        info.DSVFormat = DXGI_FORMAT_UNKNOWN;
        info.SrvDescriptorHeap = srvHeap;
        info.SrvDescriptorAllocFn = SrvAlloc;
        info.SrvDescriptorFreeFn = SrvFree;
        if (!ImGui_ImplDX12_Init(&info))
        {
            LOG("[menu] ImGui D3D12 setup failed; Esc opens the settings window instead");
#ifdef _WIN32
            ImGui_ImplWin32_Shutdown();
#endif
            ImGui::DestroyContext();
            return false;
        }

        const auto& st = settings::Get();
        g_startScale = st.renderScale;
        g_startAspect = st.aspectRatio;
        g_startName = st.playerName;
        BuildIcons();
        g_startInternet = st.internetPlay;
        g_startPort = st.internetPort;
        g_startJoin = st.joinAddress;
        g_startPassword = st.internetPassword;
        g_startUpnp = st.upnp;
        g_startVoice = st.voiceChat;
        // Shown for 10 seconds from the first frame (see Render).
        g_hint = settings::FirstRun() && !st.showLauncher;
        g_ready = true;
        LOG("[menu] in-game menu ready (Dear ImGui %s)", IMGUI_VERSION);
        return true;
    }

    void Render(ID3D12GraphicsCommandList* list, uint32_t width, uint32_t height)
    {
        if (!Visible())
            return;
        std::lock_guard lock(g_mutex);
        bool open = g_open;
        auto now = std::chrono::steady_clock::now();

        // First-start hint: 10 seconds from the first frame it shows on.
        bool hint = false;
        if (g_hint && !open)
        {
            if (g_hintUntil == std::chrono::steady_clock::time_point{})
                g_hintUntil = now + std::chrono::seconds(10);
            if (now > g_hintUntil)
                g_hint = false;
            else
                hint = true;
        }

        // New version notice, the same way.
        std::string update;
        if (g_updateHint && !open && !hint)
        {
            if (g_updateHintUntil == std::chrono::steady_clock::time_point{})
                g_updateHintUntil = now + std::chrono::seconds(10);
            if (now > g_updateHintUntil)
                g_updateHint = false;
            else
                update = updater::Get().version;
        }

        // Achievement popups, one after another.
        if (!g_toastActive && achievements::NextToast(g_toast))
        {
            g_toastStart = now;
            g_toastActive = true;
        }
        float toastAlpha = 0.0f;
        if (g_toastActive)
        {
            float t = std::chrono::duration<float>(now - g_toastStart).count();
            if (t >= kToastFadeIn + kToastHold + kToastFadeOut)
                g_toastActive = false;
            else
                toastAlpha = std::clamp(std::min(t / kToastFadeIn, (kToastFadeIn + kToastHold + kToastFadeOut - t) / kToastFadeOut), 0.0f, 1.0f);
        }

        const bool fps = settings::Get().showFps;
        if (fps)
            CountFrame(now);
        if (!open && !hint && update.empty() && !g_toastActive && !fps)
            return;

        // Sizes and text follow the window (designed for 720p).
        // The menu size setting (Larger on a Steam Deck) on top.
        float scale = std::clamp(float(height) / 720.0f, 1.0f, 4.0f) * float(std::clamp(settings::Get().menuScale, 100u, 150u)) / 100.0f;
        if (scale != g_scale)
        {
            ImGuiStyle& style = ImGui::GetStyle();
            style = g_baseStyle;
            style.ScaleAllSizes(scale);
            style.FontScaleMain = scale;
            g_scale = scale;
        }

        ImGui_ImplDX12_NewFrame();
        ImGuiIO& io = ImGui::GetIO();
#ifdef _WIN32
        ImGui_ImplWin32_NewFrame();
#else
        {
            static auto last = now;
            io.DeltaTime = std::clamp(std::chrono::duration<float>(now - last).count(), 0.0001f, 0.25f);
            last = now;
        }
#endif
        if (open)
            FeedGamepad(io);
        // Draw at the swap chain's size (the window's client area may have
        // just changed).
        io.DisplaySize = ImVec2(float(width), float(height));
        ImGui::NewFrame();
        if (open)
            DrawMenu(float(width), float(height));
        else if (hint || !update.empty())
            DrawHint(float(width), update);
        if (fps)
            DrawFps();
        if (g_toastActive)
            DrawToast(float(width), float(height), toastAlpha);
        ImGui::Render();
#ifndef _WIN32
        // Typing (and an on-screen keyboard, where there is one) only while a
        // text box is in use.
        static bool typing = false;
        if (typing != (open && io.WantTextInput))
            sdlwin::SetTextInput(typing = open && io.WantTextInput);
#endif
        ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), list);
    }
}

#else // no Dear ImGui: the Esc menu uses the Windows dialogs

namespace overlay
{
    bool Available() { return false; }
    bool IsOpen() { return false; }
    bool Visible() { return false; }
    void Open() {}
    void Close() {}
    void OnEscape() {}
    bool HandleMessage(void*, unsigned, uintptr_t, intptr_t) { return false; }
    bool HandleInput(const InputEvent&) { return false; }
#if defined(_WIN32) || defined(VR_HAVE_VKD3D)
    bool Init(void*, ID3D12Device*, ID3D12CommandQueue*, ID3D12DescriptorHeap*, uint64_t, uint64_t, uint32_t, uint32_t, int) { return false; }
    void Render(ID3D12GraphicsCommandList*, uint32_t, uint32_t) {}
#endif
}

#endif
