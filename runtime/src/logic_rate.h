// Game logic rate: the original 30 fps, or an experimental 60 fps mode.
//
// The game paces itself with the display's vertical blank: it waits for two
// of them per frame, which is 30 fps at 60 Hz. The runtime emulates that
// vblank (video.cpp), so running it at 120 Hz makes the game run its logic
// at 60 fps without touching its code.
//
// Most of the game then moves twice as fast, because it advances a fixed
// amount of time per frame. That amount is a value in the game's data (for
// example 1/30 of a second, or 1/60 per vblank). "Timing fixes" are guest
// addresses of such values: while 60 fps is on, each is held at its 60 fps
// counterpart (1/30 -> 1/60, 30 -> 60, ...), and put back at 30 fps.
//
// Nobody knows those addresses yet, so there is a finder: it lists every
// such value in the game's data, then counts how often the game reads each
// one (hardware data breakpoints, as in camtrace.cpp). A value read about
// once per frame is a good candidate. The in-game menu shows the list with a
// tick box per value, so the right ones can be found by trying them.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace logicrate
{
    // After the executable is loaded: reads the setting and the fixes.
    void Init();

    // 30 or 60. Changing it takes effect at the next vblank.
    uint32_t Fps();
    void SetFps(uint32_t fps);
    // Time between emulated vblanks, in microseconds.
    uint32_t VblankPeriodUs();
    // Called by the vblank thread before each interrupt: holds or restores
    // the timing fixes.
    void OnVblank();
    // Called for each frame the game shows (VdSwap); measures its rate.
    void OnSwap();
    // Frames the game finished in the last second.
    float MeasuredGameFps();

    // ---- Timing fixes ----
    struct Fix
    {
        uint32_t addr = 0;
        bool f64 = false;       // a double instead of a float
        bool custom = false;    // a fixed value instead of the 60 fps counterpart
        double value = 0;       // custom value
    };
    std::vector<Fix> Fixes();
    bool HasFix(uint32_t addr);
    void SetFix(uint32_t addr, bool f64, bool on); // updates the setting too
    // The setting's text form: "82001234, 82001238:f64, 8200123C=0.5"
    std::string FixesToString(const std::vector<Fix>& fixes);
    std::vector<Fix> FixesFromString(const std::string& text);

    // ---- Finder ----
    struct Candidate
    {
        uint32_t addr = 0;
        bool f64 = false;
        double value = 0;       // as found (30 fps value)
        bool rate = false;      // a rate (30, 60) rather than a duration
        bool counted = false;   // reads have been counted
        float readsPerSecond = 0;
        std::string reader;     // the function that read it most
    };
    enum class FinderState { Idle, Scanning, Counting, Done, Unavailable };
    void StartFinder();
    void StopFinder();
    FinderState GetFinderState(float* progress = nullptr);
    std::vector<Candidate> FinderResults(); // most reads first
}
