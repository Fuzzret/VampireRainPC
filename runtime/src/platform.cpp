// Platform detection (see platform.h).
#include "platform.h"
#include "kernel.h"

#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace platform
{
    const char* WineVersion()
    {
#ifdef _WIN32
        // Wine's ntdll exports wine_get_version; Windows' doesn't.
        static const char* version = [] {
            using Fn = const char*(__cdecl*)();
            HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
            auto fn = ntdll ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "wine_get_version"))) : nullptr;
            const char* v = fn ? fn() : nullptr;
            return v ? v : "";
        }();
        return version;
#else
        return "";
#endif
    }

    bool UnderWine() { return WineVersion()[0] != 0; }

    bool SteamDeck()
    {
        const char* deck = getenv("SteamDeck");
        if (deck && strcmp(deck, "1") == 0)
            return true;
#ifdef _WIN32
        // Started outside Steam (e.g. from Lutris or a terminal) the variable
        // isn't there; the Deck's own screen is 1280x800.
        return UnderWine() && GetSystemMetrics(SM_CXSCREEN) == 1280 && GetSystemMetrics(SM_CYSCREEN) == 800;
#else
        return false;
#endif
    }

    void UseRealPixels()
    {
#ifdef _WIN32
        // Version 2 (Windows 10 1703) also scales the window's frame when it
        // moves to a display with another scaling.
        if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
            SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
#endif
    }

    unsigned DisplayScale()
    {
#ifdef _WIN32
        return GetDpiForSystem() * 100 / 96;
#else
        return 100;
#endif
    }

    void LogInfo()
    {
        if (DisplayScale() != 100)
            LOG("[platform] display scaling %u%%", DisplayScale());
        if (!UnderWine())
            return;
        LOG("[platform] running under Wine %s%s", WineVersion(), SteamDeck() ? " on a Steam Deck" : "");
    }
}
