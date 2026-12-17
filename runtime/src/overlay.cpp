// In-game menu (see overlay.h).
#include "overlay.h"

#if defined(_WIN32) && defined(VR_HAVE_IMGUI)

#include "input.h"
#include "kernel.h"
#include "settings.h"
#include "logic_rate.h"
#include "d3d12/d3d12_backend.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>

#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace overlay
{
    namespace
    {
        std::mutex g_mutex;            // the ImGui context and the menu state below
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

        // Menu state.
        enum class Page { Settings, Controls };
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

        std::chrono::steady_clock::time_point g_hintUntil{};

        ImGuiStyle g_baseStyle;
        float g_scale = 0.0f;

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
            if (g_hwnd)
                PostMessageW(g_hwnd, msg, 0, 0);
        }

        // ---- Key binding capture (window thread) ----
        // Same rules as the launcher's Controls window: Esc cancels,
        // Backspace/Delete clears, a key does only one thing.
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
            return true;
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

        // ---- 60 fps game logic: timing fixes ----
        bool g_showUnread = false;

        void DrawTimingFixes()
        {
            const auto& st = settings::Get();
            if (!ImGui::CollapsingHeader("60 fps timing fixes (advanced)"))
                return;
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
            ImGui::TextUnformatted(
                "At 60 fps the game advances its usual step every frame, so most things move twice as fast. "
                "Ticking the game's own timing values below holds them at their 60 fps value (1/30 s becomes 1/60, "
                "30 becomes 60) while the game logic is at 60.");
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
                    if (measured > 1.0f)
                        snprintf(text, sizeof(text), "The game is making %.0f frames a second.", measured);
                    else
                        snprintf(text, sizeof(text), "Smoother, but see the timing fixes below.");
                    Note(text);
                }
            }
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

            DrawTimingFixes();

            ImGui::SeparatorText("Online");
            Label("Player name");
            if (ImGui::InputText("##name", g_nameBuf, sizeof(g_nameBuf)))
            {
                // Gamertag: plain characters, no spaces at either end.
                std::string n;
                for (const char* c = g_nameBuf; *c && n.size() < 15; c++)
                    if (*c >= 32 && *c < 127)
                        n += *c;
                while (!n.empty() && n.back() == ' ') n.pop_back();
                while (!n.empty() && n.front() == ' ') n.erase(n.begin());
                if (!n.empty())
                    st.playerName = n;
            }
            if (st.playerName != g_startName)
                Note("Used from the next start.");

            ImGui::SeparatorText("Startup");
            ImGui::Checkbox("Open the settings window before the game starts", &st.showLauncher);
        }

        void DrawControlsPage()
        {
            settings::Settings& st = settings::Get();
            ImGui::TextWrapped("Click a key to change it, then press a key or mouse button. Backspace clears it, Esc cancels. "
                               "A controller keeps working too.");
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

        void DrawMenu(float width, float height)
        {
            ImGuiIO& io = ImGui::GetIO();
            // Dim the game behind the menu.
            ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 140));

            float fs = ImGui::GetFontSize();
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
                    if (ImGui::BeginTabItem("Settings"))
                    {
                        g_page = Page::Settings;
                        DrawSettingsPage();
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Controls"))
                    {
                        g_page = Page::Controls;
                        DrawControlsPage();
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
                ImGui::TextDisabled("Esc: back to the game");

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
            ImGui::End();

            // Controller Start (or Back) returns to the game.
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false))
                Post(kMsgClose);
        }

        void DrawHint(float width)
        {
            float fs = ImGui::GetFontSize();
            ImGui::SetNextWindowPos(ImVec2(width - fs, fs), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
            ImGui::SetNextWindowBgAlpha(0.6f);
            ImGuiWindowFlags wf = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                  ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing;
            if (ImGui::Begin("##hint", nullptr, wf))
                ImGui::TextUnformatted("Press Esc for settings and controls");
            ImGui::End();
        }
    }

    bool Available() { return g_ready; }
    bool IsOpen() { return g_open; }
    bool Visible() { return g_ready && (g_open || g_hint); }

    void Open()
    {
        if (!g_ready || g_open)
            return;
        auto sizes = settings::WindowSizes();
        std::lock_guard lock(g_mutex);
        g_sizes = std::move(sizes);
        const auto& st = settings::Get();
        snprintf(g_nameBuf, sizeof(g_nameBuf), "%s", st.playerName.c_str());
        g_quitAsked = false;
        g_captureRow = -1;
        g_hint = false;
        ImGuiIO& io = ImGui::GetIO();
        io.ClearEventsQueue();
        io.ClearInputKeys();
        POINT p;
        if (GetCursorPos(&p) && ScreenToClient(g_hwnd, &p))
            io.AddMousePosEvent(float(p.x), float(p.y));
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
            g_quitAsked = false;
            ImGui::GetIO().ClearInputKeys();
        }
        settings::Save();
        input::SetMenuOpen(false);
        input::SetCapture(GetForegroundWindow() == g_hwnd);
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
            if (g_quitAsked)
            {
                g_quitAsked = false;
                return;
            }
        }
        Close();
    }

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

        // Windows' UI font, scaled with the window; ImGui's built-in font if
        // it isn't there.
        wchar_t winDir[MAX_PATH] = {};
        GetWindowsDirectoryW(winDir, MAX_PATH);
        char fontPath[MAX_PATH * 2] = {};
        WideCharToMultiByte(CP_UTF8, 0, (std::wstring(winDir) + L"\\Fonts\\segoeui.ttf").c_str(), -1, fontPath, sizeof(fontPath), nullptr, nullptr);
        if (GetFileAttributesA(fontPath) == INVALID_FILE_ATTRIBUTES || !io.Fonts->AddFontFromFileTTF(fontPath, 18.0f))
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

        if (!ImGui_ImplWin32_Init(hwnd))
        {
            LOG("[menu] ImGui Win32 setup failed; Esc opens the settings window instead");
            ImGui::DestroyContext();
            return false;
        }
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
            ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext();
            return false;
        }

        const auto& st = settings::Get();
        g_startScale = st.renderScale;
        g_startAspect = st.aspectRatio;
        g_startName = st.playerName;
        // Shown for 10 seconds from the first frame (see Render).
        g_hint = settings::FirstRun() && !st.showLauncher;
        g_ready = true;
        LOG("[menu] in-game menu ready (Dear ImGui %s)", IMGUI_VERSION);
        return true;
    }

    void Render(ID3D12GraphicsCommandList* list, uint32_t width, uint32_t height)
    {
        if (!g_ready || (!g_open && !g_hint))
            return;
        std::lock_guard lock(g_mutex);
        bool open = g_open;
        auto now = std::chrono::steady_clock::now();
        if (!open && g_hintUntil == std::chrono::steady_clock::time_point{})
            g_hintUntil = now + std::chrono::seconds(10);
        if (!open && now > g_hintUntil)
        {
            g_hint = false;
            return;
        }

        // Sizes and text follow the window (designed for 720p).
        float scale = std::clamp(float(height) / 720.0f, 1.0f, 4.0f);
        if (scale != g_scale)
        {
            ImGuiStyle& style = ImGui::GetStyle();
            style = g_baseStyle;
            style.ScaleAllSizes(scale);
            style.FontScaleMain = scale;
            g_scale = scale;
        }

        ImGui_ImplDX12_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGuiIO& io = ImGui::GetIO();
        // Draw at the swap chain's size (the window's client area may have
        // just changed).
        io.DisplaySize = ImVec2(float(width), float(height));
        ImGui::NewFrame();
        if (open)
            DrawMenu(float(width), float(height));
        else
            DrawHint(float(width));
        ImGui::Render();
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
#ifdef _WIN32
    bool Init(void*, ID3D12Device*, ID3D12CommandQueue*, ID3D12DescriptorHeap*, uint64_t, uint64_t, uint32_t, uint32_t, int) { return false; }
    void Render(ID3D12GraphicsCommandList*, uint32_t, uint32_t) {}
#endif
}

#endif
