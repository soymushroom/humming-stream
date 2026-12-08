#pragma once

#include "score_stream.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>

namespace humming
{
// One worker-owned accounting object per candidate plan. Copies start an
// independent attempt with the already-consumed budget.
class ScoreReadBudget
{
public:
    static constexpr std::size_t windowCap = 64;
    static constexpr std::uint64_t byteCap = 8ULL * 1024 * 1024;
    explicit ScoreReadBudget(std::size_t maxEvents, std::size_t maxWindows = windowCap,
                             std::uint64_t maxBytes = byteCap)
        : maxEvents_(maxEvents), maxWindows_(maxWindows), maxBytes_(maxBytes)
    {
        if (!maxEvents_ || !maxWindows_ || maxWindows_ > windowCap || !maxBytes_ || maxBytes_ > byteCap)
            throw ScoreError("InvalidArgument", "invalid score read budget");
    }

    void beginWindow()
    {
        if (windows_ == maxWindows_) throw ScoreError("ReadAheadLimitReached", "continuous read window limit reached");
        ++windows_;
    }
    void finishWindow(std::uint64_t bytes)
    {
        if (bytes > maxBytes_ - bytes_) throw ScoreError("ReadAheadLimitReached", "continuous read byte limit reached");
        bytes_ += bytes;
        if (afterWindow_) afterWindow_(windows_);
    }
    void addEvents(std::size_t count)
    {
        if (count > maxEvents_ - events_) throw ScoreError("PlaybackLimitReached", "continuous read event limit reached");
        events_ += count;
    }
    std::size_t maxEvents() const noexcept { return maxEvents_; }
    std::uint64_t remainingBytes() const noexcept { return maxBytes_ - bytes_; }
    std::size_t windows() const noexcept { return windows_; }
    std::uint64_t bytes() const noexcept { return bytes_; }
    std::size_t events() const noexcept { return events_; }
    // Worker-side deterministic fault/race injection, outside storage locks.
    void afterWindow(std::function<void(std::size_t)> hook) { afterWindow_ = std::move(hook); }

private:
    std::size_t maxEvents_, maxWindows_, windows_ = 0, events_ = 0;
    std::uint64_t maxBytes_, bytes_ = 0;
    std::function<void(std::size_t)> afterWindow_;
};
}
