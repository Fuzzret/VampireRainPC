// Achievements: the game's Xbox 360 achievements, tracked on this PC.
//
// The game unlocks an achievement by sending the system an
// XUserWriteAchievements message (net.cpp passes it to Unlock). Unlocks are
// saved to <data>/achievements.txt and shown as a popup in the game window
// (overlay.cpp); the Esc menu lists them all.
//
// Names, descriptions, gamerscore and pictures come from the game's own
// executable at run time: its title resource (an XDBF "SPA" file inside the
// XEX). Nothing from the game is stored in this repository.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace achievements
{
    struct Info
    {
        uint16_t id = 0;
        std::string name;        // "" if the game files didn't name it
        std::string description; // how it was earned (shown once unlocked)
        std::string howTo;       // shown while locked
        uint16_t gamerscore = 0;
        uint32_t imageId = 0;    // picture in the title resource (0 = none)
        bool secret = false;     // the dashboard hides it until it is unlocked
        bool unlocked = false;
        int64_t unlockedAt = 0;  // seconds since 1970 (UTC), 0 if locked
    };

    // Reads the achievement list from the loaded XEX and the saved unlocks
    // from <dataDir>/achievements.txt. Call after LoadXex.
    void Init(const std::string& dataDir);

    // The game earned achievement `id`. Saves it and queues a popup the
    // first time; does nothing if it is already unlocked.
    void Unlock(uint32_t id);

    // Every achievement the game defines, in the game's order, then any
    // unlocked ones it didn't list.
    std::vector<Info> List();

    struct Totals
    {
        uint32_t count = 0, unlocked = 0;
        uint32_t gamerscore = 0, maxGamerscore = 0;
    };
    Totals GetTotals();

    // Popups waiting to be shown (oldest first).
    bool ToastWaiting();
    bool NextToast(Info& out);

    // PNG data of a picture from the title resource, or null. The pictures
    // don't change after Init.
    const std::vector<uint8_t>* Image(uint32_t imageId);
    // Ids of the pictures that achievements use (each once).
    std::vector<uint32_t> ImageIds();

    // ---- Parsing (exposed for tests) ----
    struct Spa
    {
        std::vector<Info> list;
        std::vector<std::pair<uint32_t, std::vector<uint8_t>>> images;
        std::string title;
    };
    // Reads an XDBF title resource. False if `data` isn't one.
    bool ParseSpa(const uint8_t* data, size_t size, Spa& out);
}
