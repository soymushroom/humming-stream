#pragma once

#include <atomic>
#include <cstdint>
#include <limits>
#include <thread>

namespace humming
{
// One render caller and one serialized mutating control owner. Ordinary worker
// progress/publication/retirement must not acquire this fence: even a short
// control lease can refuse an audio block and extend an already sounding note.
// The render side never waits.
class RenderFence
{
public:
    bool tryBeginBlock(std::uint32_t frames) noexcept
    {
        if (!frames || !tryEnter()) return false;
        if (suspended_ || frames > limit_ - samples_)
        {
            leave();
            return false;
        }
        pending_ = frames;
        return true;
    }
    // Waiting advances existing voices but not the score clock or window.
    bool tryBeginWaitingBlock(std::uint32_t frames) noexcept
    {
        if (!frames || !tryEnter()) return false;
        if (suspended_) { leave(); return false; }
        pending_ = frames;
        return true;
    }

    void finishBlock(bool advance = true) noexcept
    {
        if (advance) samples_ += pending_;
        pending_ = 0;
        leave();
    }

    // Maintenance may install plans while ordinary blocks are suspended.
    bool tryBeginMaintenance() noexcept { return tryEnter(); }
    void finishMaintenance() noexcept { leave(); }
    bool beginBlockInMaintenance(std::uint32_t frames, bool waiting) noexcept
    {
        if (!frames || suspended_ || (!waiting && frames > limit_ - samples_)) return false;
        pending_ = frames;
        return true;
    }

    // These methods require the serialized control owner. They may wait for
    // an already-running callback, but the callback never waits for control.
    void acquire() noexcept
    {
        for (;;)
        {
            unsigned expected = idle;
            if (state_.compare_exchange_weak(expected, held, std::memory_order_acquire)) return;
            if (expected == running &&
                state_.compare_exchange_weak(expected, requested, std::memory_order_acq_rel))
            {
                while (state_.load(std::memory_order_acquire) != held) std::this_thread::yield();
                return;
            }
            std::this_thread::yield();
        }
    }
    void release() noexcept { state_.store(idle, std::memory_order_release); }
    void suspend() noexcept { suspended_ = true; }
    bool suspended() const noexcept { return suspended_; }
    void resume() noexcept { suspended_ = false; }
    void reset(std::uint64_t limit) noexcept { samples_ = 0; limit_ = limit; }
    std::uint64_t samples() const noexcept { return samples_; }
    std::uint64_t remaining() const noexcept { return limit_ - samples_; }

private:
    bool tryEnter() noexcept
    {
        unsigned expected = idle;
        return state_.compare_exchange_strong(expected, running, std::memory_order_acquire);
    }
    void leave() noexcept
    {
        unsigned expected = running;
        if (!state_.compare_exchange_strong(expected, idle, std::memory_order_release))
            state_.store(held, std::memory_order_release);
    }
    static constexpr unsigned idle = 0, running = 1, requested = 2, held = 3;
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    std::atomic<unsigned> state_{idle};
    std::uint64_t samples_ = 0, limit_ = (std::numeric_limits<std::uint64_t>::max)();
    std::uint32_t pending_ = 0;
    bool suspended_ = true;
};
}
