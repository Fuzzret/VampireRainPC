// Mods folder (next to VampireRain.exe):
//   mods\textures  replacement textures (d3d12/texture_files.cpp)
//   mods\files     replacement and added game files: a copy of a file from
//                  the game folder at the same relative path is used instead
//                  of the original (models, levels, sound banks, anything)
//   mods\sounds    replacement sounds as .wav, named by the code that
//                  F9 (record sounds) saves them under in mods\dump\sounds
//   mods\patches   data patches (mod_patch_format.h), applied at every start
//   mods\code      code patches, same format, applied by build.ps1 before
//                  the game code is recompiled (needs a rebuild to change)
#pragma once

#include <filesystem>
#include <string>

namespace mods
{
    std::filesystem::path Root();

    // Called once the executable is loaded into guest memory and before the
    // game starts: makes the folders, applies mods\patches, sets up the
    // file overlay and loads the sound list. `listFiles` (--list-files)
    // writes each game file the game opens to mods\opened_files.txt.
    void Init(bool listFiles, bool recordSounds);

    // --list-files: notes a game file (path relative to the game folder).
    void NoteOpenedGameFile(const std::string& relativePath);
}
