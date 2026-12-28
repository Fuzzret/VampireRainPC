// Copies of the saves, in case one is lost or damaged, and changes to the save
// the player asked for in the menu. The game keeps its save in memory and
// writes all of it each time, so changes are made at the next start, before
// the game reads it.
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace saves
{
    // At start-up. First copies <data>/content (the saves) to
    // <data>/save_backups/<date-time> if it differs from the newest copy
    // there, and keeps the newest ten. Then makes the changes in Pending(), if
    // there are any and the copy worked.
    void Start(const std::filesystem::path& dataDir);

    // The backups by name ("20261227-180420", local time), newest first.
    std::vector<std::string> Backups();

    // What to do at the next start (kept in <data>/save_backups/next_start.txt).
    struct Changes
    {
        std::string restore; // name of the backup to go back to, or empty
        bool unlock = false; // open every mission
        bool Any() const { return unlock || !restore.empty(); }
    };
    Changes Pending();
    bool SetPending(const Changes& changes); // false: couldn't be saved
}
