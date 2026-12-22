// Fixes for bugs in the game itself that a console never shows.
#include "kernel.h"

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
