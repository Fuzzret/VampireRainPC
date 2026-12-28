// Timers in the game's code that count frames instead of time.
//
// Most of the game measures time, but many places add or take away 1 per game
// frame ("wait 30 frames") or move something by a fixed amount per frame. At
// 60 fps those would run twice as fast. config/vampirerain.toml lists the
// places (midasm_hook): the recompiler puts a call to one of the functions
// below in front of the instruction that adds, with its registers.
//
// At 30 fps none of them changes anything.
#include "kernel.h"
#include "logic_rate.h"

#include <bit>
#include <cstring>

namespace
{
    constexpr uint32_t kFrameNumber = 0x8274C22C;

    // At 60 fps, whether counters stand still in a frame. Exactly one frame of
    // each pair (0-1, 2-3, ...) counts, but not always the same one: some code
    // only runs every second frame, and would otherwise count all the time or
    // never. (This is the Thue-Morse sequence; every second element of it is
    // the sequence itself.)
    bool Still(uint32_t frame)
    {
        return logicrate::StepScale() != 1.0f && (std::popcount(frame) & 1);
    }
}

// In front of "add 1" and "take away 1".
void FrameCountUp(PPCRegister& value)
{
    if (Still(Load32(kFrameNumber)))
        value.s64 -= 1;
}
void FrameCountDown(PPCRegister& value)
{
    if (Still(Load32(kFrameNumber)))
        value.s64 += 1;
}

// In front of "count -= frames", where frames is the time step in thirtieths of
// a second as a whole number: at 60 fps that is always 0.
void FrameWholeStep(PPCRegister& frames)
{
    if (logicrate::StepScale() != 1.0f)
        frames.s64 = Still(Load32(kFrameNumber)) ? 0 : 1;
}

// In front of "if (count == 5)", for a count that went up at the end of the
// last frame. While it stands still it would be 5 for more than one frame, and
// what should happen once would happen again.
void FrameCountSeen(PPCRegister& value)
{
    if (Still(Load32(kFrameNumber) - 1))
        value.s64 = -1;
}

// Skips what follows in frames where counters stand still, for what belongs to
// one count: it would happen again in the next frame.
bool FrameStandsStill(PPCRegister&)
{
    return Still(Load32(kFrameNumber));
}

// In front of "value += step" and "value -= step", where step is per frame.
void FrameStepUp(PPCRegister& value, PPCRegister& step)
{
    value.f64 -= step.f64 * (1.0f - logicrate::StepScale());
}
void FrameStepDown(PPCRegister& value, PPCRegister& step)
{
    value.f64 += step.f64 * (1.0f - logicrate::StepScale());
}

// In front of an addition that also uses the value itself afterwards.
void FrameStep(PPCRegister& step)
{
    step.f64 *= logicrate::StepScale();
}

// In front of a comparison with the square of a distance moved in one frame.
void FrameDistanceSquared(PPCRegister& limit)
{
    limit.f64 *= logicrate::StepScale() * logicrate::StepScale();
}

// The boss and two kinds of large enemies move themselves (the others follow
// their animation, which runs on time). Each function below moves one (r3) by
// a frame's distance towards a point, turns it and changes its speed, all by
// fixed amounts. At 60 fps half of every change is kept.
namespace
{
    constexpr uint32_t kPosition = 780, kHeading = 832, kSpeeds = 1600; // in the enemy

    float LoadFloat(uint32_t addr)
    {
        uint32_t bits = Load32(addr);
        float v;
        memcpy(&v, &bits, 4);
        return v;
    }

    // fields: offsets of the floats that change. An angle stays in -pi..pi.
    template <size_t N>
    void HalfMove(PPCFunc* move, PPCContext& ctx, uint8_t* base, const uint32_t (&fields)[N])
    {
        const uint32_t enemy = ctx.r3.u32;
        const float scale = logicrate::StepScale();
        float before[N];
        for (size_t i = 0; i < N; i++)
            before[i] = LoadFloat(enemy + fields[i]);
        move(ctx, base);
        if (scale == 1.0f)
            return;
        const bool arrived = ctx.r3.u32 == 1; // then it has set the speed itself
        for (size_t i = 0; i < N; i++)
        {
            if (arrived && fields[i] >= kSpeeds)
                continue;
            constexpr float kPi = 3.14159265f;
            float change = LoadFloat(enemy + fields[i]) - before[i];
            if (fields[i] == kHeading)
                change -= change > kPi ? 2 * kPi : change < -kPi ? -2 * kPi : 0.0f;
            float v = before[i] + change * scale;
            if (fields[i] == kHeading)
                v -= v > kPi ? 2 * kPi : v < -kPi ? -2 * kPi : 0.0f;
            uint32_t bits;
            memcpy(&bits, &v, 4);
            Store32(enemy + fields[i], bits);
        }
    }
}

#define HALF_MOVE(name, ...)                                    \
    PPC_FUNC_IMPL(__imp__##name);                               \
    PPC_FUNC(name)                                              \
    {                                                           \
        static const uint32_t fields[] = { __VA_ARGS__ };       \
        HalfMove(__imp__##name, ctx, base, fields);             \
    }
HALF_MOVE(sub_8214D130, kPosition, kPosition + 4, kPosition + 8)
HALF_MOVE(sub_82166A20, kPosition, kPosition + 4, kPosition + 8, kHeading)
HALF_MOVE(sub_82166B48, kPosition, kPosition + 4, kPosition + 8, 1600, 1604, 1608) // speed
HALF_MOVE(sub_82166DB0, kPosition, kPosition + 4, kPosition + 8)
HALF_MOVE(sub_82166E60, kPosition, kPosition + 4, kPosition + 8, 1672) // upward speed
HALF_MOVE(sub_8228BD30, kPosition, kPosition + 4, kPosition + 8, kHeading, 1740) // upward speed
HALF_MOVE(sub_8228BEC0, kPosition, kPosition + 4, kPosition + 8, 1740)
HALF_MOVE(sub_8228CA38, kPosition, kPosition + 4, kPosition + 8, kHeading)
