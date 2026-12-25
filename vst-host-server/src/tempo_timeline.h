#pragma once

#include "score_stream.h"
#include "score_read_budget.h"
#include "realtime_voices.h"

#include <memory>

namespace humming
{
struct ScoreSampleEnd
{
    std::int64_t samples;
    std::string phase;
};

// Built and queried off the render thread from one validated read-ahead.
// Fractional beat boundaries are exact; elapsed sample counts are rounded once.
class TempoTimeline
{
public:
    // Fractional sample offset at the query origin, carried from the previous window.
    TempoTimeline(const ReadAhead& snapshot, std::int64_t sampleRate,
                  const std::string& samplePhase = "0/1");
    TempoTimeline(const ReadAhead& snapshot, std::int64_t sampleRate,
                  const ScorePosition& origin, double initialBpm,
                  const std::string& samplePhase = "0/1");
    ~TempoTimeline();
    TempoTimeline(const TempoTimeline&) = delete;
    TempoTimeline& operator=(const TempoTimeline&) = delete;
    std::int64_t revision() const noexcept;
    std::int64_t sampleRate() const noexcept;
    double bpmAt(const ScorePosition& position) const;
    double bpmAtWindowEnd() const noexcept;
    std::string durationForSamples(const ScorePosition& from, std::uint64_t samples,
                                   bool atScoreEnd = false) const;
    std::int64_t samplesBetween(const ScorePosition& from, const ScorePosition& to) const;
    // Exact tempo integration inverted at a sample boundary. An empty result
    // denotes the end of the read-ahead window, not a valid score position.
    std::optional<ScorePosition> positionAtSample(const ScorePosition& from, std::int64_t samples) const;
    std::string lastRenderedMeasure(const ScorePosition& from, std::int64_t samples) const;
    std::int64_t samplesToWindowEnd(const ScorePosition& from) const;
    std::string samplePhaseAtWindowEnd(const ScorePosition& from) const;
    // Resolve an end without reading another window; extrapolation requires a confirmed tail.
    ScoreSampleEnd noteEnd(const ScorePosition& origin, const ScorePosition& start,
                           const std::string& duration, bool atScoreEnd) const;
    // Extrapolate beyond the window only when the caller has confirmed that
    // the score currently ends there and no future tempo points exist.
    std::int64_t samplesForDuration(const ScorePosition& from, const std::string& duration,
                                    bool waitingAtScoreEnd = false) const;
private:
    friend ScoreSampleEnd samplesToScoreNoteEnd(ScoreStream&, const ReadAhead&, std::size_t,
                                              const ScorePosition&, const ScorePosition&,
                                              const std::string&, std::int64_t, const std::string&,
                                              ScoreReadBudget*, std::optional<double>);
    friend std::string durationForScoreSamples(ScoreStream&, const ReadAhead&, std::size_t,
                                                const ScorePosition&, std::uint64_t, std::int64_t,
                                                const std::string&, const std::string&,
                                                std::optional<double>);
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// Worker only: traverse revision-consistent bounded snapshots, rounding once.
std::int64_t samplesForScoreDuration(ScoreStream& stream, const ReadAhead& first,
                                     std::size_t maxMeasures, const ScorePosition& from,
                                     const std::string& duration, std::int64_t sampleRate);
// Round the end relative to the same origin as scheduled onsets, not onset + rounded duration.
ScoreSampleEnd samplesToScoreNoteEnd(ScoreStream& stream, const ReadAhead& first,
                                   std::size_t maxMeasures, const ScorePosition& origin,
                                   const ScorePosition& start, const std::string& duration,
                                   std::int64_t sampleRate, const std::string& samplePhase = "0/1",
                                   ScoreReadBudget* budget = nullptr,
                                   std::optional<double> initialBpm = std::nullopt);
std::string durationForScoreSamples(ScoreStream& stream, const ReadAhead& first,
                                    std::size_t maxMeasures, const ScorePosition& from,
                                    std::uint64_t samples, std::int64_t sampleRate,
                                    const std::string& endSamplePhase = "0/1",
                                    const std::string& originSamplePhase = "0/1",
                                    std::optional<double> initialBpm = std::nullopt);
std::string waitingDurationForSamples(std::uint64_t samples, double bpm, std::int64_t sampleRate,
                                     const std::string& endSamplePhase = "0/1",
                                     const std::string& originSamplePhase = "0/1");
ScoreSampleEnd retimeWaitingDuration(std::uint64_t samples, double previousBpm, double nextBpm,
                                   const std::string& endSamplePhase, const std::string& originSamplePhase);

// Worker-side conversion for held voices after time elapsed in WaitingForData.
// The snapshot must remain fenced until the returned retimes are installed.
std::vector<VoiceRetime> prepareWaitingRetimes(std::span<const VoiceRetime> voices,
                                              double previousBpm, double nextBpm);
// Map remaining waiting-time voices through a newly available tempo window.
std::vector<VoiceRetime> prepareWaitingContinuationRetimes(
    std::span<const VoiceRetime> voices, double waitingBpm, const TempoTimeline& timeline,
    const ScorePosition& first, bool atScoreEnd);
}
