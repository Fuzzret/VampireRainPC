// Copies of the saves, in case one is lost or damaged.
#pragma once
#include <filesystem>

namespace saves
{
    // At start-up: copies <data>/content (the saves) to
    // <data>/save_backups/<date-time> if it differs from the newest copy
    // there, and keeps the newest ten. The saves themselves are only read.
    void BackUp(const std::filesystem::path& dataDir);
}
