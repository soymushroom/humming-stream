#pragma once

#include "held_notes.h"
#include "realtime_midi.h"

#include <memory>

namespace humming
{
enum class PlanMode { startOrSeek, initialAppend, continuation, waitingContinuation, tempoChange, tempoChangeFromLedger };

struct PlannedVoiceEnd
{
    int channel;
    int note;
    std::uint64_t sample;
    std::string phase;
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
};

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
                                   const std::string& samplePhase = "0/1");
}
