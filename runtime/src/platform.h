// What the game is running on, for things that differ under Wine/Proton
// (Linux, Steam Deck) from Windows: default settings, log hints.
#pragma once

namespace platform
{
    // Running under Wine or Proton (rather than Windows).
    bool UnderWine();
    // Wine's version ("9.0" etc.), or "" on Windows.
    const char* WineVersion();
    // A Steam Deck (Steam sets SteamDeck=1 for games it starts there, and
    // Proton passes it through), or a 1280x800 screen under Wine.
    bool SteamDeck();
    // Logs the above once, at startup.
    void LogInfo();
}
