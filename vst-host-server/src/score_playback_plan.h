#pragma once

#include "held_notes.h"
#include "realtime_midi.h"
#include "score_read_budget.h"

#include <memory>
#include <optional>
#include <set>
#include <utility>

namespace humming
{
enum class PlanMode { startOrSeek, initialAppend, continuation, waitingContinuation, tempoChange, tempoChangeFromLedger };

struct PlannedVoiceEnd
{
    int channel;
    int note;
    std::uint64_t sample;
    std::string phase;
    std::optional<std::string> sourceMeasureId;
};

struct PreparedScorePlan
{
    std::int64_t revision;
    PlanMode mode;
    std::unique_ptr<MidiRenderPlan> plan;
    std::vector<VoiceRetime> retimes;
    std::vector<PlannedVoiceEnd> voiceEnds;
    std::int64_t preRollSamples = 0;
    bool retainPreparation = false;
    bool replacePending = false;
};

// Worker-side prototype. The immutable snapshot covers [0, safeSamples) against
// unread notes; event ownership still requires safeSelectionCut.
struct ContinuousScoreRead
{
    std::shared_ptr<const ReadAhead> snapshot;
    std::int64_t safeSamples;
    std::int64_t leadSamples;
    bool atTail;
    ScorePosition origin;
    std::string samplePhase;
    std::int64_t sampleRate;
    std::size_t measuresPerWindow;
    ScoreReadBudget budget;
    std::vector<ScoreError> warnings;
    std::set<std::pair<std::string, std::size_t>> skippedEvents;
};
ContinuousScoreRead readContinuousScore(ScoreStream& stream, const HummingbirdMidi& converter,
                                        const ScorePosition& origin, std::size_t measuresPerWindow,
                                        std::int64_t sampleRate, const std::string& samplePhase,
                                        std::int64_t minimumSafeSamples, ScoreReadBudget budget,
                                        std::optional<double> initialBpm = std::nullopt);

struct ContinuousScorePlan
{
    std::int64_t revision;
    std::uint64_t generation;
    std::int64_t absoluteBegin;
    std::int64_t absoluteEnd;
    ScorePosition origin;
    std::string samplePhase;
    std::optional<ScorePosition> nextPosition;
    std::string nextSamplePhase;
    bool endsAtTail;
    std::int64_t preRollSamples;
    std::unique_ptr<const MidiSchedule> schedule;
    std::vector<PlannedVoiceEnd> voiceEnds;
    std::size_t windowsRead;
    std::uint64_t bytesRead;
    std::size_t events;
};
ContinuousScorePlan prepareContinuousScore(ScoreStream& stream, const ContinuousScoreRead& read,
                                           const HummingbirdMidi& converter, std::uint64_t generation,
                                           std::int64_t absoluteBegin, std::int64_t preRollSamples,
                                           bool allowPreparation);

// Render thread only at a host-established block fence. On failure no state is
// changed and output must be ignored. The plan must remain alive while attached.
bool installScorePlan(RealtimeMidi& renderer, const PreparedScorePlan& prepared,
                      std::int64_t currentRevision, std::span<RenderMidiEvent> cleanup,
                      std::size_t& written) noexcept;

// Control/worker thread only. The caller supplies the next-unrendered position
// at a host-established block fence and an explicitly configured converter.
// The producer must publish only while the result revision remains current.
// Pre-roll is supported for start/seek, initial append, waiting continuation,
// and ledger replans that replace a partially rendered preparation.
// Start, waiting continuation and ledger replans add missing MIDI lead time
// and freeze score time during it.
// Initial append does not restore unplayed notes from stored earlier measures.
// Ordinary continuation and tempoChange plans start at the fence. The tempoChange mode cannot derive retimes after waiting:
// continuation must instead use a fenced snapshot of the actual voice ledger.
PreparedScorePlan prepareScorePlan(ScoreStream& stream, const HummingbirdMidi& converter,
                                   const ScorePosition& position, std::size_t maxMeasures,
                                   std::int64_t sampleRate, std::int64_t preRollSamples,
                                   std::size_t maxEvents, PlanMode mode,
                                   const std::string& samplePhase = "0/1",
                                   std::optional<double> initialBpm = std::nullopt);
}
