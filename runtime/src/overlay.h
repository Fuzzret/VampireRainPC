// In-game menu (Esc), drawn by the Direct3D 12 renderer over the game with
// Dear ImGui: display settings, controls and key bindings, player name,
// achievements, quit. Also draws the popup when an achievement unlocks.
// It replaces the Windows dialogs the Esc menu used to open; those are still
// used when the game is built without Dear ImGui or the D3D12 renderer isn't
// running (Available() is false).
//
// Threads: the window thread forwards its messages (HandleMessage) and opens
// and closes the menu; whichever thread presents frames builds and draws it
// (Render). One lock covers both.
#pragma once
#include <cstdint>

#if defined(_WIN32) || defined(VR_HAVE_VKD3D)
struct ID3D12Device;
struct ID3D12CommandQueue;
struct ID3D12DescriptorHeap;
struct ID3D12GraphicsCommandList;
#endif

namespace overlay
{
    // Window messages the menu posts to the game window, handled by the
    // window thread (presenter.cpp).
    enum : unsigned
    {
        kMsgApplyDisplay = 0x8000 + 0x51, // WM_APP + n: display mode or window size changed
        kMsgClose = 0x8000 + 0x52,        // close the menu (controller Start, Resume)
        kMsgQuit = 0x8000 + 0x53,         // Quit game confirmed
    };

    // True once the renderer has set the menu up.
    bool Available();
    bool IsOpen();
    // Anything to draw this frame (the menu, or the first-start hint).
    bool Visible();

    // Window thread.
    void Open();
    void Close();
    // Esc: cancels a key binding or the quit question, otherwise closes the
    // menu.
    void OnEscape();
    // Passes input to the menu while it is open. Returns true if the message
    // was used (the game window shouldn't handle it).
    bool HandleMessage(void* hwnd, unsigned msg, uintptr_t wp, intptr_t lp);
    // The same on Linux (linux/sdl_window.cpp). Positions are window pixels.
    struct InputEvent
    {
        enum Kind { Key, Button, Move, Wheel, Text } kind;
        uint16_t vk = 0;             // Key, Button: virtual-key code
        bool down = false;
        bool ctrl = false, shift = false, alt = false;
        float x = 0, y = 0;          // Move, Wheel
        const char* text = nullptr;  // Text (UTF-8); Ctrl+V: the clipboard
    };
    bool HandleInput(const InputEvent& e);

#if defined(_WIN32) || defined(VR_HAVE_VKD3D)
    // Renderer: called once the swap chain exists. `srvCpu`/`srvGpu` are the
    // first of `srvCount` free descriptors in the shader-visible heap.
    bool Init(void* hwnd, ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12DescriptorHeap* srvHeap,
              uint64_t srvCpu, uint64_t srvGpu, uint32_t srvIncrement, uint32_t srvCount, int rtvFormat);
    // Draws the menu (when open) into the bound render target, which is
    // width x height. Records into `list`; the caller transitions the target.
    void Render(ID3D12GraphicsCommandList* list, uint32_t width, uint32_t height);
#endif
}
