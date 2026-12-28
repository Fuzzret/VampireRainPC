// Fixes for bugs in the game itself that a console never shows, and small
// changes to it that the player can choose.
#include "kernel.h"
#include "settings.h"

#include <chrono>
#include <thread>

// Called at start-up. Setup links this code from a library, and the linker
// leaves out files that nothing calls: without this, the fixes below would be
// missing (the game's own versions would be used).
void InitGameFixes() {}

// The draw thread. Each time round it waits for the event at +20 (the main
// thread finished a frame's draw list), draws the list and sets the event at
// +24. sub_820D3558 starts this thread before it creates the two events, so on
// a busy PC the thread could get to its wait first. Waiting on a handle that
// is still 0 fails at once, and the thread then drew an empty list: it read on
// through memory until it crashed, which left the screen black for good.
PPC_FUNC_IMPL(__imp__sub_820D2D20);
PPC_FUNC(sub_820D2D20)
{
    constexpr uint32_t kFrame = 0x82620B4C;
    // Zeroed by sub_820D3558 before it starts the thread.
    while (!GuestAtomic32(kFrame + 20).load() || !GuestAtomic32(kFrame + 24).load())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    __imp__sub_820D2D20(ctx, base);
}

// Skip start-up logos. This runs the logo screen (r3: +0 its state, +4 the
// animation ui\logo\Logo.csv) once a frame. In state 1 (the first notice) and
// 2 (the logos) it does what it does itself when the last logo is over: hide
// the animation, start the fade and go to state 3, which ends in the title.
PPC_FUNC_IMPL(__imp__sub_82274860);
PPC_FUNC_IMPL(__imp__sub_821501A0); // (animation, shown)
PPC_FUNC_IMPL(__imp__sub_821FCBD8); // (fade number, how much)
PPC_FUNC(sub_82274860)
{
    const uint32_t screen = ctx.r3.u32, state = Load32(screen);
    if (!settings::Get().skipLogos || (state != 1 && state != 2) || !Load32(screen + 4))
    {
        __imp__sub_82274860(ctx, base);
        return;
    }
    ctx.r3.u64 = Load32(screen + 4);
    ctx.r4.u64 = 0;
    __imp__sub_821501A0(ctx, base);
    ctx.r3.u64 = 28;
    ctx.f1.f64 = 1.0;
    __imp__sub_821FCBD8(ctx, base);
    Store32(screen, 3);
}
