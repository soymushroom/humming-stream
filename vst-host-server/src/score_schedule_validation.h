#pragma once

#include "hummingbird_midi.h"
#include "score_stream.h"

namespace humming
{
struct SoundingValidationVoice
{
    int channel;
    int note;
    std::string remainingBeats;
};

// PROTOTYPE: while alive on this thread, validateScoreSchedule collects every
// playability violation and throws them together instead of stopping at the first.
class CollectAllViolations
{
public:
    CollectAllViolations();
    ~CollectAllViolations();
    CollectAllViolations(const CollectAllViolations&) = delete;
    CollectAllViolations& operator=(const CollectAllViolations&) = delete;
private:
    bool previous;
};

void validateScoreSchedule(double defaultBpm, const CandidateNext& next,
                           const HummingbirdMidi& converter, const NotationCapabilities& capabilities,
                           std::int64_t sampleRate, const std::optional<ScorePosition>& start = std::nullopt,
                           const std::string& samplePhase = "0/1",
                           const std::vector<SoundingValidationVoice>& sounding = {},
                           bool skipRecoverableEvents = false);
}
