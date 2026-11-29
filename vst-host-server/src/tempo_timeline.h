#pragma once

#include "score_stream.h"

#include <memory>

namespace humming
{
// Built and queried off the render thread from one validated read-ahead.
// Fractional beat boundaries are exact; elapsed sample counts are rounded once.
class TempoTimeline
{
public:
    TempoTimeline(const ReadAhead& snapshot, std::int64_t sampleRate);
    ~TempoTimeline();
    TempoTimeline(const TempoTimeline&) = delete;
    TempoTimeline& operator=(const TempoTimeline&) = delete;
    std::int64_t revision() const noexcept;
    std::int64_t sampleRate() const noexcept;
    std::int64_t samplesBetween(const ScorePosition& from, const ScorePosition& to) const;
    // Extrapolate beyond the window only when the caller has confirmed that
    // the score currently ends there and no future tempo points exist.
    std::int64_t samplesForDuration(const ScorePosition& from, const std::string& duration,
                                    bool waitingAtScoreEnd = false) const;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
