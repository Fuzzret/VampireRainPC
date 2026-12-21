// Updates: asks GitHub whether there is a newer release of the setup program,
// and, only when the player says so, downloads it and has it update this
// install. Only in games the setup program built (they know their version);
// in builds from source, Get().enabled is false and nothing is contacted.
#pragma once
#include <cstdint>
#include <string>

namespace updater
{
    enum class State { Idle, Checking, UpToDate, Available, Downloading, Unpacking, Ready, Failed };
    struct Status
    {
        bool enabled = false;
        State state = State::Idle;
        std::string version;    // of the newer release
        uint64_t done = 0, total = 0; // bytes, while downloading
        std::string error;      // State::Failed
        bool canInstall = true; // false: only the download page can be offered (Wine)
    };

    // This build's version, "" when built from source.
    const char* Version();
    // At startup: removes a finished update's download, then checks for a new
    // release if the player's settings allow it. Returns at once.
    void Start(bool check);
    Status Get();
    void Check();
    void Download();
    void Cancel();
    // State::Ready: starts the setup program, which waits for this process to
    // end. The caller then quits the game. False if it couldn't be started.
    bool Install();
    void OpenReleasePage();
    // "New version" notice at startup: true once.
    bool TakeNotice();
}
