// Maps console paths to host paths.
//   \Device\Cdrom0\..., game:\..., d:\...  -> extracted disc folder (read-only)
//   \Device\Harddisk0\..., cache:\, hdd:\  -> writable data folder
// Symbolic links created with ObCreateSymbolicLink are honoured.
// Disc paths are looked up in mods\files first (see SetModFiles).
#pragma once

#include <filesystem>
#include <string>

namespace vfs
{
    void Init(const std::string& gameDir, const std::string& dataDir);

    struct Resolved
    {
        std::filesystem::path host;
        bool writable = false;
        bool ok = false;
        // Disc paths: the path relative to the game folder, whether `host`
        // is a file from mods\files, and the matching mods\files folder
        // when the path is a folder there too (its files are listed with
        // the game's).
        bool game = false;
        bool fromMod = false;
        std::string relative;
        std::filesystem::path modDir;
    };
    Resolved Resolve(const std::string& guestPath);

    void AddSymlink(const std::string& link, const std::string& target);
    // Mounts a host folder as a writable drive, e.g. "save" -> "save:\..."
    // (used for save game containers).
    void Mount(const std::string& root, const std::filesystem::path& hostDir);
    void Unmount(const std::string& root);
    std::filesystem::path DataDir();
    void RemoveSymlink(const std::string& link);
    // A folder laid over the game folder: a file at the same relative path
    // there is used instead of the game's (or added, if the game has none).
    void SetModFiles(const std::filesystem::path& dir);
}
