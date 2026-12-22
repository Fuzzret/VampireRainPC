// Game logic rate: the original 30 fps, or an experimental 60 fps mode.
//
// The game paces itself with the display's vertical blank: it waits for two
// of them per frame, which is 30 fps at 60 Hz. The runtime emulates that
// vblank (video.cpp), so running it at 120 Hz makes the game run its logic
// at 60 fps without touching its code.
//
// Running twice as many frames makes the game twice as fast unless each
// frame also counts for half the time. The engine keeps its time step in one
// block that sub_82207E18(n) fills for a frame of n display refreshes, so at
// 60 fps it is called with n = 1 (logic_rate.cpp). The camera's turn speeds
// are per-frame amounts of their own, halved in mouselook.cpp.
//
// Whatever else counts in frames still runs fast. For finding such values,
// "timing fixes" are guest addresses in the game's data: while 60 fps is on,
// each is held at its 60 fps counterpart (1/30 -> 1/60, 30 -> 60, ...), and
// put back at 30 fps. The finder lists every such value, then counts how
// often the game reads each one (hardware data breakpoints, as in
// camtrace.cpp). The in-game menu shows the list with a tick box per value.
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
    // What to multiply the game's per-frame amounts by: 1 normally, 0.5 while
    // the game's own time step is 1/60 s.
    float StepScale();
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
