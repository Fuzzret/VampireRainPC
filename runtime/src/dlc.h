// Downloadable content. The player's own Xbox 360 content packages go in a
// "DLC" folder next to the executable; new ones are unpacked at startup into
// <data>/content/00000002, where the game finds them (see xam.cpp).
#pragma once

#include <filesystem>

namespace dlc
{
    void Install(const std::filesystem::path& packageDir, const std::filesystem::path& dataDir);
}
