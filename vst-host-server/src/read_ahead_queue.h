#pragma once

#include "score_stream.h"
#include <atomic>

namespace humming
{
// One producer and one playback consumer. The consumer must release each
// snapshot before retaining another; the queue itself holds at most one.
class ReadAheadQueue
{
public:
    ReadAheadQueue(std::uint64_t maxBytes, std::size_t maxMeasures)
        : maxBytes(maxBytes), maxMeasures(maxMeasures)
    {
        if (!maxBytes || !maxMeasures) throw ScoreError("InvalidArgument", "read-ahead limits must be positive");
    }

    void publish(std::shared_ptr<const ReadAhead> snapshot)
    {
        if (!snapshot) throw ScoreError("InvalidArgument", "missing read-ahead snapshot");
        if (snapshot->bytes > maxBytes || snapshot->measures.size() > maxMeasures ||
            occupied.load(std::memory_order_acquire))
            throw ScoreError("ReadAheadLimitReached", "read-ahead queue is full or snapshot exceeds limits");
        queuedBytes.store(snapshot->bytes, std::memory_order_relaxed);
        slot = std::move(snapshot);
        occupied.store(true, std::memory_order_release);
    }

    std::shared_ptr<const ReadAhead> take() noexcept
    {
        if (!occupied.load(std::memory_order_acquire)) return {};
        auto result = std::move(slot);
        queuedBytes.store(0, std::memory_order_relaxed);
        occupied.store(false, std::memory_order_release);
        return result;
    }

    std::uint64_t bytes() const noexcept { return queuedBytes.load(std::memory_order_relaxed); }
    std::uint64_t capacityBytes() const noexcept { return maxBytes; }
    std::size_t capacityMeasures() const noexcept { return maxMeasures; }

private:
    std::uint64_t maxBytes;
    std::size_t maxMeasures;
    std::shared_ptr<const ReadAhead> slot;
    std::atomic<bool> occupied{false};
    std::atomic<std::uint64_t> queuedBytes{0};
};
}
