#include "render_pacer.h"

#include <cstdlib>
#include <iostream>

using namespace humming;
using namespace std::chrono_literals;
void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

int main()
{
    const RenderPacer::clock::time_point t0{};
    const auto period = 10ms;

    RenderPacer onTime(period, t0);
    require(onTime.advance(t0 + 1ms) == t0 + 10ms && onTime.advance(t0 + 11ms) == t0 + 20ms,
            "on-time wake-ups keep the fixed timeline");

    // A single late wake-up must not shift every later block: the stream is
    // consumed at a fixed rate, so lost time is never recovered by the receiver.
    RenderPacer late(period, t0);
    late.advance(t0 + 1ms);
    require(late.advance(t0 + 27ms) == t0 + 20ms, "blocks missed by a late wake-up stay due immediately");
    require(late.advance(t0 + 28ms) == t0 + 30ms && late.advance(t0 + 29ms) == t0 + 40ms,
            "the original timeline is restored after catching up");

    RenderPacer stalled(period, t0);
    const auto now = t0 + 10s;
    require(stalled.advance(now) == now + period, "a stall beyond the bound restarts the timeline");
}
