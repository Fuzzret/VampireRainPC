// Game logic rate and timing fixes (see logic_rate.h).
#include "logic_rate.h"

#include "d3d12/d3d12_backend.h"
#include "kernel.h"
#include "settings.h"
#include "thread.h"
#include "xex_loader.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

std::string GuestFunctionNameAt(uintptr_t hostPc); // main.cpp

namespace
{
    // The game engine's timing block. sub_82207E18(n) fills it for a frame of
    // n display refreshes: +8 n, +16 n/60 s, +40 the same times the game
    // speed (+28), and values derived from those. The game calls it once, at
    // start-up, with n = 2; everything that asks how long a frame is reads
    // this block.
    constexpr uint32_t kTiming = 0x8274C22C, kTimingEnd = 0x8274C260;
    constexpr uint32_t kRefreshesPerFrame = kTiming + 8;
    // It also asks for a new display interval, which resets the graphics
    // device at the next frame. The refresh rate changes here instead
    // (VblankPeriodUs), so these two are put back.
    constexpr uint32_t kDeviceDirty = 0x82749708;    // u8
    constexpr uint32_t kPresentInterval = 0x8274992C;
}

// Start of each frame, on the game's main thread.
PPC_FUNC_IMPL(__imp__sub_82207E18);
PPC_FUNC_IMPL(__imp__sub_82203D08);
PPC_FUNC(sub_82203D08)
{
    uint32_t want = logicrate::Fps() == 60 ? 1 : 2;
    uint32_t bits = Load32(kRefreshesPerFrame);
    float now;
    memcpy(&now, &bits, 4);
    // Only from one known rate to the other (0 = not set up yet).
    if (now == float(want == 1 ? 2 : 1))
    {
        PPCContext saved = ctx;
        uint8_t dirty = Load8(kDeviceDirty);
        uint32_t interval = Load32(kPresentInterval);
        ctx.r3.u64 = want;
        __imp__sub_82207E18(ctx, base);
        Store32(kPresentInterval, interval);
        Store8(kDeviceDirty, dirty);
        ctx = saved;
        LOG("[logic60] the game's time step is now 1/%u s", want == 1 ? 60 : 30);
    }
    __imp__sub_82203D08(ctx, base);
}

// Plays a ui\*.csv animation (start-up logos, title, menus) for one frame.
// Its speed (+112, animation frames per game frame, negative when it plays
// backwards) is set from the time step when it is created: 1 at 30 fps, 0.5 at
// 60. One created before the time step changed (the start-up logos, or what
// is on screen when the rate is switched) still has the other rate's speed.
PPC_FUNC_IMPL(__imp__sub_821597F8);
PPC_FUNC(sub_821597F8)
{
    static bool switched = false; // never touched while the game stays at 30 fps
    const float step = logicrate::StepScale();
    switched |= step != 1.0f;
    if (switched)
    {
        const uint32_t speed = ctx.r3.u32 + 112;
        uint32_t bits = Load32(speed);
        float v;
        memcpy(&v, &bits, 4);
        const float stale = step == 1.0f ? 0.5f : 1.0f;
        if (std::fabs(std::fabs(v) - stale) < 1e-4f)
        {
            v = std::copysign(step, v);
            memcpy(&bits, &v, 4);
            Store32(speed, bits);
        }
    }
    __imp__sub_821597F8(ctx, base);
}

// The event player: shows the next frame of a scripted sequence (such as the
// camera flight over the map at the start of a mission). It counts game frames,
// starts and ends the sequence's parts at theirs, and moves the ones running
// (the list at +288). At 60 fps it runs every other time. In between, a camera
// on a path is shown halfway to its next point, so that it moves smoothly.
PPC_FUNC_IMPL(__imp__sub_821BF8F8);
PPC_FUNC_IMPL(__imp__sub_821C3C68); // moves a camera to point +16 of +12, then adds 1 to +16
PPC_FUNC_IMPL(__imp__sub_821FFDF8); // the player's controller number
PPC_FUNC(sub_821BF8F8)
{
    static uint32_t player = 0;
    static bool ran = false; // the last time
    const uint32_t obj = ctx.r3.u32;
    const bool started = Load32(Load32(obj + 284) + 56) != 0;
    bool between = logicrate::StepScale() != 1.0f && ran && obj == player && started && !Load32(obj + 620);
    player = obj;
    if (between)
    {
        // Start skips the sequence. The press is only there for one frame.
        PPCContext saved = ctx;
        __imp__sub_821FFDF8(ctx, base);
        const uint32_t pad = Load32(0x825CA6BC + ctx.r3.u32 * 4);
        ctx = saved;
        between = !(Load32(pad + 16) & 0x10);
    }
    ran = !between;
    if (!between)
    {
        __imp__sub_821BF8F8(ctx, base);
        return;
    }
    const uint32_t list = Load32(obj + 288);
    for (uint32_t at = Load32(list + 4), end = Load32(list + 8); at < end; at += 4)
    {
        const uint32_t part = Load32(at);
        if (!part || Load32(Load32(part) + 8) != 0x821C3C68)
            continue;
        const uint32_t total = Load32(part + 12), next = Load32(part + 16);
        if (next == 0 || next > total)
            continue;
        PPCContext saved = ctx;
        Store32(part + 12, total * 2);
        Store32(part + 16, next * 2 - 1);
        ctx.r3.u64 = part;
        __imp__sub_821C3C68(ctx, base);
        Store32(part + 12, total);
        Store32(part + 16, next);
        ctx = saved;
    }
    ctx.r3.u64 = 1; // still playing
}

// A conversation (r4). A line without a recorded voice (+296) appears letter
// by letter, one per game frame (+292), while +4 is 3. At 60 fps every other
// frame doesn't count.
PPC_FUNC_IMPL(__imp__sub_821BD4D8);
PPC_FUNC(sub_821BD4D8)
{
    static bool counted = false; // by the last call
    const uint32_t talk = ctx.r4.u32, letters = Load32(talk + 292);
    const bool silent = Load32(talk + 4) == 3 && Load32(talk + 296) != 1;
    __imp__sub_821BD4D8(ctx, base);
    if (!silent || logicrate::StepScale() == 1.0f)
        counted = false;
    else
    {
        if (counted && Load32(talk + 4) == 3)
            Store32(talk + 292, letters);
        counted = !counted;
    }
}

namespace logicrate
{
    namespace
    {
        std::atomic<uint32_t> g_fps{ 30 };

        // ---- Values that depend on the frame rate ----
        // A duration halves at 60 fps; a rate doubles.
        struct Known { double value; bool rate; };
        const Known kKnown[] = {
            { 1.0 / 30.0, false },   // seconds per frame
            { 1.0 / 60.0, false },   // seconds per vblank (frames are 2 vblanks)
            { 1000.0 / 30.0, false },// milliseconds per frame
            { 1000.0 / 60.0, false },// milliseconds per vblank
            { 30.0, true },          // frames per second
            { 60.0, true },          // vblanks per second
        };

        bool Near(double v, double target, bool f64)
        {
            double tol = f64 ? 1e-9 : 2e-6;
            return std::isfinite(v) && std::fabs(v - target) <= std::fabs(target) * tol;
        }
        const Known* Classify(double v, bool f64)
        {
            for (const Known& k : kKnown)
                if (Near(v, k.value, f64))
                    return &k;
            return nullptr;
        }

        double AsDouble(uint64_t bits, bool f64)
        {
            if (f64)
            {
                double d;
                memcpy(&d, &bits, 8);
                return d;
            }
            uint32_t b = uint32_t(bits);
            float f;
            memcpy(&f, &b, 4);
            return f;
        }
        uint64_t ToBits(double v, bool f64)
        {
            if (f64)
            {
                uint64_t b;
                memcpy(&b, &v, 8);
                return b;
            }
            float f = float(v);
            uint32_t b;
            memcpy(&b, &f, 4);
            return b;
        }
        uint64_t Read(uint32_t addr, bool f64) { return f64 ? Load64(addr) : Load32(addr); }
        void Write(uint32_t addr, bool f64, uint64_t bits)
        {
            if (f64) Store64(addr, bits);
            else Store32(addr, uint32_t(bits));
        }

        // Only addresses inside the game's image: they are always mapped, and
        // the same in every run (allocated memory is neither).
        bool ValidAddress(uint32_t addr, bool f64)
        {
            uint32_t size = f64 ? 8 : 4;
            if (addr + size > kTiming && addr < kTimingEnd)
                return false; // the engine's timing block has its own switch (above)
            return !(addr & (size - 1)) && addr >= g_module.imageBase &&
                   uint64_t(addr) + size <= uint64_t(g_module.imageBase) + g_module.imageSize;
        }

        // ---- Held fixes ----
        // The original value is taken the first time the address holds a
        // value of the right kind, so a value the game sets at runtime is
        // caught too, and a fix never applies twice (1/30 -> 1/60 -> 1/120).
        struct Held
        {
            Fix fix;
            bool latched = false;
            uint64_t orig = 0, now = 0;
        };
        std::mutex g_fixMutex;
        std::vector<Held> g_held;

        void Restore(Held& h)
        {
            if (h.latched && ValidAddress(h.fix.addr, h.fix.f64) && Read(h.fix.addr, h.fix.f64) == h.now)
                Write(h.fix.addr, h.fix.f64, h.orig);
        }

        // ---- Falling back to 30 ----
        std::atomic<bool> g_fallback{ false };
        std::atomic<bool> g_online{ false };
        std::atomic<float> g_drawWork{ 0.0f };  // us per frame, smoothed
        struct FallbackState                    // under g_swapMutex
        {
            int slow = 0;           // slow seconds in a row
            double wait = 10;       // seconds at 30 before trying 60 again
            double since = 0;       // seconds since the last change
            std::chrono::steady_clock::time_point lastSwap{};
            bool gap = false;       // no frame for a while in this second (loading)
        } g_fb;

        void SetFallback(bool on)
        {
            g_fallback = on;
            g_fb.slow = 0;
            g_fb.since = 0;
            d3d12::SetFrameRate(settings::Get().frameRate); // blend above the game's rate
        }

        // Once a second, with the frames made in it.
        void CheckFallback(double secs, float fps)
        {
            g_fb.since += secs;
            bool gap = std::exchange(g_fb.gap, false);
            if (g_fps != 60 || !settings::Get().logicFallback || g_online)
            {
                if (g_fallback)
                    SetFallback(false);
                return;
            }
            if (!g_fallback)
            {
                g_fb.slow = fps < 54.0f && !gap ? g_fb.slow + 1 : 0;
                if (g_fb.since > 30)
                    g_fb.wait = 10; // 60 worked for a while
                if (g_fb.slow < 2)
                    return;
                LOG("[logic60] only %.0f frames a second: game logic at 30 fps for at least %.0f s", fps, g_fb.wait);
                SetFallback(true);
            }
            else if (g_fb.since >= g_fb.wait && fps > 28.0f && !gap && g_drawWork < 13000.0f)
            {
                LOG("[logic60] trying 60 fps game logic again (drawing takes %.1f ms)", g_drawWork / 1000.0f);
                g_fb.wait = std::min(g_fb.wait * 2, 80.0); // longer each time it doesn't last
                SetFallback(false);
            }
        }

        // ---- Measured game frame rate ----
        std::atomic<uint32_t> g_swaps{ 0 };
        std::atomic<float> g_measured{ 0.0f };
        std::chrono::steady_clock::time_point g_windowStart{};
        std::mutex g_swapMutex;

        // ---- Finder ----
        std::mutex g_finderMutex;
        std::vector<Candidate> g_candidates;
        std::atomic<FinderState> g_state{ FinderState::Idle };
        std::atomic<float> g_progress{ 0.0f };
        std::atomic<bool> g_stop{ false };
        constexpr size_t kMaxCandidates = 600;

        struct Section { uint32_t start, size; };
        // The image's data sections (not code), from its PE header. Without
        // a readable header, the whole image.
        std::vector<Section> DataSections()
        {
            std::vector<Section> out;
            uint32_t base = g_module.imageBase, size = g_module.imageSize;
            if (!base || size < 0x400)
                return out;
            if (Load16(base) == 0x4D5A) // "MZ" (read as big-endian)
            {
                uint32_t lfanew = __builtin_bswap32(Load32(base + 0x3C)); // PE fields are little-endian
                if (lfanew < 0x1000 && Load32(base + lfanew) == 0x50450000) // "PE\0\0"
                {
                    uint32_t fh = base + lfanew + 4;
                    uint16_t sections = __builtin_bswap16(Load16(fh + 2));
                    uint16_t optSize = __builtin_bswap16(Load16(fh + 16));
                    uint32_t sh = fh + 20 + optSize;
                    for (uint32_t i = 0; i < sections && i < 96; i++, sh += 40)
                    {
                        if (sh + 40 > base + size)
                            break;
                        char name[9] = {};
                        memcpy(name, GuestToHost(sh), 8);
                        uint32_t vsize = __builtin_bswap32(Load32(sh + 8));
                        uint32_t va = __builtin_bswap32(Load32(sh + 12));
                        uint32_t flags = __builtin_bswap32(Load32(sh + 36));
                        bool code = (flags & 0x20000000) || (flags & 0x20); // MEM_EXECUTE or CNT_CODE
                        if (code || !vsize || va >= size)
                            continue;
                        out.push_back({ base + va, std::min(vsize, size - va) });
                        LOG("[logic60] data section %-8s %08X-%08X", name, base + va, base + va + std::min(vsize, size - va));
                    }
                }
            }
            if (out.empty())
            {
                LOG("[logic60] no PE section table found; searching the whole image");
                out.push_back({ base, size });
            }
            return out;
        }

        Candidate MakeCandidate(uint32_t addr, bool f64, double value, bool rate)
        {
            Candidate c;
            c.addr = addr;
            c.f64 = f64;
            c.value = value;
            c.rate = rate;
            return c;
        }

        std::vector<Candidate> Scan()
        {
            std::vector<Candidate> found;
            size_t total = 0;
            for (const Section& s : DataSections())
            {
                uint32_t end = s.start + (s.size & ~3u);
                for (uint32_t a = (s.start + 3) & ~3u; a + 4 <= end; a += 4)
                {
                    // Doubles first (8-aligned), so their halves aren't also listed.
                    if (!(a & 7) && a + 8 <= end)
                    {
                        double d = AsDouble(Load64(a), true);
                        if (const Known* k = Classify(d, true))
                        {
                            total++;
                            if (found.size() < kMaxCandidates)
                                found.push_back(MakeCandidate(a, true, d, k->rate));
                            a += 4;
                            continue;
                        }
                    }
                    double f = AsDouble(Load32(a), false);
                    if (const Known* k = Classify(f, false))
                    {
                        total++;
                        if (found.size() < kMaxCandidates)
                            found.push_back(MakeCandidate(a, false, f, k->rate));
                    }
                }
            }
            LOG("[logic60] %zu frame-rate values in the game's data%s", total,
                total > found.size() ? " (only the first ones are checked)" : "");
            return found;
        }

#ifdef _WIN32
        // Hardware data breakpoints on up to four candidates at a time.
        struct Slot
        {
            std::atomic<uint32_t> count{ 0 };
            struct Reader { std::atomic<uint64_t> rip{ 0 }; std::atomic<uint32_t> count{ 0 }; };
            Reader readers[8];
        };
        Slot g_slots[4];
        std::atomic<bool> g_armed{ false };     // counting
        std::atomic<bool> g_everArmed{ false }; // a trap may still arrive after disarming

        LONG CALLBACK TrapHandler(EXCEPTION_POINTERS* e)
        {
            if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !g_everArmed)
                return EXCEPTION_CONTINUE_SEARCH;
            CONTEXT* c = e->ContextRecord;
            uint32_t bits = uint32_t(c->Dr6 & 0xF);
            if (!bits)
                return EXCEPTION_CONTINUE_SEARCH;
            // One of ours (the camera trace isn't run at the same time).
            // Late traps after disarming are dropped, never passed on.
            for (int i = 0; i < 4 && g_armed; i++)
            {
                if (!(bits & (1u << i)))
                    continue;
                Slot& s = g_slots[i];
                s.count++;
                uint64_t rip = c->Rip;
                for (auto& r : s.readers)
                {
                    uint64_t expected = 0;
                    if (r.rip.load() == rip || r.rip.compare_exchange_strong(expected, rip) || expected == rip)
                    {
                        r.count++;
                        break;
                    }
                }
            }
            c->Dr6 = 0;
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        // From this (non-guest) thread: suspends each guest thread, sets its
        // debug registers and resumes it.
        void Arm(const Candidate* const* batch, int n)
        {
            if (n > 0)
            {
                g_everArmed = true;
                g_armed = true;
            }
            ForEachGuestThreadHandle([&](void* hv) {
                HANDLE h = HANDLE(hv);
                if (SuspendThread(h) == DWORD(-1))
                    return;
                CONTEXT c = {};
                c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                if (GetThreadContext(h, &c))
                {
                    DWORD64* dr[4] = { &c.Dr0, &c.Dr1, &c.Dr2, &c.Dr3 };
                    DWORD64 dr7 = 0;
                    for (int i = 0; i < n; i++)
                    {
                        *dr[i] = uintptr_t(g_base + batch[i]->addr);
                        DWORD64 len = batch[i]->f64 ? 2 : 3; // 8 or 4 bytes
                        dr7 |= DWORD64(1) << (i * 2);                    // local enable
                        dr7 |= (DWORD64(3) | (len << 2)) << (16 + i * 4); // read/write, length
                    }
                    c.Dr7 = dr7;
                    c.Dr6 = 0;
                    SetThreadContext(h, &c);
                }
                ResumeThread(h);
            });
            if (!n)
                g_armed = false;
        }

        bool CountReads(std::vector<Candidate>& list)
        {
            if (getenv("VR_CAMTRACE"))
            {
                LOG("[logic60] the camera trace uses the debug registers; not counting reads");
                return false;
            }
            static bool handlerAdded = false;
            if (!handlerAdded)
            {
                AddVectoredExceptionHandler(1, TrapHandler);
                handlerAdded = true;
            }
            const auto window = std::chrono::milliseconds(750);
            for (size_t first = 0; first < list.size() && !g_stop; first += 4)
            {
                int n = int(std::min<size_t>(4, list.size() - first));
                const Candidate* batch[4] = {};
                for (int i = 0; i < n; i++)
                {
                    batch[i] = &list[first + i];
                    g_slots[i].count = 0;
                    for (auto& r : g_slots[i].readers)
                    {
                        r.rip = 0;
                        r.count = 0;
                    }
                }
                auto t0 = std::chrono::steady_clock::now();
                Arm(batch, n);
                std::this_thread::sleep_for(window);
                Arm(nullptr, 0);
                double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                std::lock_guard lock(g_finderMutex);
                for (int i = 0; i < n; i++)
                {
                    Candidate& c = g_candidates[first + i];
                    c.counted = true;
                    c.readsPerSecond = float(g_slots[i].count.load() / std::max(secs, 0.001));
                    uint64_t bestRip = 0;
                    uint32_t best = 0;
                    for (auto& r : g_slots[i].readers)
                        if (r.count > best)
                        {
                            best = r.count;
                            bestRip = r.rip;
                        }
                    if (bestRip)
                        c.reader = GuestFunctionNameAt(uintptr_t(bestRip));
                }
                g_progress = float(first + n) / float(list.size());
            }
            return true;
        }
#else
        bool CountReads(std::vector<Candidate>&) { return false; }
#endif

        void FinderThread()
        {
            g_state = FinderState::Scanning;
            g_progress = 0;
            std::vector<Candidate> list = Scan();
            {
                std::lock_guard lock(g_finderMutex);
                g_candidates = list;
            }
            if (list.empty())
            {
                g_state = FinderState::Done;
                return;
            }
            g_state = FinderState::Counting;
            bool counted = CountReads(list);
            std::vector<Candidate> sorted;
            {
                std::lock_guard lock(g_finderMutex);
                std::stable_sort(g_candidates.begin(), g_candidates.end(),
                                 [](const Candidate& a, const Candidate& b) { return a.readsPerSecond > b.readsPerSecond; });
                sorted = g_candidates;
            }
            if (counted)
            {
                LOG("[logic60] values the game read most (reads per second, at %u fps game speed):", g_fps.load());
                for (size_t i = 0; i < sorted.size() && i < 30 && sorted[i].readsPerSecond > 0; i++)
                    LOG("[logic60]   %08X%s = %-10g %7.1f/s  %s", sorted[i].addr, sorted[i].f64 ? ":f64" : "    ",
                        sorted[i].value, sorted[i].readsPerSecond, sorted[i].reader.c_str());
                LOG("[logic60] add the ones that fix the game's speed to logic60_fixes in settings.ini (or tick them in the menu)");
            }
            g_state = counted ? FinderState::Done : FinderState::Unavailable;
            g_stop = false;
        }
    }

    void Init()
    {
        auto& st = settings::Get();
        g_fps = st.logicFps == 60 ? 60u : 30u;
        std::vector<Fix> fixes = FixesFromString(st.logic60Fixes);
        {
            std::lock_guard lock(g_fixMutex);
            g_held.clear();
            for (const Fix& f : fixes)
                if (ValidAddress(f.addr, f.f64))
                    g_held.push_back({ f });
                else
                    LOG("[logic60] ignoring timing fix at %08X (not in the game's memory, or already handled)", f.addr);
        }
        if (g_fps == 60)
            LOG("[logic60] game logic at 60 fps (experimental), %zu timing fixes", g_held.size());
    }

    uint32_t Fps() { return g_fallback ? 30u : g_fps.load(); }
    bool SlowedDown() { return g_fallback; }
    void SetOnline(bool online) { g_online = online; }
    void NoteDrawWork(double us) { g_drawWork = g_drawWork + (float(us) - g_drawWork) * 0.05f; }

    void SetFps(uint32_t fps)
    {
        fps = fps == 60 ? 60u : 30u;
        if (g_fps.exchange(fps) != fps)
            LOG("[logic60] game logic set to %u fps", fps);
        g_fallback = false;
    }

    float StepScale()
    {
        uint32_t bits = Load32(kRefreshesPerFrame);
        float n;
        memcpy(&n, &bits, 4);
        return n == 1.0f ? 0.5f : 1.0f;
    }

    // Two vblanks per game frame.
    uint32_t VblankPeriodUs() { return Fps() == 60 ? 8333u : 16667u; }

    void OnVblank()
    {
        std::lock_guard lock(g_fixMutex);
        bool on = Fps() == 60;
        for (Held& h : g_held)
        {
            const Fix& f = h.fix;
            uint64_t cur = Read(f.addr, f.f64);
            if (!on)
            {
                Restore(h);
                continue;
            }
            if (!h.latched)
            {
                double v = AsDouble(cur, f.f64);
                if (f.custom)
                {
                    uint64_t target = ToBits(f.value, f.f64);
                    if (cur == target || !std::isfinite(v))
                        continue;
                    h.orig = cur;
                    h.now = target;
                }
                else
                {
                    const Known* k = Classify(v, f.f64);
                    if (!k)
                        continue; // not set yet, or not a frame-rate value
                    h.orig = cur;
                    h.now = ToBits(k->rate ? v * 2.0 : v * 0.5, f.f64);
                }
                h.latched = true;
                LOG("[logic60] timing fix at %08X: %g -> %g", f.addr, v, AsDouble(h.now, f.f64));
            }
            if (cur == h.orig)
                Write(f.addr, f.f64, h.now);
        }
    }

    void OnSwap()
    {
        g_swaps++;
        auto now = std::chrono::steady_clock::now();
        std::lock_guard lock(g_swapMutex);
        if (g_windowStart == std::chrono::steady_clock::time_point{})
            g_windowStart = g_fb.lastSwap = now;
        g_fb.gap |= now - g_fb.lastSwap > std::chrono::milliseconds(250);
        g_fb.lastSwap = now;
        double secs = std::chrono::duration<double>(now - g_windowStart).count();
        if (secs >= 1.0)
        {
            g_measured = float(g_swaps.exchange(0) / secs);
            g_windowStart = now;
            CheckFallback(secs, g_measured);
        }
    }

    float MeasuredGameFps() { return g_measured; }

    // ---- Fixes ----
    std::string FixesToString(const std::vector<Fix>& fixes)
    {
        std::string out;
        for (const Fix& f : fixes)
        {
            char buf[64];
            if (f.custom)
                snprintf(buf, sizeof(buf), "%08X%s=%.9g", f.addr, f.f64 ? ":f64" : "", f.value);
            else
                snprintf(buf, sizeof(buf), "%08X%s", f.addr, f.f64 ? ":f64" : "");
            if (!out.empty())
                out += ", ";
            out += buf;
        }
        return out;
    }

    std::vector<Fix> FixesFromString(const std::string& text)
    {
        std::vector<Fix> out;
        size_t pos = 0;
        while (pos < text.size())
        {
            size_t comma = text.find(',', pos);
            std::string item = text.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
            pos = comma == std::string::npos ? text.size() : comma + 1;
            item.erase(std::remove(item.begin(), item.end(), ' '), item.end());
            if (item.empty())
                continue;
            Fix f;
            char* end = nullptr;
            f.addr = uint32_t(strtoul(item.c_str(), &end, 16));
            std::string rest = end ? end : "";
            if (rest.rfind(":f64", 0) == 0 || rest.rfind(":F64", 0) == 0)
            {
                f.f64 = true;
                rest = rest.substr(4);
            }
            if (!rest.empty() && rest[0] == '=')
            {
                f.custom = true;
                char* valueEnd = nullptr;
                f.value = strtod(rest.c_str() + 1, &valueEnd);
                rest = valueEnd && valueEnd != rest.c_str() + 1 ? std::string(valueEnd) : std::string("?");
            }
            if (!f.addr || !rest.empty() || (f.custom && !std::isfinite(f.value)))
            {
                LOG("[logic60] can't read timing fix \"%s\" (expected e.g. 82001234, 82001238:f64 or 8200123C=0.5)", item.c_str());
                continue;
            }
            out.push_back(f);
        }
        return out;
    }

    std::vector<Fix> Fixes()
    {
        std::lock_guard lock(g_fixMutex);
        std::vector<Fix> out;
        for (const Held& h : g_held)
            out.push_back(h.fix);
        return out;
    }

    bool HasFix(uint32_t addr)
    {
        std::lock_guard lock(g_fixMutex);
        for (const Held& h : g_held)
            if (h.fix.addr == addr)
                return true;
        return false;
    }

    void SetFix(uint32_t addr, bool f64, bool on)
    {
        std::lock_guard lock(g_fixMutex);
        auto it = std::find_if(g_held.begin(), g_held.end(), [&](const Held& h) { return h.fix.addr == addr; });
        if (on && it == g_held.end() && ValidAddress(addr, f64))
        {
            Held h;
            h.fix.addr = addr;
            h.fix.f64 = f64;
            g_held.push_back(h);
            LOG("[logic60] timing fix added at %08X%s", addr, f64 ? " (double)" : "");
        }
        else if (!on && it != g_held.end())
        {
            Restore(*it);
            g_held.erase(it);
            LOG("[logic60] timing fix at %08X removed", addr);
        }
        std::vector<Fix> fixes;
        for (const Held& h : g_held)
            fixes.push_back(h.fix);
        settings::Get().logic60Fixes = FixesToString(fixes);
    }

    // ---- Finder ----
    void StartFinder()
    {
        FinderState s = g_state;
        if (s == FinderState::Scanning || s == FinderState::Counting)
            return;
        g_stop = false;
        g_state = FinderState::Scanning;
        std::thread(FinderThread).detach();
    }

    void StopFinder() { g_stop = true; }

    FinderState GetFinderState(float* progress)
    {
        if (progress)
            *progress = g_progress;
        return g_state;
    }

    std::vector<Candidate> FinderResults()
    {
        std::lock_guard lock(g_finderMutex);
        return g_candidates;
    }
}
