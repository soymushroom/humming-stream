#pragma once
#include <chrono>

namespace humming
{
// Schedules render blocks against a fixed timeline. A late wake-up is recovered by
// rendering the missed blocks back to back, up to maxBehindBlocks; beyond that the
// timeline restarts from now, so a long stall cannot trigger an unbounded burst.
class RenderPacer
{
public:
    using clock = std::chrono::steady_clock;
    static constexpr int maxBehindBlocks = 8;

    RenderPacer(clock::duration period, clock::time_point start) noexcept : period_(period), due_(start) {}
    clock::time_point due() const noexcept { return due_; }
    // Call after a block was rendered; returns when the next block is due.
    clock::time_point advance(clock::time_point now) noexcept
    {
        due_ += period_;
        if (now - due_ > period_ * maxBehindBlocks) due_ = now + period_;
        return due_;
    }

private:
    clock::duration period_;
    clock::time_point due_;
};
}
