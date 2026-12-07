#pragma once

#include "hummingbird_midi.h"
#include "score_stream.h"

namespace humming
{
void validateScoreSchedule(double defaultBpm, const CandidateNext& next,
                           const HummingbirdMidi& converter, const NotationCapabilities& capabilities,
                           std::int64_t sampleRate);
}
